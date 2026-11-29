/* Copyright (c) 2023 Renmin University of China
RMDB is licensed under Mulan PSL v2.
You can use this software according to the terms and conditions of the Mulan PSL v2.
You may obtain a copy of Mulan PSL v2 at:
        http://license.coscl.org.cn/MulanPSL2
THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
See the Mulan PSL v2 for more details. */

#pragma once

#include <memory>
#include <string>

#include "system/sm_meta.h"
#include "ix_defs.h"
#include "ix_index_handle.h"

class IxManager {
   private:
    DiskManager *disk_manager_;
    BufferPoolManager *buffer_pool_manager_;

   public:
    IxManager(DiskManager *disk_manager, BufferPoolManager *buffer_pool_manager)
        : disk_manager_(disk_manager), buffer_pool_manager_(buffer_pool_manager) {}

    static std::string encode_name(const std::string& value) {
        std::string result;
        for (char ch : value) {
            if (ch == '_') result += "%5F";
            else if (ch == '%') result += "%25";
            else result += ch;
        }
        return result;
    }

    std::string get_index_name(const std::string& filename, const std::vector<std::string>& columns) {
        std::string name = encode_name(filename);
        for (const auto& column : columns) name += "_" + encode_name(column);
        return name + ".idx";
    }

    std::string get_index_name(const std::string& filename, const std::vector<ColMeta>& columns) {
        std::vector<std::string> names;
        for (const auto& column : columns) names.push_back(column.name);
        return get_index_name(filename, names);
    }

    bool exists(const std::string &filename, const std::vector<ColMeta>& index_cols) {
        auto ix_name = get_index_name(filename, index_cols);
        return disk_manager_->is_file(ix_name);
    }

    bool exists(const std::string &filename, const std::vector<std::string>& index_cols) {
        auto ix_name = get_index_name(filename, index_cols);
        return disk_manager_->is_file(ix_name);
    }

    void create_index(const std::string& filename, const std::vector<ColMeta>& columns) {
        int key_size = 0;
        for (const auto& col : columns) {
            if (col.len <= 0) throw InvalidColLengthError(col.len);
            key_size += col.len;
        }
        if (columns.empty() || key_size > IX_MAX_COL_LEN) throw InvalidColLengthError(key_size);
        int order = (PAGE_SIZE - sizeof(IxPageHdr)) / (key_size + sizeof(Rid)) - 1;
        auto key_area_size = [key_size](int count) {
            return (count * key_size + alignof(Rid) - 1) / alignof(Rid) * alignof(Rid);
        };
        while (sizeof(IxPageHdr) + key_area_size(order + 1) + (order + 1) * sizeof(Rid) > PAGE_SIZE) --order;
        IxFileHdr header(IX_NO_PAGE, IX_INIT_NUM_PAGES, IX_INIT_ROOT_PAGE,
                         columns.size(), key_size, order, key_area_size(order + 1),
                         IX_INIT_ROOT_PAGE, IX_INIT_ROOT_PAGE);
        for (const auto& col : columns) {
            header.col_types_.push_back(col.type);
            header.col_lens_.push_back(col.len);
        }
        header.update_tot_len();
        if (header.tot_len_ > PAGE_SIZE) throw InvalidColLengthError(key_size);
        const auto name = get_index_name(filename, columns);
        disk_manager_->create_file(name);
        int fd = disk_manager_->open_file(name);
        try {
            char data[PAGE_SIZE]{};
            header.serialize(data);
            disk_manager_->write_page(fd, IX_FILE_HDR_PAGE, data, PAGE_SIZE);
            memset(data, 0, sizeof(data));
            auto* page_header = reinterpret_cast<IxPageHdr*>(data);
            *page_header = {IX_NO_PAGE, IX_NO_PAGE, 0, true, IX_INIT_ROOT_PAGE, IX_INIT_ROOT_PAGE};
            disk_manager_->write_page(fd, IX_LEAF_HEADER_PAGE, data, PAGE_SIZE);
            page_header->prev_leaf = page_header->next_leaf = IX_LEAF_HEADER_PAGE;
            disk_manager_->write_page(fd, IX_INIT_ROOT_PAGE, data, PAGE_SIZE);
            disk_manager_->sync_file(fd);
            disk_manager_->close_file(fd);
        } catch (...) {
            disk_manager_->close_file(fd);
            disk_manager_->destroy_file(name);
            throw;
        }
    }

    void destroy_index(const std::string &filename, const std::vector<ColMeta>& index_cols) {
        std::string ix_name = get_index_name(filename, index_cols);
        disk_manager_->destroy_file(ix_name);
    }

    void destroy_index(const std::string &filename, const std::vector<std::string>& index_cols) {
        std::string ix_name = get_index_name(filename, index_cols);
        disk_manager_->destroy_file(ix_name);
    }

    // 注意这里打开文件，创建并返回了index file handle的指针
    std::unique_ptr<IxIndexHandle> open_index(const std::string &filename, const std::vector<ColMeta>& index_cols) {
        std::string ix_name = get_index_name(filename, index_cols);
        int fd = disk_manager_->open_file(ix_name);
        try {
            return std::make_unique<IxIndexHandle>(disk_manager_, buffer_pool_manager_, fd);
        } catch (...) {
            disk_manager_->close_file(fd);
            throw;
        }
    }

    std::unique_ptr<IxIndexHandle> open_index(const std::string &filename, const std::vector<std::string>& index_cols) {
        std::string ix_name = get_index_name(filename, index_cols);
        int fd = disk_manager_->open_file(ix_name);
        try {
            return std::make_unique<IxIndexHandle>(disk_manager_, buffer_pool_manager_, fd);
        } catch (...) {
            disk_manager_->close_file(fd);
            throw;
        }
    }

    void flush_index(const IxIndexHandle* index) {
        std::lock_guard<std::recursive_mutex> guard(index->root_latch_);
        char data[PAGE_SIZE]{};
        index->file_hdr_->serialize(data);
        disk_manager_->write_page(index->fd_, IX_FILE_HDR_PAGE, data, PAGE_SIZE);
        buffer_pool_manager_->flush_all_pages(index->fd_);
        disk_manager_->sync_file(index->fd_);
    }

    void close_index(const IxIndexHandle* index) {
        flush_index(index);
        buffer_pool_manager_->discard_file_pages(index->fd_);
        disk_manager_->close_file(index->fd_);
    }
};
