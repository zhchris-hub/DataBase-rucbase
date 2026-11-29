/* Copyright (c) 2023 Renmin University of China
RMDB is licensed under Mulan PSL v2.
You can use this software according to the terms and conditions of the Mulan PSL v2.
You may obtain a copy of Mulan PSL v2 at:
        http://license.coscl.org.cn/MulanPSL2
THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
See the Mulan PSL v2 for more details. */

#pragma once

#include <atomic>
#include <memory>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "transaction.h"
#include "watermark.h"
#include "concurrency/lock_manager.h"
#include "recovery/log_manager.h"
#include "system/sm_manager.h"

enum class ConcurrencyMode { TWO_PHASE_LOCKING = 0, BASIC_TO, MVCC };

class TransactionManager {
public:
    static constexpr int CATALOG_LOCK_ID = -2;
    using VisibleRow = std::pair<Rid, RmRecord>;

    explicit TransactionManager(LockManager *locks, SmManager *sm,
                                ConcurrencyMode mode = ConcurrencyMode::TWO_PHASE_LOCKING)
        : concurrency_mode_(mode), lock_manager_(locks), sm_manager_(sm) {
        if (mode == ConcurrencyMode::BASIC_TO) throw RMDBError("Timestamp ordering is not supported");
    }
    ~TransactionManager();
    Transaction *begin(Transaction *txn, LogManager *log);
    void commit(Transaction *txn, LogManager *log);
    void abort(Transaction *txn, LogManager *log);
    Transaction *get_transaction(txn_id_t id);
    void release_transaction(txn_id_t id);
    size_t retained_transaction_count();
    ConcurrencyMode get_concurrency_mode() const { return concurrency_mode_; }
    void set_concurrency_mode(ConcurrencyMode mode);
    bool is_mvcc() const { return concurrency_mode_ == ConcurrencyMode::MVCC; }
    LockManager *get_lock_manager() { return lock_manager_; }

    void acquire_read(Transaction *txn, int fd);
    void acquire_write(Transaction *txn, const std::string &table, int fd);
    std::unique_lock<std::recursive_mutex> mutation_guard() {
        return std::unique_lock<std::recursive_mutex>(data_mutex_);
    }
    void prepare_write(Transaction *txn, const std::string &table, Rid rid,
                       const RmRecord *before, bool insertion = false);
    void publish_write(Transaction *txn, const std::string &table, Rid rid,
                       const RmRecord *after);
    std::unique_ptr<RmRecord> read_visible(Transaction *txn, const std::string &table, Rid rid);
    std::vector<VisibleRow> scan_visible(Transaction *txn, const std::string &table);
    timestamp_t GetWatermark() { return running_txns_.GetWatermark(); }
    void GarbageCollection();
    size_t version_count();
    size_t active_count();
    void prepare_ddl(Transaction *txn, LogManager *log);
    void finish_ddl(Transaction *txn, LogManager *log);

    static std::unordered_map<txn_id_t, Transaction *> txn_map;

private:
    struct RowKey {
        std::string table;
        Rid rid;
        bool operator==(const RowKey &rhs) const { return table == rhs.table && rid == rhs.rid; }
    };
    struct RowHash {
        size_t operator()(const RowKey &key) const {
            size_t h = std::hash<std::string>{}(key.table);
            h ^= std::hash<int>{}(key.rid.page_no) + 0x9e3779b9 + (h << 6) + (h >> 2);
            h ^= std::hash<int>{}(key.rid.slot_no) + 0x9e3779b9 + (h << 6) + (h >> 2);
            return h;
        }
    };
    struct Version {
        timestamp_t committed_at;
        std::optional<RmRecord> value;
    };
    struct RowHistory {
        std::vector<Version> committed;
        txn_id_t writer = INVALID_TXN_ID;
        std::optional<RmRecord> pending;
    };
    void release_locks(Transaction *txn);
    void finish_transaction(Transaction *txn);
    void begin_log(Transaction *txn, LogManager *log);
    std::unique_ptr<RmRecord> visible_locked(Transaction *txn, const RowKey &key);
    ConcurrencyMode concurrency_mode_;
    LockManager *lock_manager_;
    SmManager *sm_manager_;
    std::recursive_mutex data_mutex_;
    std::atomic<txn_id_t> next_txn_id_{0};
    timestamp_t last_commit_ts_ = 0;
    Watermark running_txns_{0};
    std::unordered_map<txn_id_t, std::unique_ptr<Transaction>> owned_txns_;
    std::unordered_set<txn_id_t> active_;
    std::unordered_map<RowKey, RowHistory, RowHash> versions_;
    std::unordered_map<txn_id_t, std::unordered_set<RowKey, RowHash>> pending_rows_;
};
