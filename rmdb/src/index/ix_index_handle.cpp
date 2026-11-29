/* Copyright (c) 2023 Renmin University of China
RMDB is licensed under Mulan PSL v2.
You can use this software according to the terms and conditions of the Mulan PSL v2.
You may obtain a copy of Mulan PSL v2 at:
        http://license.coscl.org.cn/MulanPSL2
THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
See the Mulan PSL v2 for more details. */

#include "ix_index_handle.h"

#include <memory>

#include "ix_scan.h"

namespace {
class NodePin {
    std::unique_ptr<IxNodeHandle> node_;
    BufferPoolManager* pool_;
    bool dirty_;
public:
    NodePin(IxNodeHandle* node, BufferPoolManager* pool, bool dirty = false)
        : node_(node), pool_(pool), dirty_(dirty) {}
    ~NodePin() {
        if (node_) pool_->unpin_page(node_->get_page_id(), dirty_);
    }
    IxNodeHandle* get() const { return node_.get(); }
    IxNodeHandle* operator->() const { return node_.get(); }
    void mark_dirty() { dirty_ = true; }
};
}

int IxNodeHandle::lower_bound(const char *target) const {
    int left = 0;
    int right = get_size(); // 注意：上限是 get_size()，这样才能处理 target 大于所有 key 的情况
 
    while (left < right) {
        int mid = left + (right - left) / 2; // 防溢出的写法，等价于 (left + right) / 2
        
        int cmp = ix_compare(get_key(mid), target, file_hdr->col_types_, file_hdr->col_lens_);
        
        if (cmp < 0) {
            left = mid + 1;
        } else {
            right = mid;
        }   
    }
    
    return left; 
}

int IxNodeHandle::upper_bound(const char *target) const {
    int left = 1;
    int right = get_size(); // 注意：上限是 get_size()，这样才能处理 target 大于所有 key 的情况
    
    while (left < right){
        int mid = left + (right - left) / 2;

        int cmp = ix_compare(get_key(mid), target , file_hdr->col_types_, file_hdr->col_lens_);
        if(cmp <= 0){
            left = mid + 1;
        }else{
            right = mid;
        }
    }
    return left;
}

bool IxNodeHandle::leaf_lookup(const char *key, Rid **value) {
    int pos = lower_bound(key);
    if(pos < get_size() && ix_compare(get_key(pos), key, file_hdr->col_types_, file_hdr->col_lens_) == 0){
        *value = get_rid(pos);
        return true;
    }
    return false;
}

page_id_t IxNodeHandle::internal_lookup(const char *key) {
    return value_at(upper_bound(key) - 1);
}

void IxNodeHandle::insert_pairs(int pos, const char *key, const Rid *rid, int n) {
    assert(pos >= 0 && pos <= get_size());
    assert(n > 0);
    assert(page_hdr->num_key + n <= get_max_size());
    
    int num_to_move = get_size() - pos;
    if(num_to_move > 0)
    {
        memmove(get_key(pos + n), get_key(pos), num_to_move * file_hdr->col_tot_len_);
        memmove(get_rid(pos + n), get_rid(pos), num_to_move * sizeof(Rid));
    }

    memcpy(get_key(pos), key, n * file_hdr->col_tot_len_);
    memcpy(get_rid(pos), rid, n * sizeof(Rid));
    page_hdr->num_key += n;
}

int IxNodeHandle::insert(const char *key, const Rid &value) {
    int pos = lower_bound(key);
    if(pos < get_size() && ix_compare(get_key(pos), key, file_hdr->col_types_, file_hdr->col_lens_) == 0){
       return 0; 
    }
    insert_pairs(pos, key, &value, 1);
    return 1;
}

void IxNodeHandle::erase_pair(int pos) {
    assert(pos >= 0 && pos < get_size());
    memmove(get_key(pos), get_key(pos + 1), (get_size() - pos - 1) * file_hdr->col_tot_len_);
    memmove(get_rid(pos), get_rid(pos + 1), (get_size() - pos - 1) * sizeof(Rid));
    page_hdr->num_key--;
}

int IxNodeHandle::remove(const char *key) {
    int pos = lower_bound(key);
    if(pos < get_size() && ix_compare(get_key(pos), key, file_hdr->col_types_, file_hdr->col_lens_) == 0){
        erase_pair(pos);
        return 1;
    }
    return 0;
}


IxIndexHandle::IxIndexHandle(DiskManager* disk_manager, BufferPoolManager* buffer_pool_manager, int fd)
    : disk_manager_(disk_manager), buffer_pool_manager_(buffer_pool_manager), fd_(fd) {
    char data[PAGE_SIZE]{};
    disk_manager_->read_page(fd_, IX_FILE_HDR_PAGE, data, PAGE_SIZE);
    auto header = std::make_unique<IxFileHdr>();
    header->deserialize(data);
    file_hdr_ = header.release();
    disk_manager_->set_fd2pageno(fd_, std::max(file_hdr_->num_pages_, disk_manager_->get_fd2pageno(fd_)));
}

std::pair<IxNodeHandle*, bool> IxIndexHandle::find_leaf_page(const char* key, Operation operation,
                                                          Transaction* transaction, bool find_first) {
    std::lock_guard<std::recursive_mutex> guard(root_latch_);
    if (is_empty()) return {nullptr, false};
    auto* node = fetch_node(file_hdr_->root_page_);
    while (!node->is_leaf_page()) {
        auto child = find_first ? node->value_at(0) : node->internal_lookup(key);
        buffer_pool_manager_->unpin_page(node->get_page_id(), false);
        delete node;
        node = fetch_node(child);
    }
    return {node, false};
}

bool IxIndexHandle::get_value(const char* key, std::vector<Rid>* result, Transaction* transaction) {
    std::lock_guard<std::recursive_mutex> guard(root_latch_);
    NodePin leaf(find_leaf_page(key, Operation::FIND, transaction).first, buffer_pool_manager_);
    if (!leaf.get()) return false;
    Rid* rid = nullptr;
    if (!leaf->leaf_lookup(key, &rid)) return false;
    result->push_back(*rid);
    return true;
}

IxNodeHandle* IxIndexHandle::split(IxNodeHandle* node) {
    auto* right = create_node();
    right->set_parent_page_no(node->get_parent_page_no());
    right->page_hdr->is_leaf = node->is_leaf_page();
    int middle = node->get_size() / 2;
    right->insert_pairs(0, node->get_key(middle), node->get_rid(middle), node->get_size() - middle);
    node->set_size(middle);
    if (node->is_leaf_page()) {
        right->set_prev_leaf(node->get_page_no());
        right->set_next_leaf(node->get_next_leaf());
        NodePin next(fetch_node(node->get_next_leaf()), buffer_pool_manager_, true);
        next->set_prev_leaf(right->get_page_no());
        node->set_next_leaf(right->get_page_no());
        if (file_hdr_->last_leaf_ == node->get_page_no()) file_hdr_->last_leaf_ = right->get_page_no();
    } else {
        for (int i = 0; i < right->get_size(); ++i) maintain_child(right, i);
    }
    return right;
}

void IxIndexHandle::insert_into_parent(IxNodeHandle* left, const char* key, IxNodeHandle* right,
                                      Transaction* transaction) {
    if (left->is_root_page()) {
        NodePin root(create_node(), buffer_pool_manager_, true);
        root->page_hdr->is_leaf = false;
        root->insert_pair(0, left->get_key(0), {left->get_page_no(), -1});
        root->insert_pair(1, key, {right->get_page_no(), -1});
        left->set_parent_page_no(root->get_page_no());
        right->set_parent_page_no(root->get_page_no());
        file_hdr_->root_page_ = root->get_page_no();
        return;
    }
    NodePin parent(fetch_node(left->get_parent_page_no()), buffer_pool_manager_, true);
    int pos = parent->find_child(left);
    parent->set_key(pos, left->get_key(0));
    parent->insert_pair(pos + 1, key, {right->get_page_no(), -1});
    right->set_parent_page_no(parent->get_page_no());
    if (parent->get_size() == parent->get_max_size()) {
        NodePin sibling(split(parent.get()), buffer_pool_manager_, true);
        insert_into_parent(parent.get(), sibling->get_key(0), sibling.get(), transaction);
    }
    maintain_parent(parent.get());
}

page_id_t IxIndexHandle::insert_entry(const char* key, const Rid& value, Transaction* transaction) {
    std::lock_guard<std::recursive_mutex> guard(root_latch_);
    if (is_empty()) {
        NodePin root(create_node(), buffer_pool_manager_, true);
        root->page_hdr->is_leaf = true;
        root->set_prev_leaf(IX_LEAF_HEADER_PAGE);
        root->set_next_leaf(IX_LEAF_HEADER_PAGE);
        root->insert_pair(0, key, value);
        file_hdr_->root_page_ = file_hdr_->first_leaf_ = file_hdr_->last_leaf_ = root->get_page_no();
        NodePin sentinel(fetch_node(IX_LEAF_HEADER_PAGE), buffer_pool_manager_, true);
        sentinel->set_next_leaf(root->get_page_no());
        sentinel->set_prev_leaf(root->get_page_no());
        return root->get_page_no();
    }
    NodePin leaf(find_leaf_page(key, Operation::INSERT, transaction).first, buffer_pool_manager_);
    if (!leaf->insert(key, value)) return IX_NO_PAGE;
    leaf.mark_dirty();
    page_id_t page = leaf->get_page_no();
    if (leaf->get_size() == leaf->get_max_size()) {
        NodePin right(split(leaf.get()), buffer_pool_manager_, true);
        if (ix_compare(key, right->get_key(0), file_hdr_->col_types_, file_hdr_->col_lens_) >= 0) {
            page = right->get_page_no();
        }
        insert_into_parent(leaf.get(), right->get_key(0), right.get(), transaction);
    }
    maintain_parent(leaf.get());
    return page;
}

bool IxIndexHandle::delete_entry(const char* key, Transaction* transaction) {
    std::lock_guard<std::recursive_mutex> guard(root_latch_);
    NodePin leaf(find_leaf_page(key, Operation::DELETE, transaction).first, buffer_pool_manager_);
    if (!leaf.get() || !leaf->remove(key)) return false;
    leaf.mark_dirty();
    if (!coalesce_or_redistribute(leaf.get(), transaction)) maintain_parent(leaf.get());
    return true;
}

bool IxIndexHandle::coalesce_or_redistribute(IxNodeHandle* node, Transaction* transaction, bool* root_is_latched) {
    if (node->is_root_page()) return adjust_root(node);
    if (node->get_size() >= node->get_min_size()) return false;
    NodePin parent(fetch_node(node->get_parent_page_no()), buffer_pool_manager_, true);
    int index = parent->find_child(node);
    NodePin neighbor(fetch_node(parent->value_at(index == 0 ? 1 : index - 1)), buffer_pool_manager_, true);
    if (node->get_size() + neighbor->get_size() >= node->get_min_size() * 2) {
        redistribute(neighbor.get(), node, parent.get(), index);
        return false;
    }
    auto* sibling = neighbor.get();
    auto* parent_node = parent.get();
    coalesce(&sibling, &node, &parent_node, index, transaction, root_is_latched);
    return index != 0;
}

bool IxIndexHandle::adjust_root(IxNodeHandle* root) {
    if (!root->is_leaf_page() && root->get_size() == 1) {
        NodePin child(fetch_node(root->value_at(0)), buffer_pool_manager_, true);
        child->set_parent_page_no(IX_NO_PAGE);
        file_hdr_->root_page_ = child->get_page_no();
        release_node_handle(*root);
        return true;
    }
    // 保留空根页，下一次插入继续使用这条叶链。
    return false;
}

void IxIndexHandle::redistribute(IxNodeHandle* neighbor, IxNodeHandle* node, IxNodeHandle* parent, int index) {
    if (index == 0) {
        node->insert_pair(node->get_size(), neighbor->get_key(0), *neighbor->get_rid(0));
        neighbor->erase_pair(0);
        maintain_child(node, node->get_size() - 1);
    } else {
        int last = neighbor->get_size() - 1;
        node->insert_pair(0, neighbor->get_key(last), *neighbor->get_rid(last));
        neighbor->erase_pair(last);
        maintain_child(node, 0);
    }
    parent->set_key(parent->find_child(node), node->get_key(0));
    parent->set_key(parent->find_child(neighbor), neighbor->get_key(0));
    maintain_parent(parent);
}

bool IxIndexHandle::coalesce(IxNodeHandle** neighbor, IxNodeHandle** node, IxNodeHandle** parent, int index,
                             Transaction* transaction, bool* root_is_latched) {
    auto* left = index == 0 ? *node : *neighbor;
    auto* right = index == 0 ? *neighbor : *node;
    int old_size = left->get_size();
    if (right->get_size() > 0) {
        left->insert_pairs(old_size, right->get_key(0), right->get_rid(0), right->get_size());
    }
    if (right->is_leaf_page()) {
        erase_leaf(right);
        if (file_hdr_->last_leaf_ == right->get_page_no()) file_hdr_->last_leaf_ = left->get_page_no();
    } else {
        for (int i = old_size; i < left->get_size(); ++i) maintain_child(left, i);
    }
    (*parent)->erase_pair((*parent)->find_child(right));
    (*parent)->set_key((*parent)->find_child(left), left->get_key(0));
    release_node_handle(*right);
    bool removed = coalesce_or_redistribute(*parent, transaction, root_is_latched);
    if (!removed) maintain_parent(*parent);
    return removed;
}

Rid IxIndexHandle::get_rid(const Iid& iid) const {
    std::lock_guard<std::recursive_mutex> guard(root_latch_);
    if (iid.page_no == IX_NO_PAGE) throw IndexEntryNotFoundError();
    NodePin node(fetch_node(iid.page_no), buffer_pool_manager_);
    if (iid.slot_no < 0 || iid.slot_no >= node->get_size()) throw IndexEntryNotFoundError();
    return *node->get_rid(iid.slot_no);
}

Iid IxIndexHandle::lower_bound(const char* key) {
    std::lock_guard<std::recursive_mutex> guard(root_latch_);
    NodePin leaf(find_leaf_page(key, Operation::FIND, nullptr).first, buffer_pool_manager_);
    if (!leaf.get()) return {IX_NO_PAGE, 0};
    int pos = leaf->lower_bound(key);
    if (pos == leaf->get_size() && leaf->get_page_no() != file_hdr_->last_leaf_) {
        return {leaf->get_next_leaf(), 0};
    }
    return {leaf->get_page_no(), pos};
}

Iid IxIndexHandle::upper_bound(const char* key) {
    std::lock_guard<std::recursive_mutex> guard(root_latch_);
    NodePin leaf(find_leaf_page(key, Operation::FIND, nullptr).first, buffer_pool_manager_);
    if (!leaf.get()) return {IX_NO_PAGE, 0};
    int pos = leaf->lower_bound(key);
    if (pos < leaf->get_size() && ix_compare(leaf->get_key(pos), key, file_hdr_->col_types_, file_hdr_->col_lens_) == 0) ++pos;
    if (pos == leaf->get_size() && leaf->get_page_no() != file_hdr_->last_leaf_) {
        return {leaf->get_next_leaf(), 0};
    }
    return {leaf->get_page_no(), pos};
}

Iid IxIndexHandle::leaf_begin() const {
    std::lock_guard<std::recursive_mutex> guard(root_latch_);
    return {file_hdr_->first_leaf_, 0};
}

Iid IxIndexHandle::leaf_end() const {
    std::lock_guard<std::recursive_mutex> guard(root_latch_);
    if (is_empty()) return {IX_NO_PAGE, 0};
    NodePin leaf(fetch_node(file_hdr_->last_leaf_), buffer_pool_manager_);
    return {leaf->get_page_no(), leaf->get_size()};
}

IxNodeHandle* IxIndexHandle::fetch_node(int page_no) const {
    if (page_no < 0) throw IndexEntryNotFoundError();
    auto* page = buffer_pool_manager_->fetch_page({fd_, page_no});
    if (!page) throw InternalError("Buffer pool is full while reading index");
    return new IxNodeHandle(file_hdr_, page);
}

IxNodeHandle* IxIndexHandle::create_node() {
    IxNodeHandle* node;
    if (file_hdr_->first_free_page_no_ != IX_NO_PAGE) {
        node = fetch_node(file_hdr_->first_free_page_no_);
        file_hdr_->first_free_page_no_ = node->page_hdr->next_free_page_no;
        memset(node->page->get_data(), 0, PAGE_SIZE);
    } else {
        PageId id{fd_, INVALID_PAGE_ID};
        auto* page = buffer_pool_manager_->new_page(&id);
        if (!page) throw InternalError("Buffer pool is full while growing index");
        file_hdr_->num_pages_ = std::max(file_hdr_->num_pages_, id.page_no + 1);
        node = new IxNodeHandle(file_hdr_, page);
    }
    node->page_hdr->next_free_page_no = IX_NO_PAGE;
    node->set_parent_page_no(IX_NO_PAGE);
    node->set_next_leaf(IX_NO_PAGE);
    node->set_prev_leaf(IX_NO_PAGE);
    node->set_size(0);
    return node;
}

void IxIndexHandle::maintain_parent(IxNodeHandle* node) {
    if (node->get_size() == 0) return;
    std::vector<char> key(node->get_key(0), node->get_key(0) + file_hdr_->col_tot_len_);
    auto child_page = node->get_page_no();
    auto parent_page = node->get_parent_page_no();
    while (parent_page != IX_NO_PAGE) {
        NodePin parent(fetch_node(parent_page), buffer_pool_manager_);
        int pos = 0;
        while (pos < parent->get_size() && parent->value_at(pos) != child_page) ++pos;
        if (pos == parent->get_size()) throw InternalError("Index parent does not contain child");
        if (memcmp(parent->get_key(pos), key.data(), key.size()) == 0) break;
        parent->set_key(pos, key.data());
        parent.mark_dirty();
        if (pos != 0) break;
        child_page = parent->get_page_no();
        parent_page = parent->get_parent_page_no();
    }
}

void IxIndexHandle::erase_leaf(IxNodeHandle* leaf) {
    NodePin prev(fetch_node(leaf->get_prev_leaf()), buffer_pool_manager_, true);
    NodePin next(fetch_node(leaf->get_next_leaf()), buffer_pool_manager_, true);
    prev->set_next_leaf(leaf->get_next_leaf());
    next->set_prev_leaf(leaf->get_prev_leaf());
}

void IxIndexHandle::release_node_handle(IxNodeHandle& node) {
    node.page_hdr->next_free_page_no = file_hdr_->first_free_page_no_;
    node.set_size(0);
    file_hdr_->first_free_page_no_ = node.get_page_no();
}

void IxIndexHandle::maintain_child(IxNodeHandle* node, int child_idx) {
    if (node->is_leaf_page()) return;
    NodePin child(fetch_node(node->value_at(child_idx)), buffer_pool_manager_, true);
    child->set_parent_page_no(node->get_page_no());
}
