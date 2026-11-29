#include "log_manager.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <limits>
#include <unordered_map>
#include "system/sm_manager.h"

namespace {
constexpr uint32_t WAL_MAGIC = 0x524D574C;
constexpr uint32_t FRAME_HEADER = 3 * sizeof(uint32_t);
constexpr uint32_t EXTRA_HEADER = sizeof(lsn_t) + sizeof(Rid) + 3 * sizeof(uint32_t);
constexpr uint32_t MIN_PAYLOAD = LOG_HEADER_SIZE + EXTRA_HEADER;
constexpr uint32_t MAX_PAYLOAD = 1024 * 1024;

uint32_t checksum(const char *data, size_t size) {
    uint32_t hash = 2166136261u;
    for (size_t i = 0; i < size; ++i) {
        hash ^= static_cast<unsigned char>(data[i]);
        hash *= 16777619u;
    }
    return hash;
}

template <typename T> void put(char *dest, size_t &offset, const T &value) {
    std::memcpy(dest + offset, &value, sizeof(value));
    offset += sizeof(value);
}
template <typename T> T take(const char *src, size_t &offset, size_t size) {
    if (offset > size || sizeof(T) > size - offset) throw InternalError("Invalid WAL record length");
    T value;
    std::memcpy(&value, src + offset, sizeof(value));
    offset += sizeof(value);
    return value;
}
}

uint32_t LogRecord::serialized_size() const {
    const size_t size = MIN_PAYLOAD + table_name_.size() + before_image_.size() + after_image_.size();
    if (size > MAX_PAYLOAD) throw InternalError("WAL record is too large");
    return static_cast<uint32_t>(size);
}

void LogRecord::serialize(char *dest) const {
    size_t offset = 0;
    put(dest, offset, log_type_);
    put(dest, offset, lsn_);
    put(dest, offset, serialized_size());
    put(dest, offset, log_tid_);
    put(dest, offset, prev_lsn_);
    put(dest, offset, undo_next_lsn_);
    put(dest, offset, rid_);
    put(dest, offset, static_cast<uint32_t>(table_name_.size()));
    put(dest, offset, static_cast<uint32_t>(before_image_.size()));
    put(dest, offset, static_cast<uint32_t>(after_image_.size()));
    if (!table_name_.empty()) std::memcpy(dest + offset, table_name_.data(), table_name_.size());
    offset += table_name_.size();
    if (!before_image_.empty()) std::memcpy(dest + offset, before_image_.data(), before_image_.size());
    offset += before_image_.size();
    if (!after_image_.empty()) std::memcpy(dest + offset, after_image_.data(), after_image_.size());
}

void LogRecord::deserialize(const char *src) {
    uint32_t size;
    std::memcpy(&size, src + OFFSET_LOG_TOT_LEN, sizeof(size));
    if (size < MIN_PAYLOAD || size > MAX_PAYLOAD) throw InternalError("Invalid WAL payload length");
    size_t offset = 0;
    log_type_ = take<LogType>(src, offset, size);
    if (log_type_ < UPDATE || log_type_ > CHECKPOINT) throw InternalError("Invalid WAL record type");
    lsn_ = take<lsn_t>(src, offset, size);
    log_tot_len_ = take<uint32_t>(src, offset, size);
    log_tid_ = take<txn_id_t>(src, offset, size);
    prev_lsn_ = take<lsn_t>(src, offset, size);
    undo_next_lsn_ = take<lsn_t>(src, offset, size);
    rid_ = take<Rid>(src, offset, size);
    const auto table_size = take<uint32_t>(src, offset, size);
    const auto before_size = take<uint32_t>(src, offset, size);
    const auto after_size = take<uint32_t>(src, offset, size);
    if (static_cast<uint64_t>(offset) + table_size + before_size + after_size != size)
        throw InternalError("Invalid WAL image lengths");
    table_name_.assign(src + offset, table_size);
    offset += table_size;
    before_image_.assign(src + offset, src + offset + before_size);
    offset += before_size;
    after_image_.assign(src + offset, src + offset + after_size);
    if (is_row_change() && (table_name_.empty() || rid_.page_no < RM_FIRST_RECORD_PAGE || rid_.slot_no < 0))
        throw InternalError("Invalid WAL row address");
}

void LogRecord::format_print() {
    std::cout << "WAL type=" << static_cast<int>(log_type_) << " lsn=" << lsn_
              << " txn=" << log_tid_ << " prev=" << prev_lsn_ << '\n';
}

LogManager::LogManager(DiskManager *disk_manager) : disk_manager_(disk_manager) {
    disk_manager_->set_log_manager(this);
    disk_manager_->set_before_page_write([this] { flush_log_to_disk(); });
}

LogManager::~LogManager() {
    if (disk_manager_->get_log_manager() == this) {
        disk_manager_->set_before_page_write({});
        disk_manager_->set_log_manager(nullptr);
    }
}

void LogManager::initialize_locked() {
    if (io_failed_) throw InternalError("WAL I/O failed; restart is required");
    const std::string path = std::filesystem::absolute(LOG_FILE_NAME).lexically_normal().string();
    if (initialized_ && database_path_ == path) return;
    if (initialized_ && log_buffer_.offset_ != 0) throw InternalError("Database changed with pending WAL");
    disk_manager_->close_log();
    database_path_ = path;
    initialized_ = false;
    records_.clear();
    global_lsn_ = 0;
    max_txn_id_ = INVALID_TXN_ID;
    persist_lsn_ = INVALID_LSN;
    const int file_size = disk_manager_->get_file_size(LOG_FILE_NAME);
    if (file_size <= 0) {
        initialized_ = true;
        return;
    }
    std::vector<char> bytes(static_cast<size_t>(file_size));
    if (disk_manager_->read_log(bytes.data(), file_size, 0) != file_size)
        throw InternalError("Cannot read WAL");
    size_t offset = 0;
    while (offset < bytes.size()) {
        const size_t remaining = bytes.size() - offset;
        if (remaining < FRAME_HEADER) break;
        uint32_t magic, size, expected;
        std::memcpy(&magic, bytes.data() + offset, sizeof(magic));
        std::memcpy(&size, bytes.data() + offset + 4, sizeof(size));
        std::memcpy(&expected, bytes.data() + offset + 8, sizeof(expected));
        if (magic != WAL_MAGIC || size < MIN_PAYLOAD || size > MAX_PAYLOAD)
            throw InternalError("Corrupted WAL frame header");
        if (size > remaining - FRAME_HEADER) break;
        const char *payload = bytes.data() + offset + FRAME_HEADER;
        if (checksum(payload, size) != expected) {
            if (FRAME_HEADER + size == remaining) break;
            throw InternalError("Corrupted WAL record before file end");
        }
        uint32_t declared_size;
        std::memcpy(&declared_size, payload + OFFSET_LOG_TOT_LEN, sizeof(declared_size));
        if (declared_size != size) throw InternalError("WAL frame and payload lengths differ");
        LogRecord record;
        record.deserialize(payload);
        if (record.lsn_ < 0 || (!records_.empty() && record.lsn_ <= records_.back().lsn_))
            throw InternalError("Non-increasing WAL LSN");
        records_.push_back(record);
        max_txn_id_ = std::max(max_txn_id_, record.log_tid_);
        persist_lsn_ = record.lsn_;
        offset += FRAME_HEADER + size;
    }
    // 只丢弃未写完整的尾记录；中间损坏必须显式报错。
    if (offset != bytes.size()) disk_manager_->truncate_log(static_cast<int>(offset));
    if (persist_lsn_ == std::numeric_limits<lsn_t>::max()) throw InternalError("WAL LSN exhausted");
    global_lsn_ = persist_lsn_ + 1;
    initialized_ = true;
}

lsn_t LogManager::add_log_to_buffer(LogRecord *record) {
    if (record == nullptr) throw InternalError("Null WAL record");
    std::lock_guard<std::mutex> guard(latch_);
    initialize_locked();
    if (global_lsn_ == std::numeric_limits<lsn_t>::max()) throw InternalError("WAL LSN exhausted");
    const uint32_t size = record->serialized_size();
    const uint32_t frame_size = FRAME_HEADER + size;
    if (frame_size > LOG_BUFFER_SIZE) throw InternalError("WAL frame exceeds log buffer capacity");
    if (log_buffer_.is_full(static_cast<int>(frame_size))) flush_locked();
    record->lsn_ = global_lsn_++;
    record->log_tot_len_ = size;
    char *frame = log_buffer_.buffer_.data() + log_buffer_.offset_;
    std::memcpy(frame, &WAL_MAGIC, sizeof(WAL_MAGIC));
    std::memcpy(frame + 4, &size, sizeof(size));
    record->serialize(frame + FRAME_HEADER);
    const uint32_t hash = checksum(frame + FRAME_HEADER, size);
    std::memcpy(frame + 8, &hash, sizeof(hash));
    log_buffer_.offset_ += static_cast<int>(frame_size);
    records_.push_back(*record);
    max_txn_id_ = std::max(max_txn_id_, record->log_tid_);
    return record->lsn_;
}

void LogManager::flush_locked() {
    if (log_buffer_.offset_ == 0) return;
    try {
        disk_manager_->write_log(log_buffer_.buffer_.data(), log_buffer_.offset_);
        disk_manager_->sync_log();
    } catch (...) {
        // 半次追加不能再次从EOF重试，否则会把不完整尾记录变成中间损坏。
        io_failed_ = true;
        throw;
    }
    log_buffer_.offset_ = 0;
    if (!records_.empty()) persist_lsn_ = records_.back().lsn_;
}

void LogManager::flush_log_to_disk() {
    std::lock_guard<std::mutex> guard(latch_);
    initialize_locked();
    flush_locked();
}

txn_id_t LogManager::get_max_txn_id() {
    std::lock_guard<std::mutex> guard(latch_);
    initialize_locked();
    return max_txn_id_;
}

lsn_t LogManager::get_next_lsn() {
    std::lock_guard<std::mutex> guard(latch_);
    initialize_locked();
    return global_lsn_;
}

std::vector<LogRecord> LogManager::read_records() {
    std::lock_guard<std::mutex> guard(latch_);
    initialize_locked();
    return records_;
}

void LogManager::apply_record(const LogRecord &record, SmManager *sm_manager) {
    if (!record.is_row_change()) return;
    auto it = sm_manager->fhs_.find(record.table_name_);
    if (it == sm_manager->fhs_.end()) throw TableNotFoundError(record.table_name_);
    if (record.after_image_.empty()) {
        it->second->apply_recovery_record(record.rid_, nullptr);
    } else {
        RmRecord value(static_cast<int>(record.after_image_.size()),
                       const_cast<char *>(record.after_image_.data()));
        it->second->apply_recovery_record(record.rid_, &value);
    }
}

void LogManager::rollback_transaction(txn_id_t txn, SmManager *sm_manager) {
    const auto records = read_records();
    std::unordered_map<lsn_t, const LogRecord *> by_lsn;
    lsn_t cursor = INVALID_LSN;
    for (const auto &record : records) {
        by_lsn[record.lsn_] = &record;
        if (record.log_tid_ == txn && record.log_type_ != CHECKPOINT) cursor = record.lsn_;
    }
    if (cursor == INVALID_LSN) return;
    const auto last_type = by_lsn.at(cursor)->log_type_;
    if (last_type == commit || last_type == ABORT) return;
    lsn_t previous = cursor;
    size_t remaining = records.size() + 1;
    while (cursor != INVALID_LSN) {
        if (remaining-- == 0 || by_lsn.count(cursor) == 0)
            throw InternalError("Broken WAL transaction chain");
        const auto &record = *by_lsn.at(cursor);
        if (record.log_tid_ != txn) throw InternalError("WAL transaction chain crosses transactions");
        if (record.log_type_ == COMPENSATION) {
            apply_record(record, sm_manager);
            cursor = record.undo_next_lsn_;
            continue;
        }
        if (record.is_row_change()) {
            CompensationLogRecord compensation(txn, record.table_name_, record.rid_,
                                                record.before_image_, record.prev_lsn_, previous);
            previous = add_log_to_buffer(&compensation);
            flush_log_to_disk();
            apply_record(compensation, sm_manager);
        }
        cursor = record.prev_lsn_;
    }
    AbortLogRecord aborted(txn, previous);
    add_log_to_buffer(&aborted);
    flush_log_to_disk();
}

void LogManager::checkpoint(SmManager *sm_manager) {
    flush_log_to_disk();
    sm_manager->flush_tables();
    txn_id_t saved_max;
    {
        std::lock_guard<std::mutex> guard(latch_);
        saved_max = max_txn_id_;
        try {
            disk_manager_->truncate_log(0);
        } catch (...) {
            io_failed_ = true;
            throw;
        }
        records_.clear();
        log_buffer_.offset_ = 0;
    }
    LogRecord checkpoint_record(CHECKPOINT, saved_max);
    add_log_to_buffer(&checkpoint_record);
    flush_log_to_disk();
}
