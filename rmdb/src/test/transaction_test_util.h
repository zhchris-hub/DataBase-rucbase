#pragma once

#include <gtest/gtest.h>
#include <array>
#include <filesystem>
#include <set>
#include <unistd.h>
#include "record/rm.h"
#include "transaction/transaction_helpers.h"
#include "execution/executor_index_scan.h"

class TransactionTestEnvironment : public ::testing::Test {
protected:
    std::filesystem::path original_, temporary_;
    std::unique_ptr<DiskManager> disk_;
    std::unique_ptr<BufferPoolManager> buffer_;
    std::unique_ptr<RmManager> records_;
    std::unique_ptr<IxManager> indexes_;
    std::unique_ptr<SmManager> system_;
    std::unique_ptr<LogManager> log_;
    std::unique_ptr<LockManager> locks_;
    std::unique_ptr<TransactionManager> txns_;
    std::vector<Transaction *> transactions_;

    virtual ConcurrencyMode mode() const { return ConcurrencyMode::TWO_PHASE_LOCKING; }
    void SetUp() override {
        original_ = std::filesystem::current_path();
        char path[] = "/tmp/rmdb-transaction-XXXXXX";
        auto *created = mkdtemp(path);
        ASSERT_NE(created, nullptr);
        temporary_ = created;
        disk_ = std::make_unique<DiskManager>();
        buffer_ = std::make_unique<BufferPoolManager>(32, disk_.get());
        records_ = std::make_unique<RmManager>(disk_.get(), buffer_.get());
        indexes_ = std::make_unique<IxManager>(disk_.get(), buffer_.get());
        system_ = std::make_unique<SmManager>(disk_.get(), buffer_.get(), records_.get(), indexes_.get());
        const auto database = (temporary_ / "database").string();
        system_->create_db(database);
        system_->open_db(database);
        log_ = std::make_unique<LogManager>(disk_.get());
        locks_ = std::make_unique<LockManager>();
        txns_ = std::make_unique<TransactionManager>(locks_.get(), system_.get(), mode());
        table("items");
    }
    void TearDown() override {
        if (txns_) {
            for (auto *txn : transactions_)
                if (txns_->get_transaction(txn->get_transaction_id())) txns_->abort(txn, log_.get());
            txns_.reset();
        }
        if (system_) system_->close_db();
        log_.reset();
        system_.reset();
        std::filesystem::current_path(original_);
        if (!temporary_.empty()) std::filesystem::remove_all(temporary_);
    }
    void table(const std::string &name) {
        system_->create_table(name, {{"id", TYPE_INT, 4}, {"value", TYPE_INT, 4}}, nullptr);
        system_->create_index(name, {"id"}, nullptr);
    }
    Transaction *begin() {
        auto *txn = txns_->begin(nullptr, log_.get());
        transactions_.push_back(txn);
        return txn;
    }
    Context context(Transaction *txn) {
        return Context(locks_.get(), log_.get(), txn, nullptr, nullptr, txns_.get());
    }
    RmRecord row(int id, int value) {
        std::array<int, 2> values{id, value};
        return RmRecord(sizeof(values), reinterpret_cast<const char *>(values.data()));
    }
    Rid insert(Transaction *txn, int id, int value, const std::string &name = "items") {
        auto ctx = context(txn);
        auto record = row(id, value);
        return txn_access::insert(system_.get(), name, record, &ctx);
    }
    void update(Transaction *txn, Rid rid, int id, int value, const std::string &name = "items") {
        auto ctx = context(txn);
        auto record = row(id, value);
        txn_access::update(system_.get(), name, rid, record, &ctx);
    }
    void erase(Transaction *txn, Rid rid, const std::string &name = "items") {
        auto ctx = context(txn);
        txn_access::erase(system_.get(), name, rid, &ctx);
    }
    std::set<std::pair<int, int>> rows(Transaction *txn, const std::string &name = "items") {
        std::set<std::pair<int, int>> result;
        for (const auto &[rid, record] : txns_->scan_visible(txn, name)) {
            std::array<int, 2> values;
            std::memcpy(values.data(), record.data, sizeof(values));
            result.emplace(values[0], values[1]);
        }
        return result;
    }
    bool indexed(int id, const std::string &name = "items") {
        std::vector<Rid> result;
        return system_->ihs_.at(name + "_id.idx")->get_value(
            reinterpret_cast<const char *>(&id), &result, nullptr);
    }
    Condition equal_id(int value, const std::string &name = "items") {
        Condition cond;
        cond.lhs_col = {name, "id"};
        cond.op = OP_EQ;
        cond.is_rhs_val = true;
        cond.rhs_val.set_int(value);
        cond.rhs_val.init_raw(4);
        return cond;
    }
};
