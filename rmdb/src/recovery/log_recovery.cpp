#include "log_recovery.h"

#include <algorithm>

RecoveryManager::RecoveryManager(DiskManager *disk_manager, BufferPoolManager *buffer_pool_manager,
                                 SmManager *sm_manager, LogManager *log_manager)
    : disk_manager_(disk_manager), buffer_pool_manager_(buffer_pool_manager), sm_manager_(sm_manager) {
    log_manager_ = log_manager != nullptr ? log_manager : disk_manager_->get_log_manager();
    if (log_manager_ == nullptr) {
        owned_log_manager_ = std::make_unique<LogManager>(disk_manager_);
        log_manager_ = owned_log_manager_.get();
    }
}

void RecoveryManager::analyze() {
    records_ = log_manager_->read_records();
    active_transactions_.clear();
    for (const auto &record : records_) {
        if (record.log_type_ == CHECKPOINT || record.log_tid_ == INVALID_TXN_ID) continue;
        if (record.log_type_ == commit || record.log_type_ == ABORT)
            active_transactions_.erase(record.log_tid_);
        else
            active_transactions_[record.log_tid_] = record.lsn_;
    }
    analyzed_ = true;
    redone_ = false;
}

void RecoveryManager::redo() {
    if (!analyzed_) analyze();
    for (const auto &entry : sm_manager_->fhs_) entry.second->prepare_recovery();
    // 按日志顺序重演行图像，包含补偿记录；重复运行得到同一状态。
    for (const auto &record : records_) LogManager::apply_record(record, sm_manager_);
    redone_ = true;
}

void RecoveryManager::undo() {
    if (!redone_) redo();
    std::vector<std::pair<txn_id_t, lsn_t>> losers(active_transactions_.begin(), active_transactions_.end());
    std::sort(losers.begin(), losers.end(), [](const auto &left, const auto &right) {
        return left.second > right.second;
    });
    for (const auto &entry : losers) log_manager_->rollback_transaction(entry.first, sm_manager_);
    for (const auto &entry : sm_manager_->fhs_) entry.second->rebuild_free_list();
    // 索引是表数据的派生结构，恢复结束后统一重建，避免半写索引。
    sm_manager_->rebuild_indexes();
    sm_manager_->flush_tables();
    active_transactions_.clear();
}
