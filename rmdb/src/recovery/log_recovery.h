#pragma once

#include <memory>
#include <unordered_map>
#include <vector>
#include "log_manager.h"
#include "system/sm_manager.h"

class RecoveryManager {
public:
    RecoveryManager(DiskManager *disk_manager, BufferPoolManager *buffer_pool_manager,
                    SmManager *sm_manager, LogManager *log_manager = nullptr);
    void analyze();
    void redo();
    void undo();
    txn_id_t get_max_txn_id() { return log_manager_->get_max_txn_id(); }
    lsn_t get_next_lsn() { return log_manager_->get_next_lsn(); }

private:
    DiskManager *disk_manager_;
    BufferPoolManager *buffer_pool_manager_;
    SmManager *sm_manager_;
    std::unique_ptr<LogManager> owned_log_manager_;
    LogManager *log_manager_;
    std::vector<LogRecord> records_;
    std::unordered_map<txn_id_t, lsn_t> active_transactions_;
    bool analyzed_{false};
    bool redone_{false};
};
