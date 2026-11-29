#pragma once

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include "log_defs.h"
#include "record/rm_defs.h"

class SmManager;

enum LogType : int { UPDATE = 0, INSERT, DELETE, begin, commit, ABORT, COMPENSATION, CHECKPOINT };

// 行日志保存前后图像；补偿记录只重做，不再次撤销。
class LogRecord {
public:
    LogType log_type_{LogType::begin};
    lsn_t lsn_{INVALID_LSN};
    uint32_t log_tot_len_{0};
    txn_id_t log_tid_{INVALID_TXN_ID};
    lsn_t prev_lsn_{INVALID_LSN};
    lsn_t undo_next_lsn_{INVALID_LSN};
    Rid rid_{INVALID_PAGE_ID, -1};
    std::string table_name_;
    std::vector<char> before_image_;
    std::vector<char> after_image_;

    LogRecord() = default;
    LogRecord(LogType type, txn_id_t txn, lsn_t prev = INVALID_LSN)
        : log_type_(type), log_tid_(txn), prev_lsn_(prev) {}
    virtual ~LogRecord() = default;
    uint32_t serialized_size() const;
    virtual void serialize(char *dest) const;
    virtual void deserialize(const char *src);
    virtual void format_print();
    bool is_row_change() const {
        return log_type_ == INSERT || log_type_ == DELETE || log_type_ == UPDATE ||
               log_type_ == COMPENSATION;
    }
};

class BeginLogRecord : public LogRecord {
public:
    explicit BeginLogRecord(txn_id_t txn = INVALID_TXN_ID, lsn_t prev = INVALID_LSN)
        : LogRecord(LogType::begin, txn, prev) {}
};
class CommitLogRecord : public LogRecord {
public:
    explicit CommitLogRecord(txn_id_t txn = INVALID_TXN_ID, lsn_t prev = INVALID_LSN)
        : LogRecord(LogType::commit, txn, prev) {}
};
class AbortLogRecord : public LogRecord {
public:
    explicit AbortLogRecord(txn_id_t txn = INVALID_TXN_ID, lsn_t prev = INVALID_LSN)
        : LogRecord(LogType::ABORT, txn, prev) {}
};
class InsertLogRecord : public LogRecord {
public:
    InsertLogRecord() : LogRecord(INSERT, INVALID_TXN_ID) {}
    InsertLogRecord(txn_id_t txn, const RmRecord &value, const Rid &rid, const std::string &table,
                    lsn_t prev = INVALID_LSN) : LogRecord(INSERT, txn, prev) {
        rid_ = rid;
        table_name_ = table;
        after_image_.assign(value.data, value.data + value.size);
    }
};
class DeleteLogRecord : public LogRecord {
public:
    DeleteLogRecord() : LogRecord(DELETE, INVALID_TXN_ID) {}
    DeleteLogRecord(txn_id_t txn, const RmRecord &value, const Rid &rid, const std::string &table,
                    lsn_t prev = INVALID_LSN) : LogRecord(DELETE, txn, prev) {
        rid_ = rid;
        table_name_ = table;
        before_image_.assign(value.data, value.data + value.size);
    }
};
class UpdateLogRecord : public LogRecord {
public:
    UpdateLogRecord() : LogRecord(UPDATE, INVALID_TXN_ID) {}
    UpdateLogRecord(txn_id_t txn, const RmRecord &before, const RmRecord &after, const Rid &rid,
                    const std::string &table, lsn_t prev = INVALID_LSN) : LogRecord(UPDATE, txn, prev) {
        rid_ = rid;
        table_name_ = table;
        before_image_.assign(before.data, before.data + before.size);
        after_image_.assign(after.data, after.data + after.size);
    }
};
class CompensationLogRecord : public LogRecord {
public:
    CompensationLogRecord(txn_id_t txn, const std::string &table, const Rid &rid,
                          const std::vector<char> &image, lsn_t undo_next, lsn_t prev)
        : LogRecord(COMPENSATION, txn, prev) {
        table_name_ = table;
        rid_ = rid;
        after_image_ = image;
        undo_next_lsn_ = undo_next;
    }
};

class LogBuffer {
public:
    LogBuffer() : buffer_(LOG_BUFFER_SIZE + 1, 0) {}
    bool is_full(int size) const { return offset_ + size > LOG_BUFFER_SIZE; }
    std::vector<char> buffer_;
    int offset_{0};
};

class LogManager {
public:
    explicit LogManager(DiskManager *disk_manager);
    ~LogManager();
    lsn_t add_log_to_buffer(LogRecord *record);
    void flush_log_to_disk();
    LogBuffer *get_log_buffer() { return &log_buffer_; }
    txn_id_t get_max_txn_id();
    lsn_t get_next_lsn();
    std::vector<LogRecord> read_records();
    void rollback_transaction(txn_id_t txn, SmManager *sm_manager);
    void checkpoint(SmManager *sm_manager);
    static void apply_record(const LogRecord &record, SmManager *sm_manager);

private:
    void initialize_locked();
    void flush_locked();
    std::atomic<lsn_t> global_lsn_{0};
    std::mutex latch_;
    LogBuffer log_buffer_;
    lsn_t persist_lsn_{INVALID_LSN};
    txn_id_t max_txn_id_{INVALID_TXN_ID};
    DiskManager *disk_manager_;
    std::string database_path_;
    bool initialized_{false};
    bool io_failed_{false};
    std::vector<LogRecord> records_;
};
