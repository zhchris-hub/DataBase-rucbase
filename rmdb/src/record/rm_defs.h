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

#include "defs.h"
#include <algorithm>
#include <vector>
#include <utility>
#include "storage/buffer_pool_manager.h"

constexpr int RM_NO_PAGE = -1;
constexpr int RM_FILE_HDR_PAGE = 0;
constexpr int RM_FIRST_RECORD_PAGE = 1;
constexpr int RM_MAX_RECORD_SIZE = 512;

struct TupleMeta {
    timestamp_t ts_;
    bool is_deleted_;

    friend auto operator==(const TupleMeta &a, const TupleMeta &b) {
        return a.ts_ == b.ts_ && a.is_deleted_ == b.is_deleted_;
    }

    friend auto operator!=(const TupleMeta &a, const TupleMeta &b) { return !(a == b); }
};

/* 文件头，记录表数据文件的元信息，写入磁盘中文件的第0号页面 */
struct RmFileHdr {
    int record_size;            // 表中每条记录的大小，由于不包含变长字段，因此当前字段初始化后保持不变
    int num_pages;              // 文件中分配的页面个数（初始化为1）
    int num_records_per_page;   // 每个页面最多能存储的元组个数
    int first_free_page_no;     // 文件中当前第一个包含空闲空间的页面号（初始化为-1）
    int bitmap_size;            // 每个页面bitmap大小
};

/* 表数据文件中每个页面的页头，记录每个页面的元信息 */
struct RmPageHdr {
    int next_free_page_no;  // 当前页面满了之后，下一个包含空闲空间的页面号（初始化为-1）
    int num_records;        // 当前页面中当前已经存储的记录个数（初始化为0）
};

/* 表中的记录 */
struct RmRecord {
    char *data{nullptr};
    int size{0};
    bool allocated_{false};
    std::vector<int> null_offsets;

    RmRecord() = default;
    explicit RmRecord(int size_) : size(size_), allocated_(true) {
        if (size < 0) throw InvalidRecordSizeError(size);
        data = new char[size]{};
    }
    RmRecord(int size_, const char *data_) : RmRecord(size_) {
        if (size != 0) std::memcpy(data, data_, size);
    }
    RmRecord(const RmRecord &other) : RmRecord(other.size, other.data) {
        null_offsets = other.null_offsets;
    }
    RmRecord(RmRecord &&other) noexcept
        : data(other.data), size(other.size), allocated_(other.allocated_),
          null_offsets(std::move(other.null_offsets)) {
        other.data = nullptr;
        other.size = 0;
        other.allocated_ = false;
    }
    RmRecord &operator=(RmRecord other) {
        std::swap(data, other.data);
        std::swap(size, other.size);
        std::swap(allocated_, other.allocated_);
        null_offsets.swap(other.null_offsets);
        return *this;
    }
    void SetData(const char *value) { if (size != 0) std::memcpy(data, value, size); }
    void Deserialize(const char *value) {
        int record_size;
        std::memcpy(&record_size, value, sizeof(record_size));
        *this = RmRecord(record_size, value + sizeof(record_size));
    }
    bool is_null(int offset) const {
        return std::find(null_offsets.begin(), null_offsets.end(), offset) != null_offsets.end();
    }
    void set_null(int offset) {
        if (!is_null(offset)) null_offsets.push_back(offset);
    }
    ~RmRecord() { if (allocated_) delete[] data; }
};
