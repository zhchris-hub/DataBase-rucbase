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

/**
 * @description: 申请行级共享锁
 * @return {bool} 加锁是否成功
 * @param {Transaction*} txn 要申请锁的事务对象指针
 * @param {Rid&} rid 加锁的目标记录ID 记录所在的表的fd
 * @param {int} tab_fd
 */
bool LockManager::lock_shared_on_record(Transaction* txn, const Rid& rid, int tab_fd) {
    if(txn->get_state() == TransactionState::SHRINKING)
    {
        throw TransactionAbortException(txn->get_transaction_id(), AbortReason::LOCK_ON_SHIRINKING);
    }
    LockDataId lock_data_id(tab_fd, rid, LockDataType::RECORD);
    std::unique_lock<std::mutex> lock(latch_);
    auto &queue_ = lock_table_[lock_data_id];

    for(auto &req : queue_.request_queue_)
    {
        if(req.txn_id_ == txn->get_transaction_id())
        {
            return true;
        }
    }

    if(queue_.group_lock_mode_ == GroupLockMode::X)
    {
        throw TransactionAbortException(txn->get_transaction_id(), AbortReason::UPGRADE_CONFLICT);
    }
    LockRequest new_request(txn->get_transaction_id(), LockMode::SHARED, true);
    queue_.request_queue_.push_back(new_request);
    if(queue_.group_lock_mode_ == GroupLockMode::NON_LOCK)
    {
        queue_.group_lock_mode_ = GroupLockMode::S;
    }
    txn->get_lock_set()->insert(lock_data_id);
    return true;
}

/**
 * @description: 申请行级排他锁
 * @return {bool} 加锁是否成功
 * @param {Transaction*} txn 要申请锁的事务对象指针
 * @param {Rid&} rid 加锁的目标记录ID
 * @param {int} tab_fd 记录所在的表的fd
 */
bool LockManager::lock_exclusive_on_record(Transaction* txn, const Rid& rid, int tab_fd) {
    if(txn->get_state() == TransactionState::SHRINKING)
    {
        throw TransactionAbortException(txn->get_transaction_id(), AbortReason::LOCK_ON_SHIRINKING);
    }
    LockDataId lock_data_id(tab_fd, rid, LockDataType::RECORD);
    std::unique_lock<std::mutex> lock(latch_);
    auto &queue_ = lock_table_[lock_data_id];

    for(auto &req : queue_.request_queue_)
    {
        if(req.txn_id_ == txn->get_transaction_id())
        {
            return true;
        }
    }

    if(queue_.group_lock_mode_ == GroupLockMode::S || queue_.group_lock_mode_ == GroupLockMode::X)
    {
        throw TransactionAbortException(txn->get_transaction_id(), AbortReason::UPGRADE_CONFLICT);
    }
    LockRequest new_request(txn->get_transaction_id(), LockMode::EXCLUSIVE, true);
    queue_.request_queue_.push_back(new_request);
    if(queue_.group_lock_mode_ == GroupLockMode::NON_LOCK)
    {
        queue_.group_lock_mode_ = GroupLockMode::X;
    }
    txn->get_lock_set()->insert(lock_data_id);
    return true;
}

/**
 * @description: 申请表级读锁
 * @return {bool} 返回加锁是否成功
 * @param {Transaction*} txn 要申请锁的事务对象指针
 * @param {int} tab_fd 目标表的fd
 */
bool LockManager::lock_shared_on_table(Transaction* txn, int tab_fd) {
    if(txn->get_state() == TransactionState::SHRINKING)
    {
        throw TransactionAbortException(txn->get_transaction_id(), AbortReason::LOCK_ON_SHIRINKING);
    }
    LockDataId lock_data_id(tab_fd, LockDataType::TABLE);
    std::unique_lock<std::mutex> lock(latch_);
    auto &queue_ = lock_table_[lock_data_id];

    for(auto &req : queue_.request_queue_)
    {
        if(req.txn_id_ == txn->get_transaction_id())
        {
            return true;
        }
    }

    if(queue_.group_lock_mode_ == GroupLockMode::IX || queue_.group_lock_mode_ == GroupLockMode::X)
    {
        throw TransactionAbortException(txn->get_transaction_id(), AbortReason::UPGRADE_CONFLICT);
    }
    LockRequest new_request(txn->get_transaction_id(), LockMode::SHARED, true);
    queue_.request_queue_.push_back(new_request);
    if(queue_.group_lock_mode_ == GroupLockMode::NON_LOCK || queue_.group_lock_mode_ == GroupLockMode::IS)
    {
        queue_.group_lock_mode_ = GroupLockMode::S;
    }
    txn->get_lock_set()->insert(lock_data_id);
    return true;
}

/**
 * @description: 申请表级写锁
 * @return {bool} 返回加锁是否成功
 * @param {Transaction*} txn 要申请锁的事务对象指针
 * @param {int} tab_fd 目标表的fd
 */
bool LockManager::lock_exclusive_on_table(Transaction* txn, int tab_fd) {
    if(txn->get_state() == TransactionState::SHRINKING)
    {
        throw TransactionAbortException(txn->get_transaction_id(), AbortReason::LOCK_ON_SHIRINKING);
    }
    LockDataId lock_data_id(tab_fd, LockDataType::TABLE);
    std::unique_lock<std::mutex> lock(latch_);
    auto &queue_ = lock_table_[lock_data_id];

    for(auto &req : queue_.request_queue_)
    {
        if(req.txn_id_ == txn->get_transaction_id())
        {
            return true;
        }
    }

    if(queue_.group_lock_mode_ != GroupLockMode::NON_LOCK)
    {
        throw TransactionAbortException(txn->get_transaction_id(), AbortReason::UPGRADE_CONFLICT);
    }
    LockRequest new_request(txn->get_transaction_id(), LockMode::EXCLUSIVE, true);
    queue_.request_queue_.push_back(new_request);
    if(queue_.group_lock_mode_ == GroupLockMode::NON_LOCK)
    {
        queue_.group_lock_mode_ = GroupLockMode::X;
    }
    txn->get_lock_set()->insert(lock_data_id);
    return true;
}

/**
 * @description: 申请表级意向读锁
 * @return {bool} 返回加锁是否成功
 * @param {Transaction*} txn 要申请锁的事务对象指针
 * @param {int} tab_fd 目标表的fd
 */
bool LockManager::lock_IS_on_table(Transaction* txn, int tab_fd) {
    //检查事务事都处于 SHRINKING 状态，如果处于，不允许再加锁
    if(txn->get_state() == TransactionState::SHRINKING) {
        throw TransactionAbortException(txn->get_transaction_id(), AbortReason::LOCK_ON_SHIRINKING);
    }
    //构造锁ID
    LockDataId lock_data_id(tab_fd, LockDataType::TABLE);
    std::unique_lock<std::mutex> lock(latch_);
    auto &queue_ = lock_table_[lock_data_id];

    //检查是否已经持有锁
    for(auto &req : queue_.request_queue_)
    {
        if(req.txn_id_ == txn->get_transaction_id())
        {
            return true;
        }
    }

    //检查锁是否与X不兼容
    if(queue_.group_lock_mode_ == GroupLockMode::X) {
        throw TransactionAbortException(txn->get_transaction_id(), AbortReason::UPGRADE_CONFLICT);
    }
    //加入队列并授予锁
    LockRequest new_request(txn->get_transaction_id(), LockMode::INTENTION_SHARED, true);
    queue_.request_queue_.push_back(new_request);
    
    //更新 group_lock_mode_
    if(queue_.group_lock_mode_ == GroupLockMode::NON_LOCK) {
        queue_.group_lock_mode_ = GroupLockMode::IS;
    }
    txn->get_lock_set()->insert(lock_data_id);
    

    return true;
}

/**
 * @description: 申请表级意向写锁
 * @return {bool} 返回加锁是否成功
 * @param {Transaction*} txn 要申请锁的事务对象指针
 * @param {int} tab_fd 目标表的fd
 */
bool LockManager::lock_IX_on_table(Transaction* txn, int tab_fd) {
    //执行流程和上面lock_IS_on_table一模一样
    if(txn->get_state() == TransactionState::SHRINKING)
    {
        throw TransactionAbortException(txn->get_transaction_id(), AbortReason::LOCK_ON_SHIRINKING);
    }
    LockDataId lock_data_id(tab_fd, LockDataType::TABLE);
    std::unique_lock<std::mutex> lock(latch_);
    auto &queue_ = lock_table_[lock_data_id];

    for(auto &req : queue_.request_queue_)
    {
        if(req.txn_id_ == txn->get_transaction_id())
        {
            return true;
        }
    }
    //兼容性判断
    if(queue_.group_lock_mode_ == GroupLockMode::X || queue_.group_lock_mode_ == GroupLockMode::S)
    {
        throw TransactionAbortException(txn->get_transaction_id(), AbortReason::UPGRADE_CONFLICT);
    }
    LockRequest new_request(txn->get_transaction_id(), LockMode::INTENTION_EXCLUSIVE, true);
    queue_.request_queue_.push_back(new_request);
    if(queue_.group_lock_mode_ == GroupLockMode::NON_LOCK || queue_.group_lock_mode_ == GroupLockMode::IS)
    {
        queue_.group_lock_mode_ = GroupLockMode::IX;
    }
    txn->get_lock_set()->insert(lock_data_id);
    return true;
}

/**
 * @description: 释放锁
 * @return {bool} 返回解锁是否成功
 * @param {Transaction*} txn 要释放锁的事务对象指针
 * @param {LockDataId} lock_data_id 要释放的锁ID
 */
bool LockManager::unlock(Transaction* txn, LockDataId lock_data_id) {
    std::unique_lock<std::mutex> lock(latch_);
    auto &queue_ = lock_table_[lock_data_id];
    //遍历删除对应的锁申请
    for(auto it = queue_.request_queue_.begin(); it != queue_.request_queue_.end(); ++it)
    {
        if(it->txn_id_ == txn->get_transaction_id())
        {
            queue_.request_queue_.erase(it);
            break;
        }
    }
    queue_.group_lock_mode_ = GroupLockMode::NON_LOCK;
    //遍历找到当前队列中最强的GroupLockMode
    for(auto &req : queue_.request_queue_)
    {
        GroupLockMode mode = GroupLockMode::NON_LOCK;
        if(req.lock_mode_ == LockMode::SHARED)
        {
            mode = GroupLockMode::S;
        }
        else if(req.lock_mode_ == LockMode::EXCLUSIVE)
        {
            mode = GroupLockMode::X;
        }
        else if(req.lock_mode_ == LockMode::INTENTION_SHARED)
        {
            mode = GroupLockMode::IS;
        }
        else if(req.lock_mode_ == LockMode::INTENTION_EXCLUSIVE)
        {
            mode = GroupLockMode::IX;
        }

        if(mode > queue_.group_lock_mode_)
        {
            queue_.group_lock_mode_ = mode;
        }
    }
    txn->set_state(TransactionState::SHRINKING);
    txn->get_lock_set()->erase(lock_data_id);
    return true;
}