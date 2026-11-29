/* Copyright (c) 2023 Renmin University of China
RMDB is licensed under Mulan PSL v2.
You can use this software according to the terms and conditions of the Mulan PSL v2.
You may obtain a copy of Mulan PSL v2 at:
        http://license.coscl.org.cn/MulanPSL2
THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
See the Mulan PSL v2 for more details. */

#include "ix_scan.h"

void IxScan::next() {
    if (is_end()) return;
    std::lock_guard<std::recursive_mutex> guard(ih_->root_latch_);
    std::unique_ptr<IxNodeHandle> node(ih_->fetch_node(iid_.page_no));
    ++iid_.slot_no;
    if (iid_.page_no != ih_->file_hdr_->last_leaf_ && iid_.slot_no == node->get_size()) {
        iid_ = {node->get_next_leaf(), 0};
    }
    bpm_->unpin_page(node->get_page_id(), false);
}

Rid IxScan::rid() const {
    if (is_end()) throw IndexEntryNotFoundError();
    return ih_->get_rid(iid_);
}
