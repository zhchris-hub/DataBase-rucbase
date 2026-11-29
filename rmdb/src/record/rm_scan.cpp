#include "rm_scan.h"
#include "rm_file_handle.h"

RmScan::RmScan(const RmFileHandle *file_handle) : file_handle_(file_handle), rid_{RM_FIRST_RECORD_PAGE, -1} {
    next();
}

void RmScan::next() {
    std::lock_guard<std::recursive_mutex> guard(file_handle_->latch_);
    for (int page_no = rid_.page_no; page_no < file_handle_->file_hdr_.num_pages; ++page_no) {
        auto handle = file_handle_->fetch_page_handle(page_no);
        const int previous = page_no == rid_.page_no ? rid_.slot_no : -1;
        const int slot = Bitmap::next_bit(true, handle.bitmap,
                                         file_handle_->file_hdr_.num_records_per_page, previous);
        file_handle_->buffer_pool_manager_->unpin_page(handle.page->get_page_id(), false);
        if (slot < file_handle_->file_hdr_.num_records_per_page) {
            rid_ = {page_no, slot};
            return;
        }
    }
    rid_ = {file_handle_->file_hdr_.num_pages, -1};
}

bool RmScan::is_end() const {
    return rid_.page_no >= file_handle_->file_hdr_.num_pages;
}

Rid RmScan::rid() const { return rid_; }
