/* Copyright (c) 2023 Renmin University of China
RMDB is licensed under Mulan PSL v2.
You can use this software according to the terms and conditions of the Mulan PSL v2.
You may obtain a copy of Mulan PSL v2 at:
        http://license.coscl.org.cn/MulanPSL2
THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
See the Mulan PSL v2 for more details. */

#include "transaction_manager.h"
#include "record/rm_scan.h"
#include <algorithm>
#include <set>

std::unordered_map<txn_id_t, Transaction *> TransactionManager::txn_map;

TransactionManager::~TransactionManager() {
    for (auto &[id, txn] : owned_txns_) txn_map.erase(id);
}

void TransactionManager::set_concurrency_mode(ConcurrencyMode mode) {
    auto guard = mutation_guard();
    if (!active_.empty()) throw RMDBError("Cannot change concurrency mode during a transaction");
    if (mode == ConcurrencyMode::BASIC_TO) throw RMDBError("Timestamp ordering is not supported");
    concurrency_mode_ = mode;
    versions_.clear();
}

void TransactionManager::begin_log(Transaction *txn, LogManager *log) {
    if (!log) return;
    BeginLogRecord entry(txn->get_transaction_id());
    txn->set_prev_lsn(log->add_log_to_buffer(&entry));
}

Transaction *TransactionManager::begin(Transaction *txn, LogManager *log) {
    auto guard = mutation_guard();
    const bool allocated = txn == nullptr;
    if (!txn) {
        if (log) next_txn_id_.store(std::max(next_txn_id_.load(), log->get_max_txn_id() + 1));
        auto created = std::make_unique<Transaction>(next_txn_id_++);
        txn = created.get();
        owned_txns_.emplace(txn->get_transaction_id(), std::move(created));
    }
    if (active_.count(txn->get_transaction_id())) throw RMDBError("Transaction is already active");
    txn->set_state(TransactionState::GROWING);
    txn->set_isolation_level(is_mvcc() ? IsolationLevel::SNAPSHOT_ISOLATION : IsolationLevel::SERIALIZABLE);
    txn->set_txn_mode(false);
    txn->set_read_ts(last_commit_ts_);
    txn->set_start_ts(last_commit_ts_);
    txn->set_commit_ts(INVALID_TS);
    txn->set_prev_lsn(INVALID_LSN);
    txn_map[txn->get_transaction_id()] = txn;
    try {
        begin_log(txn, log);
    } catch (...) {
        auto id = txn->get_transaction_id();
        txn->set_state(TransactionState::ABORTED);
        txn_map.erase(id);
        if (allocated) owned_txns_.erase(id);
        throw;
    }
    active_.insert(txn->get_transaction_id());
    running_txns_.AddTxn(txn->get_read_ts());
    return txn;
}

Transaction *TransactionManager::get_transaction(txn_id_t id) {
    auto guard = mutation_guard();
    if (!active_.count(id)) return nullptr;
    auto it = txn_map.find(id);
    return it == txn_map.end() ? nullptr : it->second;
}

void TransactionManager::release_transaction(txn_id_t id) {
    auto guard = mutation_guard();
    if (active_.count(id)) throw RMDBError("Cannot release an active transaction");
    txn_map.erase(id);
    owned_txns_.erase(id);
}

size_t TransactionManager::retained_transaction_count() {
    auto guard = mutation_guard();
    return owned_txns_.size();
}

void TransactionManager::acquire_read(Transaction *txn, int fd) {
    if (!txn) return;
    lock_manager_->lock_shared_on_table(txn, CATALOG_LOCK_ID);
    if (!is_mvcc()) lock_manager_->lock_shared_on_table(txn, fd);
}

void TransactionManager::acquire_write(Transaction *txn, const std::string &table, int fd) {
    if (!txn) return;
    lock_manager_->lock_shared_on_table(txn, CATALOG_LOCK_ID);
    // 写事务按表互斥，快照读不持表锁；索引维护和回滚不会覆盖其他写者。
    lock_manager_->lock_exclusive_on_table(txn, fd);
    txn->touched_tables_.insert(table);
}

void TransactionManager::prepare_write(Transaction *txn, const std::string &table, Rid rid,
                                       const RmRecord *before, bool insertion) {
    if (!is_mvcc() || !txn) return;
    auto guard = mutation_guard();
    RowKey key{table, rid};
    auto [it, fresh] = versions_.try_emplace(key);
    auto &history = it->second;
    if (fresh) {
        history.committed.push_back({0, before ? std::optional<RmRecord>(*before) : std::nullopt});
    }
    if (history.writer != INVALID_TXN_ID && history.writer != txn->get_transaction_id())
        throw TransactionAbortException(txn->get_transaction_id(), AbortReason::WRITE_CONFLICT);
    if (!insertion && history.writer != txn->get_transaction_id() &&
        history.committed.front().committed_at > txn->get_read_ts())
        throw TransactionAbortException(txn->get_transaction_id(), AbortReason::WRITE_CONFLICT);
    if (history.writer == INVALID_TXN_ID) {
        history.writer = txn->get_transaction_id();
        history.pending = before ? std::optional<RmRecord>(*before) : std::nullopt;
    }
    pending_rows_[txn->get_transaction_id()].insert(key);
}

void TransactionManager::publish_write(Transaction *txn, const std::string &table, Rid rid,
                                       const RmRecord *after) {
    if (!is_mvcc() || !txn) return;
    auto guard = mutation_guard();
    auto &history = versions_.at(RowKey{table, rid});
    history.pending = after ? std::optional<RmRecord>(*after) : std::nullopt;
}

std::unique_ptr<RmRecord> TransactionManager::visible_locked(Transaction *txn, const RowKey &key) {
    auto it = versions_.find(key);
    if (is_mvcc() && txn && it != versions_.end()) {
        auto &history = it->second;
        if (history.writer == txn->get_transaction_id())
            return history.pending ? std::make_unique<RmRecord>(*history.pending) : nullptr;
        for (auto &version : history.committed) {
            if (version.committed_at <= txn->get_read_ts())
                return version.value ? std::make_unique<RmRecord>(*version.value) : nullptr;
        }
        return nullptr;
    }
    auto *fh = sm_manager_->fhs_.at(key.table).get();
    if (!fh->is_record(key.rid)) return nullptr;
    return fh->get_record(key.rid, nullptr);
}

std::unique_ptr<RmRecord> TransactionManager::read_visible(Transaction *txn,
                                                         const std::string &table, Rid rid) {
    auto *fh = sm_manager_->fhs_.at(table).get();
    acquire_read(txn, fh->GetFd());
    auto guard = mutation_guard();
    return visible_locked(txn, RowKey{table, rid});
}

std::vector<TransactionManager::VisibleRow> TransactionManager::scan_visible(
    Transaction *txn, const std::string &table) {
    auto *fh = sm_manager_->fhs_.at(table).get();
    acquire_read(txn, fh->GetFd());
    auto guard = mutation_guard();
    std::set<std::pair<int, int>> candidates;
    for (RmScan scan(fh); !scan.is_end(); scan.next()) {
        auto rid = scan.rid();
        candidates.emplace(rid.page_no, rid.slot_no);
    }
    if (is_mvcc()) {
        for (const auto &[key, history] : versions_)
            if (key.table == table) candidates.emplace(key.rid.page_no, key.rid.slot_no);
    }
    std::vector<VisibleRow> result;
    for (auto [page, slot] : candidates) {
        Rid rid{page, slot};
        auto record = visible_locked(txn, RowKey{table, rid});
        if (record) result.emplace_back(rid, *record);
    }
    return result;
}

void TransactionManager::release_locks(Transaction *txn) {
    auto locks = *txn->get_lock_set();
    for (const auto &id : locks) lock_manager_->unlock(txn, id);
}
void TransactionManager::finish_transaction(Transaction *txn) {
    if (active_.erase(txn->get_transaction_id())) running_txns_.RemoveTxn(txn->get_read_ts());
    txn->clear_write_set();
    txn->touched_tables_.clear();
    pending_rows_.erase(txn->get_transaction_id());
}

void TransactionManager::commit(Transaction *txn, LogManager *log) {
    if (!txn) return;
    auto guard = mutation_guard();
    if (txn->get_state() == TransactionState::COMMITTED || txn->get_state() == TransactionState::ABORTED) return;
    if (log) {
        CommitLogRecord entry(txn->get_transaction_id(), txn->get_prev_lsn());
        txn->set_prev_lsn(log->add_log_to_buffer(&entry));
        log->flush_log_to_disk();
    }
    auto commit_ts = ++last_commit_ts_;
    auto pending = pending_rows_.find(txn->get_transaction_id());
    if (pending != pending_rows_.end()) {
        for (const auto &key : pending->second) {
            auto &history = versions_.at(key);
            history.committed.insert(history.committed.begin(), Version{commit_ts, history.pending});
            history.pending.reset();
            history.writer = INVALID_TXN_ID;
        }
    }
    txn->set_commit_ts(commit_ts);
    txn->set_state(TransactionState::COMMITTED);
    running_txns_.UpdateCommitTs(commit_ts);
    release_locks(txn);
    finish_transaction(txn);
    GarbageCollection();
}

void TransactionManager::abort(Transaction *txn, LogManager *log) {
    if (!txn) return;
    auto guard = mutation_guard();
    if (txn->get_state() == TransactionState::COMMITTED || txn->get_state() == TransactionState::ABORTED) return;
    if (log) {
        log->rollback_transaction(txn->get_transaction_id(), sm_manager_);
    } else {
        auto writes = txn->get_write_set();
        for (auto it = writes->rbegin(); it != writes->rend(); ++it) {
            auto *entry = *it;
            auto *fh = sm_manager_->fhs_.at(entry->GetTableName()).get();
            fh->apply_recovery_record(entry->GetRid(),
                entry->GetWriteType() == WType::INSERT_TUPLE ? nullptr : &entry->GetRecord());
        }
    }
    for (const auto &table : txn->touched_tables_) sm_manager_->rebuild_indexes(table);
    auto pending = pending_rows_.find(txn->get_transaction_id());
    if (pending != pending_rows_.end()) {
        for (const auto &key : pending->second) {
            auto &history = versions_.at(key);
            history.pending.reset();
            history.writer = INVALID_TXN_ID;
        }
    }
    txn->set_state(TransactionState::ABORTED);
    release_locks(txn);
    finish_transaction(txn);
    GarbageCollection();
}

void TransactionManager::GarbageCollection() {
    auto guard = mutation_guard();
    auto watermark = GetWatermark();
    for (auto &[key, history] : versions_) {
        auto &chain = history.committed;
        for (size_t i = 0; i < chain.size(); ++i) {
            if (chain[i].committed_at <= watermark) {
                chain.erase(chain.begin() + i + 1, chain.end());
                break;
            }
        }
    }
}

size_t TransactionManager::version_count() {
    auto guard = mutation_guard();
    size_t count = 0;
    for (auto &[key, history] : versions_) count += history.committed.size();
    return count;
}
size_t TransactionManager::active_count() {
    auto guard = mutation_guard();
    return active_.size();
}

void TransactionManager::prepare_ddl(Transaction *txn, LogManager *log) {
    auto guard = mutation_guard();
    if (!txn || txn->get_txn_mode()) throw RMDBError("DDL requires an autocommit statement");
    if (active_.size() != 1 || !active_.count(txn->get_transaction_id()))
        throw RMDBError("DDL requires no other active transactions");
    lock_manager_->lock_exclusive_on_table(txn, CATALOG_LOCK_ID);
    if (log) {
        log->checkpoint(sm_manager_);
        txn->set_prev_lsn(INVALID_LSN);
        begin_log(txn, log);
    }
}
void TransactionManager::finish_ddl(Transaction *txn, LogManager *log) {
    auto guard = mutation_guard();
    versions_.clear();
    if (log) {
        log->checkpoint(sm_manager_);
        txn->set_prev_lsn(INVALID_LSN);
        begin_log(txn, log);
    }
}
