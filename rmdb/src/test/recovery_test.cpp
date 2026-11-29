#include <gtest/gtest.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <csignal>
#include <filesystem>
#include <functional>
#include <fstream>
#include <set>
#include "recovery/log_recovery.h"
#include "record/rm.h"
#include "index/ix_scan.h"

namespace {
class Database {
public:
    DiskManager disk;
    BufferPoolManager buffer{32, &disk};
    RmManager records{&disk, &buffer};
    IxManager indexes{&disk, &buffer};
    SmManager system{&disk, &buffer, &records, &indexes};
    LogManager log{&disk};
    bool opened{false};

    Database(const std::string &path, bool create) {
        if (create) system.create_db(path);
        system.open_db(path, true);
        opened = true;
        if (create) {
            system.create_table("items", {{"id", TYPE_INT, 4}, {"value", TYPE_INT, 4}}, nullptr);
            system.create_index("items", {"id"}, nullptr);
            system.flush_tables();
        }
    }
    ~Database() { if (opened) system.close_db(); }
    void begin(Transaction &txn) {
        BeginLogRecord entry(txn.get_transaction_id());
        txn.set_prev_lsn(log.add_log_to_buffer(&entry));
    }
    void commit(Transaction &txn) {
        CommitLogRecord entry(txn.get_transaction_id(), txn.get_prev_lsn());
        txn.set_prev_lsn(log.add_log_to_buffer(&entry));
        log.flush_log_to_disk();
    }
    Rid insert(Transaction &txn, int id, int value) {
        std::array<int, 2> row{id, value};
        Context context(nullptr, &log, &txn);
        return system.fhs_.at("items")->insert_record(reinterpret_cast<char *>(row.data()), &context);
    }
    void update(Transaction &txn, Rid rid, int id, int value) {
        std::array<int, 2> row{id, value};
        Context context(nullptr, &log, &txn);
        system.fhs_.at("items")->update_record(rid, reinterpret_cast<char *>(row.data()), &context);
    }
    void recover() {
        RecoveryManager recovery(&disk, &buffer, &system, &log);
        recovery.analyze();
        recovery.redo();
        recovery.undo();
    }
    std::set<std::pair<int, int>> rows() {
        std::set<std::pair<int, int>> result;
        auto *file = system.fhs_.at("items").get();
        for (RmScan scan(file); !scan.is_end(); scan.next()) {
            auto record = file->get_record(scan.rid(), nullptr);
            std::array<int, 2> values;
            std::memcpy(values.data(), record->data, sizeof(values));
            result.emplace(values[0], values[1]);
        }
        return result;
    }
    size_t index_rows() {
        auto *index = system.ihs_.at("items_id.idx").get();
        size_t count = 0;
        for (IxScan scan(index, index->leaf_begin(), index->leaf_end(), &buffer); !scan.is_end(); scan.next()) {
            auto row = system.fhs_.at("items")->get_record(scan.rid(), nullptr);
            int key;
            std::memcpy(&key, row->data, sizeof(key));
            std::vector<Rid> found;
            if (!index->get_value(reinterpret_cast<char *>(&key), &found, nullptr))
                throw InternalError("Recovered index cannot find a row");
            ++count;
        }
        return count;
    }
};

class RecoveryTest : public ::testing::Test {
protected:
    std::filesystem::path directory, original_directory;
    std::string database;
    void SetUp() override {
        original_directory = std::filesystem::current_path();
        char path[] = "/tmp/rmdb-recovery-XXXXXX";
        char *created = mkdtemp(path);
        ASSERT_NE(created, nullptr);
        directory = created;
        database = (directory / "database").string();
    }
    void TearDown() override {
        std::filesystem::current_path(original_directory);
        std::filesystem::remove_all(directory);
    }
    void crash_process(const std::function<void()> &work) {
        const pid_t child = fork();
        ASSERT_GE(child, 0);
        if (child == 0) {
            try { work(); _exit(0); }
            catch (const std::exception &error) { fprintf(stderr, "recovery child: %s\n", error.what()); _exit(90); }
        }
        int status = 0;
        ASSERT_EQ(waitpid(child, &status, 0), child);
        ASSERT_TRUE(WIFEXITED(status));
        ASSERT_EQ(WEXITSTATUS(status), 0);
    }
};

TEST_F(RecoveryTest, CommittedRowsRedoWithoutDataFlush) {
    crash_process([&] {
        Database db(database, true);
        Transaction txn(77);
        db.begin(txn);
        db.insert(txn, 1, 10);
        db.insert(txn, 2, 20);
        db.commit(txn);
        // _exit跳过析构与缓冲池落盘。
        _exit(0);
    });
    Database db(database, false);
    db.recover();
    EXPECT_EQ(db.rows(), (std::set<std::pair<int, int>>{{1, 10}, {2, 20}}));
    EXPECT_EQ(db.index_rows(), 2u);
    EXPECT_GE(db.log.get_max_txn_id(), 77);
    const lsn_t next = db.log.get_next_lsn();
    EXPECT_GT(next, 0);
    db.recover();
    EXPECT_EQ(db.rows(), (std::set<std::pair<int, int>>{{1, 10}, {2, 20}}));
    EXPECT_EQ(db.index_rows(), 2u);
}

TEST_F(RecoveryTest, UncommittedFlushedUpdatesInsertsAndDeletesUndo) {
    crash_process([&] {
        Database db(database, true);
        Transaction committed(1);
        db.begin(committed);
        const Rid rid = db.insert(committed, 7, 10);
        db.commit(committed);
        Transaction loser(2);
        db.begin(loser);
        db.update(loser, rid, 7, 99);
        db.insert(loser, 8, 88);
        Context context(nullptr, &db.log, &loser);
        db.system.fhs_.at("items")->delete_record(rid, &context);
        db.system.flush_tables();
        _exit(0);
    });
    Database db(database, false);
    db.recover();
    EXPECT_EQ(db.rows(), (std::set<std::pair<int, int>>{{7, 10}}));
    EXPECT_EQ(db.index_rows(), 1u);
    db.recover();
    EXPECT_EQ(db.rows(), (std::set<std::pair<int, int>>{{7, 10}}));
}

TEST_F(RecoveryTest, AbortedInsertCannotUndoLaterReuseOfItsSlot) {
    crash_process([&] {
        Database db(database, true);
        Transaction first(10);
        db.begin(first);
        const Rid old_rid = db.insert(first, 1, 11);
        db.log.rollback_transaction(first.get_transaction_id(), &db.system);
        Transaction second(20);
        db.begin(second);
        const Rid new_rid = db.insert(second, 2, 22);
        if (old_rid != new_rid) throw InternalError("Test did not reuse the slot");
        db.commit(second);
        db.system.flush_tables();
        _exit(0);
    });
    Database db(database, false);
    db.recover();
    EXPECT_EQ(db.rows(), (std::set<std::pair<int, int>>{{2, 22}}));
    EXPECT_EQ(db.index_rows(), 1u);
}

TEST_F(RecoveryTest, DurableCompensationSurvivesCrashBeforeItsPageWrite) {
    crash_process([&] {
        Database db(database, true);
        Transaction first(1);
        db.begin(first);
        const Rid rid = db.insert(first, 1, 10);
        db.commit(first);
        Transaction loser(2);
        db.begin(loser);
        db.update(loser, rid, 1, 99);
        db.system.flush_tables();
        _exit(0);
    });
    crash_process([&] {
        Database db(database, false);
        RecoveryManager recovery(&db.disk, &db.buffer, &db.system, &db.log);
        recovery.analyze();
        recovery.redo();
        const auto entries = db.log.read_records();
        const auto &update = entries.back();
        if (update.log_type_ != UPDATE) throw InternalError("Missing update log");
        CompensationLogRecord compensation(update.log_tid_, update.table_name_, update.rid_,
                                             update.before_image_, update.prev_lsn_, update.lsn_);
        db.log.add_log_to_buffer(&compensation);
        db.log.flush_log_to_disk();
        // 补偿日志已持久化，恢复进程在写数据前再次崩溃。
        _exit(0);
    });
    Database db(database, false);
    db.recover();
    EXPECT_EQ(db.rows(), (std::set<std::pair<int, int>>{{1, 10}}));
    EXPECT_EQ(db.index_rows(), 1u);
}

TEST_F(RecoveryTest, TruncatedTailIsRemovedBeforeAppendingNewTransactions) {
    crash_process([&] {
        Database db(database, true);
        Transaction txn(4);
        db.begin(txn);
        db.insert(txn, 1, 10);
        db.commit(txn);
        _exit(0);
    });
    const auto path = std::filesystem::path(database) / LOG_FILE_NAME;
    const auto valid_size = std::filesystem::file_size(path);
    {
        std::ofstream tail(path, std::ios::binary | std::ios::app);
        tail.write("broken", 6);
    }
    Database db(database, false);
    db.recover();
    EXPECT_EQ(std::filesystem::file_size(path), valid_size);
    Transaction next(db.log.get_max_txn_id() + 1);
    db.begin(next);
    db.insert(next, 2, 20);
    db.commit(next);
    db.recover();
    EXPECT_EQ(db.rows(), (std::set<std::pair<int, int>>{{1, 10}, {2, 20}}));
    EXPECT_EQ(db.index_rows(), 2u);
}

TEST_F(RecoveryTest, CheckpointPreservesRowsAndRemovesOldTableHistory) {
    Database db(database, true);
    Transaction txn(91);
    db.begin(txn);
    db.insert(txn, 1, 10);
    db.commit(txn);
    db.system.rebuild_indexes();
    db.log.checkpoint(&db.system);
    const auto entries = db.log.read_records();
    ASSERT_EQ(entries.size(), 1u);
    EXPECT_EQ(entries.front().log_type_, CHECKPOINT);
    EXPECT_EQ(db.log.get_max_txn_id(), 91);
    db.recover();
    EXPECT_EQ(db.rows(), (std::set<std::pair<int, int>>{{1, 10}}));
    EXPECT_EQ(db.index_rows(), 1u);
}

TEST_F(RecoveryTest, OversizedRecordDoesNotConsumeLsnOrOverwriteBuffer) {
    std::filesystem::current_path(directory);
    DiskManager disk;
    LogManager log(&disk);
    const lsn_t next = log.get_next_lsn();
    LogRecord oversized(INSERT, 1);
    oversized.table_name_.assign(LOG_BUFFER_SIZE, 'x');
    EXPECT_THROW(log.add_log_to_buffer(&oversized), InternalError);
    EXPECT_EQ(log.get_next_lsn(), next);
    EXPECT_EQ(log.get_log_buffer()->offset_, 0);
    BeginLogRecord valid(1);
    EXPECT_EQ(log.add_log_to_buffer(&valid), next);
    log.flush_log_to_disk();
}

TEST_F(RecoveryTest, HeaderAheadOfPhysicalPagesIsRepairedFromWal) {
    crash_process([&] {
        Database db(database, true);
        Transaction txn(1);
        db.begin(txn);
        db.insert(txn, 1, 10);
        db.commit(txn);
        _exit(0);
    });
    // 模拟文件头已更新，而新记录页尚未保留下来的崩溃状态。
    std::filesystem::resize_file(std::filesystem::path(database) / "items", PAGE_SIZE);
    Database db(database, false);
    db.recover();
    EXPECT_EQ(db.rows(), (std::set<std::pair<int, int>>{{1, 10}}));
    EXPECT_EQ(db.index_rows(), 1u);
    EXPECT_EQ(db.system.fhs_.at("items")->get_file_hdr().num_pages, 2);
}

TEST_F(RecoveryTest, MiddleCorruptionIsRejectedOnEveryInitializationAttempt) {
    crash_process([&] {
        Database db(database, true);
        Transaction txn(1);
        db.begin(txn);
        db.insert(txn, 1, 10);
        db.commit(txn);
        _exit(0);
    });
    const auto path = std::filesystem::path(database) / LOG_FILE_NAME;
    const auto size = std::filesystem::file_size(path);
    {
        std::fstream damaged(path, std::ios::binary | std::ios::in | std::ios::out);
        damaged.seekp(3 * sizeof(uint32_t));
        const char invalid_type = 0x7f;
        damaged.write(&invalid_type, 1);
    }
    std::filesystem::current_path(database);
    DiskManager disk;
    LogManager log(&disk);
    EXPECT_THROW(log.read_records(), InternalError);
    EXPECT_THROW(log.read_records(), InternalError);
    EXPECT_EQ(std::filesystem::file_size(path), size);
}

TEST_F(RecoveryTest, InvalidRecordLayoutDoesNotLeakOpenFile) {
    std::filesystem::current_path(directory);
    DiskManager disk;
    BufferPoolManager buffer(2, &disk);
    RmManager records(&disk, &buffer);
    records.create_file("invalid", 8);
    const int fd = disk.open_file("invalid");
    RmFileHdr header;
    disk.read_page(fd, RM_FILE_HDR_PAGE, reinterpret_cast<char *>(&header), sizeof(header));
    header.bitmap_size = PAGE_SIZE;
    disk.write_page(fd, RM_FILE_HDR_PAGE, reinterpret_cast<const char *>(&header), sizeof(header));
    disk.close_file(fd);
    EXPECT_THROW(records.open_file("invalid"), InternalError);
    EXPECT_THROW(records.open_file("invalid"), InternalError);
    EXPECT_NO_THROW(records.destroy_file("invalid"));
}

TEST_F(RecoveryTest, PartialWalWriteFailureCannotAppendDuplicateRecords) {
    crash_process([&] {
        std::filesystem::current_path(directory);
        DiskManager disk;
        LogManager log(&disk);
        BeginLogRecord first(1);
        const lsn_t start = log.add_log_to_buffer(&first);
        CommitLogRecord committed(1, start);
        log.add_log_to_buffer(&committed);
        log.flush_log_to_disk();
        const auto valid_size = std::filesystem::file_size(LOG_FILE_NAME);
        struct rlimit saved;
        if (getrlimit(RLIMIT_FSIZE, &saved) != 0) throw UnixError();
        struct rlimit limited = saved;
        limited.rlim_cur = valid_size + 3 * sizeof(uint32_t) + 1;
        std::signal(SIGXFSZ, SIG_IGN);
        if (setrlimit(RLIMIT_FSIZE, &limited) != 0) throw UnixError();
        BeginLogRecord pending(2);
        log.add_log_to_buffer(&pending);
        bool failed = false;
        try { log.flush_log_to_disk(); }
        catch (const UnixError &) { failed = true; }
        if (setrlimit(RLIMIT_FSIZE, &saved) != 0) throw UnixError();
        if (!failed || std::filesystem::file_size(LOG_FILE_NAME) != limited.rlim_cur)
            throw InternalError("Test did not produce a partial WAL write");
        bool stopped = false;
        try { log.flush_log_to_disk(); }
        catch (const InternalError &) { stopped = true; }
        if (!stopped || std::filesystem::file_size(LOG_FILE_NAME) != limited.rlim_cur)
            throw InternalError("Failed WAL manager retried an unsafe append");
        _exit(0);
    });
    std::filesystem::current_path(directory);
    DiskManager disk;
    LogManager log(&disk);
    const auto entries = log.read_records();
    ASSERT_EQ(entries.size(), 2u);
    EXPECT_EQ(entries.back().log_type_, commit);
    EXPECT_EQ(log.get_max_txn_id(), 1);
    BeginLogRecord next(2);
    EXPECT_EQ(log.add_log_to_buffer(&next), 2);
    log.flush_log_to_disk();
}
}
