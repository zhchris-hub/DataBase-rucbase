#include "rm_file_handle.h"

#include <algorithm>

RmFileHandle::RmFileHandle(DiskManager *disk_manager, BufferPoolManager *buffer_pool_manager, int fd)
    : disk_manager_(disk_manager), buffer_pool_manager_(buffer_pool_manager), fd_(fd) {
    disk_manager_->read_page(fd_, RM_FILE_HDR_PAGE, reinterpret_cast<char *>(&file_hdr_), sizeof(file_hdr_));
    if (file_hdr_.record_size <= 0 || file_hdr_.record_size > RM_MAX_RECORD_SIZE ||
        file_hdr_.num_records_per_page <= 0 || file_hdr_.bitmap_size <= 0 ||
        static_cast<int64_t>(Page::OFFSET_PAGE_HDR) + sizeof(RmPageHdr) + file_hdr_.bitmap_size +
            static_cast<int64_t>(file_hdr_.num_records_per_page) * file_hdr_.record_size > PAGE_SIZE ||
        file_hdr_.bitmap_size < (file_hdr_.num_records_per_page + 7) / 8)
        throw InternalError("Invalid record file header");
    disk_manager_->set_fd2pageno(fd_, file_hdr_.num_pages);
}

void RmFileHandle::flush_file_header() const {
    std::lock_guard<std::recursive_mutex> guard(latch_);
    char header[PAGE_SIZE]{};
    std::memcpy(header, &file_hdr_, sizeof(file_hdr_));
    disk_manager_->write_page(fd_, RM_FILE_HDR_PAGE, header, PAGE_SIZE);
}

void RmFileHandle::validate_rid(const Rid &rid) const {
    if (rid.page_no < RM_FIRST_RECORD_PAGE || rid.page_no >= file_hdr_.num_pages ||
        rid.slot_no < 0 || rid.slot_no >= file_hdr_.num_records_per_page)
        throw RecordNotFoundError(rid.page_no, rid.slot_no);
}

bool RmFileHandle::is_record(const Rid &rid) const {
    std::lock_guard<std::recursive_mutex> guard(latch_);
    if (rid.page_no < RM_FIRST_RECORD_PAGE || rid.page_no >= file_hdr_.num_pages ||
        rid.slot_no < 0 || rid.slot_no >= file_hdr_.num_records_per_page) return false;
    auto handle = fetch_page_handle(rid.page_no);
    const bool present = Bitmap::is_set(handle.bitmap, rid.slot_no);
    buffer_pool_manager_->unpin_page(handle.page->get_page_id(), false);
    return present;
}

std::unique_ptr<RmRecord> RmFileHandle::get_record(const Rid &rid, Context *) const {
    std::lock_guard<std::recursive_mutex> guard(latch_);
    validate_rid(rid);
    auto handle = fetch_page_handle(rid.page_no);
    if (!Bitmap::is_set(handle.bitmap, rid.slot_no)) {
        buffer_pool_manager_->unpin_page(handle.page->get_page_id(), false);
        throw RecordNotFoundError(rid.page_no, rid.slot_no);
    }
    auto result = std::make_unique<RmRecord>(file_hdr_.record_size, handle.get_slot(rid.slot_no));
    buffer_pool_manager_->unpin_page(handle.page->get_page_id(), false);
    return result;
}

lsn_t RmFileHandle::append_row_log(Context *context, LogType type, const Rid &rid,
                                 const char *before, const char *after) {
    if (context == nullptr || context->txn_ == nullptr || context->log_mgr_ == nullptr ||
        context->suppress_logging_) return INVALID_LSN;
    LogRecord record(type, context->txn_->get_transaction_id(), context->txn_->get_prev_lsn());
    record.table_name_ = disk_manager_->get_file_name(fd_);
    record.rid_ = rid;
    if (before != nullptr) record.before_image_.assign(before, before + file_hdr_.record_size);
    if (after != nullptr) record.after_image_.assign(after, after + file_hdr_.record_size);
    const lsn_t lsn = context->log_mgr_->add_log_to_buffer(&record);
    context->txn_->set_prev_lsn(lsn);
    return lsn;
}

Rid RmFileHandle::insert_record(const char *buf, Context *context) {
    std::lock_guard<std::recursive_mutex> guard(latch_);
    auto handle = create_page_handle();
    const int slot = Bitmap::first_bit(false, handle.bitmap, file_hdr_.num_records_per_page);
    if (slot == file_hdr_.num_records_per_page) {
        buffer_pool_manager_->unpin_page(handle.page->get_page_id(), false);
        throw InternalError("Free-page list points to a full page");
    }
    const Rid rid{handle.page->get_page_id().page_no, slot};
    lsn_t lsn;
    try { lsn = append_row_log(context, INSERT, rid, nullptr, buf); }
    catch (...) { buffer_pool_manager_->unpin_page(handle.page->get_page_id(), false); throw; }
    std::memcpy(handle.get_slot(slot), buf, file_hdr_.record_size);
    Bitmap::set(handle.bitmap, slot);
    ++handle.page_hdr->num_records;
    if (lsn != INVALID_LSN) handle.page->set_page_lsn(lsn);
    if (handle.page_hdr->num_records == file_hdr_.num_records_per_page) remove_free_page(rid.page_no);
    buffer_pool_manager_->unpin_page(handle.page->get_page_id(), true);
    flush_file_header();
    return rid;
}

void RmFileHandle::insert_record(const Rid &rid, const char *buf) {
    RmRecord value(file_hdr_.record_size, buf);
    apply_recovery_record(rid, &value);
}

void RmFileHandle::delete_record(const Rid &rid, Context *context) {
    std::lock_guard<std::recursive_mutex> guard(latch_);
    validate_rid(rid);
    auto handle = fetch_page_handle(rid.page_no);
    if (!Bitmap::is_set(handle.bitmap, rid.slot_no)) {
        buffer_pool_manager_->unpin_page(handle.page->get_page_id(), false);
        throw RecordNotFoundError(rid.page_no, rid.slot_no);
    }
    lsn_t lsn;
    try { lsn = append_row_log(context, DELETE, rid, handle.get_slot(rid.slot_no), nullptr); }
    catch (...) { buffer_pool_manager_->unpin_page(handle.page->get_page_id(), false); throw; }
    const bool was_full = handle.page_hdr->num_records == file_hdr_.num_records_per_page;
    Bitmap::reset(handle.bitmap, rid.slot_no);
    --handle.page_hdr->num_records;
    if (lsn != INVALID_LSN) handle.page->set_page_lsn(lsn);
    if (was_full) release_page_handle(handle);
    buffer_pool_manager_->unpin_page(handle.page->get_page_id(), true);
    flush_file_header();
}

void RmFileHandle::update_record(const Rid &rid, const char *buf, Context *context) {
    std::lock_guard<std::recursive_mutex> guard(latch_);
    validate_rid(rid);
    auto handle = fetch_page_handle(rid.page_no);
    if (!Bitmap::is_set(handle.bitmap, rid.slot_no)) {
        buffer_pool_manager_->unpin_page(handle.page->get_page_id(), false);
        throw RecordNotFoundError(rid.page_no, rid.slot_no);
    }
    lsn_t lsn;
    try { lsn = append_row_log(context, UPDATE, rid, handle.get_slot(rid.slot_no), buf); }
    catch (...) { buffer_pool_manager_->unpin_page(handle.page->get_page_id(), false); throw; }
    std::memcpy(handle.get_slot(rid.slot_no), buf, file_hdr_.record_size);
    if (lsn != INVALID_LSN) handle.page->set_page_lsn(lsn);
    buffer_pool_manager_->unpin_page(handle.page->get_page_id(), true);
}

RmPageHandle RmFileHandle::fetch_page_handle(int page_no) const {
    if (page_no < RM_FIRST_RECORD_PAGE || page_no >= file_hdr_.num_pages)
        throw PageNotExistError(disk_manager_->get_file_name(fd_), page_no);
    Page *page = buffer_pool_manager_->fetch_page({fd_, page_no});
    if (page == nullptr) throw InternalError("Record buffer pool is full");
    return RmPageHandle(&file_hdr_, page);
}

RmPageHandle RmFileHandle::create_new_page_handle() {
    std::lock_guard<std::recursive_mutex> guard(latch_);
    PageId page_id{fd_, INVALID_PAGE_ID};
    Page *page = buffer_pool_manager_->new_page(&page_id);
    if (page == nullptr) throw InternalError("Record buffer pool is full");
    RmPageHandle handle(&file_hdr_, page);
    page->set_page_lsn(INVALID_LSN);
    handle.page_hdr->num_records = 0;
    handle.page_hdr->next_free_page_no = file_hdr_.first_free_page_no;
    Bitmap::init(handle.bitmap, file_hdr_.bitmap_size);
    file_hdr_.first_free_page_no = page_id.page_no;
    file_hdr_.num_pages = std::max(file_hdr_.num_pages, page_id.page_no + 1);
    // 空页先落盘，再发布页数；记录内容仍按WAL协议写入。
    disk_manager_->write_page(fd_, page_id.page_no, page->get_data(), PAGE_SIZE);
    flush_file_header();
    return handle;
}

RmPageHandle RmFileHandle::create_page_handle() {
    if (file_hdr_.first_free_page_no == RM_NO_PAGE) return create_new_page_handle();
    return fetch_page_handle(file_hdr_.first_free_page_no);
}

void RmFileHandle::release_page_handle(RmPageHandle &handle) {
    handle.page_hdr->next_free_page_no = file_hdr_.first_free_page_no;
    file_hdr_.first_free_page_no = handle.page->get_page_id().page_no;
}

void RmFileHandle::remove_free_page(int page_no) {
    int previous = RM_NO_PAGE;
    int current = file_hdr_.first_free_page_no;
    int remaining = file_hdr_.num_pages;
    while (current != RM_NO_PAGE && remaining-- > 0) {
        auto handle = fetch_page_handle(current);
        const int next = handle.page_hdr->next_free_page_no;
        if (current == page_no) {
            handle.page_hdr->next_free_page_no = RM_NO_PAGE;
            buffer_pool_manager_->unpin_page(handle.page->get_page_id(), true);
            if (previous == RM_NO_PAGE) file_hdr_.first_free_page_no = next;
            else {
                auto parent = fetch_page_handle(previous);
                parent.page_hdr->next_free_page_no = next;
                buffer_pool_manager_->unpin_page(parent.page->get_page_id(), true);
            }
            return;
        }
        buffer_pool_manager_->unpin_page(handle.page->get_page_id(), false);
        previous = current;
        current = next;
    }
    throw InternalError("Corrupted record free-page list");
}

void RmFileHandle::apply_recovery_record(const Rid &rid, const RmRecord *value) {
    std::lock_guard<std::recursive_mutex> guard(latch_);
    if (rid.page_no < RM_FIRST_RECORD_PAGE || rid.slot_no < 0 || rid.slot_no >= file_hdr_.num_records_per_page)
        throw RecordNotFoundError(rid.page_no, rid.slot_no);
    if (value != nullptr && value->size != file_hdr_.record_size) throw InvalidRecordSizeError(value->size);
    if (value == nullptr && rid.page_no >= file_hdr_.num_pages) return;
    while (rid.page_no >= file_hdr_.num_pages) {
        auto handle = create_new_page_handle();
        buffer_pool_manager_->unpin_page(handle.page->get_page_id(), true);
    }
    auto handle = fetch_page_handle(rid.page_no);
    const bool existed = Bitmap::is_set(handle.bitmap, rid.slot_no);
    if (value != nullptr) {
        std::memcpy(handle.get_slot(rid.slot_no), value->data, value->size);
        if (!existed) {
            Bitmap::set(handle.bitmap, rid.slot_no);
            ++handle.page_hdr->num_records;
            if (handle.page_hdr->num_records == file_hdr_.num_records_per_page) remove_free_page(rid.page_no);
        }
    } else if (existed) {
        const bool was_full = handle.page_hdr->num_records == file_hdr_.num_records_per_page;
        Bitmap::reset(handle.bitmap, rid.slot_no);
        --handle.page_hdr->num_records;
        if (was_full) release_page_handle(handle);
    }
    buffer_pool_manager_->unpin_page(handle.page->get_page_id(), true);
    flush_file_header();
}

void RmFileHandle::prepare_recovery() {
    std::lock_guard<std::recursive_mutex> guard(latch_);
    const int bytes = disk_manager_->get_file_size(disk_manager_->get_file_name(fd_));
    if (bytes < static_cast<int>(sizeof(RmFileHdr))) throw InternalError("Truncated record file header");
    const int whole_pages = bytes / PAGE_SIZE;
    const int tail = bytes % PAGE_SIZE;
    // 新页分配中断时补齐尾页；缺少的完整页由后续行日志重新创建。
    if (whole_pages > 0 && tail > 0) {
        char page[PAGE_SIZE]{};
        disk_manager_->read_page(fd_, whole_pages, page, tail);
        disk_manager_->write_page(fd_, whole_pages, page, PAGE_SIZE);
    }
    file_hdr_.num_pages = std::max(1, whole_pages + (tail != 0 ? 1 : 0));
    disk_manager_->set_fd2pageno(fd_, file_hdr_.num_pages);
    rebuild_free_list();
}

void RmFileHandle::rebuild_free_list() {
    std::lock_guard<std::recursive_mutex> guard(latch_);
    file_hdr_.first_free_page_no = RM_NO_PAGE;
    for (int page_no = file_hdr_.num_pages - 1; page_no >= RM_FIRST_RECORD_PAGE; --page_no) {
        auto handle = fetch_page_handle(page_no);
        int count = 0;
        for (int slot = 0; slot < file_hdr_.num_records_per_page; ++slot)
            count += Bitmap::is_set(handle.bitmap, slot) ? 1 : 0;
        handle.page_hdr->num_records = count;
        handle.page_hdr->next_free_page_no = RM_NO_PAGE;
        if (count < file_hdr_.num_records_per_page) release_page_handle(handle);
        buffer_pool_manager_->unpin_page(handle.page->get_page_id(), true);
    }
    flush_file_header();
}
