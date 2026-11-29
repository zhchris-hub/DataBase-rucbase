/* Copyright (c) 2023 Renmin University of China
RMDB is licensed under Mulan PSL v2.
You can use this software according to the terms and conditions of the Mulan PSL v2.
You may obtain a copy of Mulan PSL v2 at:
        http://license.coscl.org.cn/MulanPSL2
THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
See the Mulan PSL v2 for more details. */

#include "lock_manager.h"

bool LockManager::compatible(LockMode a, LockMode b) {
    if (a == LockMode::X || b == LockMode::X) return false;
    if (a == LockMode::IS || b == LockMode::IS) return true;
    return (a == LockMode::S && b == LockMode::S) ||
           (a == LockMode::IX && b == LockMode::IX);
}

LockManager::LockMode LockManager::combine(LockMode a, LockMode b) {
    if (a == b) return a;
    if (a == LockMode::X || b == LockMode::X) return LockMode::X;
    if (a == LockMode::IS) return b;
    if (b == LockMode::IS) return a;
    return LockMode::SIX;
}

bool LockManager::acquire(Transaction *txn, const LockDataId &id, LockMode mode) {
    if (!txn) return true;
    std::lock_guard<std::mutex> guard(latch_);
    auto state = txn->get_state();
    if (state == TransactionState::SHRINKING || state == TransactionState::COMMITTED ||
        state == TransactionState::ABORTED)
        throw TransactionAbortException(txn->get_transaction_id(), AbortReason::LOCK_ON_SHIRINKING);
    auto &holders = locks_[id];
    auto own = holders.find(txn->get_transaction_id());
    auto desired = own == holders.end() ? mode : combine(own->second, mode);
    for (const auto &[owner, held] : holders) {
        if (owner != txn->get_transaction_id() && !compatible(desired, held))
            throw TransactionAbortException(txn->get_transaction_id(), AbortReason::DEADLOCK_PREVENTION);
    }
    holders[txn->get_transaction_id()] = desired;
    txn->get_lock_set()->insert(id);
    txn->set_state(TransactionState::GROWING);
    return true;
}

bool LockManager::lock_shared_on_record(Transaction *txn, const Rid &rid, int fd) {
    lock_IS_on_table(txn, fd);
    return acquire(txn, LockDataId(fd, rid, LockDataType::RECORD), LockMode::S);
}
bool LockManager::lock_exclusive_on_record(Transaction *txn, const Rid &rid, int fd) {
    lock_IX_on_table(txn, fd);
    return acquire(txn, LockDataId(fd, rid, LockDataType::RECORD), LockMode::X);
}
bool LockManager::lock_shared_on_table(Transaction *txn, int fd) {
    return acquire(txn, LockDataId(fd, LockDataType::TABLE), LockMode::S);
}
bool LockManager::lock_exclusive_on_table(Transaction *txn, int fd) {
    return acquire(txn, LockDataId(fd, LockDataType::TABLE), LockMode::X);
}
bool LockManager::lock_IS_on_table(Transaction *txn, int fd) {
    return acquire(txn, LockDataId(fd, LockDataType::TABLE), LockMode::IS);
}
bool LockManager::lock_IX_on_table(Transaction *txn, int fd) {
    return acquire(txn, LockDataId(fd, LockDataType::TABLE), LockMode::IX);
}
bool LockManager::unlock(Transaction *txn, LockDataId id) {
    if (!txn) return false;
    std::lock_guard<std::mutex> guard(latch_);
    auto found = locks_.find(id);
    if (found == locks_.end() || found->second.erase(txn->get_transaction_id()) == 0) return false;
    if (found->second.empty()) locks_.erase(found);
    txn->get_lock_set()->erase(id);
    if (txn->get_state() == TransactionState::GROWING) txn->set_state(TransactionState::SHRINKING);
    return true;
}
