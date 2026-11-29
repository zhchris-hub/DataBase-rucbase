/* Copyright (c) 2023 Renmin University of China
RMDB is licensed under Mulan PSL v2.
You can use this software according to the terms and conditions of the Mulan PSL v2.
You may obtain a copy of Mulan PSL v2 at:
        http://license.coscl.org.cn/MulanPSL2
THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
See the Mulan PSL v2 for more details. */

#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <csignal>
#include <atomic>
#include <cerrno>
#include <algorithm>
#include <iostream>
#include <fstream>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <vector>
#include "optimizer/optimizer.h"
#include "recovery/log_recovery.h"
#include "portal.h"
#include "analyze/analyze.h"

constexpr int SOCK_PORT = 8765;
static volatile sig_atomic_t stopping = 0;
static volatile sig_atomic_t listener = -1;

auto disk_manager = std::make_unique<DiskManager>();
auto buffer_pool_manager = std::make_unique<BufferPoolManager>(BUFFER_POOL_SIZE, disk_manager.get());
auto rm_manager = std::make_unique<RmManager>(disk_manager.get(), buffer_pool_manager.get());
auto ix_manager = std::make_unique<IxManager>(disk_manager.get(), buffer_pool_manager.get());
auto sm_manager = std::make_unique<SmManager>(disk_manager.get(), buffer_pool_manager.get(), rm_manager.get(), ix_manager.get());
auto lock_manager = std::make_unique<LockManager>();
auto txn_manager = std::make_unique<TransactionManager>(lock_manager.get(), sm_manager.get());
auto planner = std::make_unique<Planner>(sm_manager.get());
auto optimizer = std::make_unique<Optimizer>(sm_manager.get(), planner.get());
auto ql_manager = std::make_unique<QlManager>(sm_manager.get(), txn_manager.get(), planner.get());
auto log_manager = std::make_unique<LogManager>(disk_manager.get());
auto recovery = std::make_unique<RecoveryManager>(disk_manager.get(), buffer_pool_manager.get(),
                                                  sm_manager.get(), log_manager.get());
auto portal = std::make_unique<Portal>(sm_manager.get());
auto analyze = std::make_unique<Analyze>(sm_manager.get());
std::mutex parser_mutex, clients_mutex;
std::set<int> clients;

void stop_server(int) {
    stopping = 1;
    if (listener >= 0) {
        shutdown(listener, SHUT_RDWR);
        close(listener);
        listener = -1;
    }
}

bool send_response(int fd, const std::string &response) {
    std::string framed = response;
    framed.push_back('\0');
    size_t sent = 0;
    while (sent < framed.size()) {
        auto n = send(fd, framed.data() + sent, framed.size() - sent, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

void rollback_session(txn_id_t id) {
    auto *txn = txn_manager->get_transaction(id);
    if (txn) txn_manager->abort(txn, log_manager.get());
    txn_manager->release_transaction(id);
}

std::string execute_statement(const std::string &sql, txn_id_t &id) {
    std::vector<char> result(BUFFER_LENGTH, 0);
    int offset = 0;
    Context context(lock_manager.get(), log_manager.get(), nullptr, result.data(), &offset, txn_manager.get());
    try {
        context.txn_ = txn_manager->get_transaction(id);
        if (!context.txn_) {
            txn_manager->release_transaction(id);
            context.txn_ = txn_manager->begin(nullptr, log_manager.get());
        }
        id = context.txn_->get_transaction_id();
        lock_manager->lock_shared_on_table(context.txn_, TransactionManager::CATALOG_LOCK_ID);
        std::shared_ptr<ast::TreeNode> tree;
        {
            std::lock_guard<std::mutex> guard(parser_mutex);
            auto buffer = yy_scan_string(sql.c_str());
            int status = yyparse();
            if (status == 0) tree = ast::parse_tree;
            yy_delete_buffer(buffer);
            if (status != 0 || !tree) throw RMDBError("Invalid SQL statement");
        }
        auto query = analyze->do_analyze(tree);
        auto plan = optimizer->plan_query(query, &context);
        auto statement = portal->start(plan, &context);
        portal->run(statement, ql_manager.get(), &id, &context);
        portal->drop();
        if (!context.txn_->get_txn_mode() &&
            context.txn_->get_state() != TransactionState::ABORTED)
            txn_manager->commit(context.txn_, log_manager.get());
        return std::string(result.data(), std::max(offset, 0));
    } catch (TransactionAbortException &error) {
        rollback_session(id);
        std::cerr << error.GetInfo();
        return "abort\n";
    } catch (const std::exception &error) {
        rollback_session(id);
        std::ofstream output("output.txt", std::ios::app);
        output << "failure\n";
        return std::string(error.what()) + "\n";
    }
}

void client_handler(int fd) {
    txn_id_t id = INVALID_TXN_ID;
    std::string pending;
    bool connected = true;
    try {
        while (connected && !stopping) {
            char buffer[BUFFER_LENGTH];
            auto length = recv(fd, buffer, sizeof(buffer), 0);
            if (length < 0 && errno == EINTR) continue;
            if (length <= 0) break;
            pending.append(buffer, static_cast<size_t>(length));
            size_t end;
            while ((end = pending.find('\0')) != std::string::npos) {
                auto sql = pending.substr(0, end);
                pending.erase(0, end + 1);
                if (sql == "exit") { connected = false; break; }
                if (sql == "crash") _exit(1);
                if (sql.size() >= BUFFER_LENGTH) {
                    rollback_session(id);
                    connected = send_response(fd, "SQL statement too long\n");
                    continue;
                }
                connected = send_response(fd, execute_statement(sql, id));
                if (!connected) break;
            }
            if (pending.size() >= BUFFER_LENGTH) {
                rollback_session(id);
                send_response(fd, "SQL statement too long\n");
                break;
            }
        }
        rollback_session(id);
    } catch (const std::exception &error) {
        std::cerr << "Connection failed: " << error.what() << '\n';
        try { rollback_session(id); } catch (...) { stop_server(0); }
    }
    {
        std::lock_guard<std::mutex> guard(clients_mutex);
        clients.erase(fd);
    }
    close(fd);
}

void start_server(int port) {
    int server = socket(AF_INET, SOCK_STREAM, 0);
    if (server < 0) throw RMDBError("Cannot create server socket");
    int reuse = 1;
    setsockopt(server, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    address.sin_port = htons(port);
    if (bind(server, reinterpret_cast<sockaddr *>(&address), sizeof(address)) < 0 ||
        listen(server, 8) < 0) {
        close(server);
        throw RMDBError("Cannot bind or listen on port " + std::to_string(port));
    }
    listener = server;
    using Worker = std::pair<std::thread, std::shared_ptr<std::atomic<bool>>>;
    std::vector<Worker> workers;
    while (!stopping) {
        int fd = accept(server, nullptr, nullptr);
        if (fd < 0) {
            if (errno == EINTR) continue;
            if (stopping) break;
            continue;
        }
        {
            std::lock_guard<std::mutex> guard(clients_mutex);
            clients.insert(fd);
        }
        for (auto it = workers.begin(); it != workers.end();) {
            if (it->second->load()) {
                it->first.join();
                it = workers.erase(it);
            } else {
                ++it;
            }
        }
        auto done = std::make_shared<std::atomic<bool>>(false);
        workers.emplace_back(std::thread([fd, done] {
            client_handler(fd);
            done->store(true);
        }), done);
    }
    {
        std::lock_guard<std::mutex> guard(clients_mutex);
        for (int fd : clients) shutdown(fd, SHUT_RDWR);
    }
    for (auto &worker : workers) worker.first.join();
    if (listener >= 0) close(listener);
    listener = -1;
    log_manager->checkpoint(sm_manager.get());
    sm_manager->close_db();
}

int main(int argc, char **argv) {
    bool mvcc = false;
    int port = SOCK_PORT;
    std::string database;
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--mvcc") mvcc = true;
        else if (std::string(argv[i]) == "--port" && i + 1 < argc) {
            const std::string value = argv[++i];
            if (value.empty() || value.size() > 5 ||
                !std::all_of(value.begin(), value.end(), [](char ch) { return ch >= '0' && ch <= '9'; }) ||
                (port = std::stoi(value)) < 1 || port > 65535) {
                std::cerr << "Port must be an integer from 1 to 65535\n";
                return 1;
            }
        }
        else if (database.empty()) database = argv[i];
        else { std::cerr << "Usage: " << argv[0] << " [--mvcc] [--port N] <database>\n"; return 1; }
    }
    if (database.empty()) {
        std::cerr << "Usage: " << argv[0] << " [--mvcc] [--port N] <database>\n";
        return 1;
    }
    signal(SIGINT, stop_server);
    signal(SIGTERM, stop_server);
    signal(SIGPIPE, SIG_IGN);
    try {
        if (mvcc) txn_manager->set_concurrency_mode(ConcurrencyMode::MVCC);
        if (!sm_manager->is_dir(database)) sm_manager->create_db(database);
        sm_manager->open_db(database, true);
        recovery->analyze();
        recovery->redo();
        recovery->undo();
        std::cout << "RMDB ready on port " << port << "; mode="
                  << (mvcc ? "snapshot isolation" : "strict two-phase locking") << std::endl;
        start_server(port);
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
