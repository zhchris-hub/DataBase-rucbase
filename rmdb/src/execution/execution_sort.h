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
#include <algorithm>
#include "executor_abstract.h"

class SortExecutor : public AbstractExecutor {
    std::unique_ptr<AbstractExecutor> prev_;
    ColMeta sort_col_;
    bool is_desc_;
    std::vector<std::unique_ptr<RmRecord>> tuples_;
    size_t current_ = 0;

public:
    SortExecutor(std::unique_ptr<AbstractExecutor> prev, TabCol column, bool is_desc)
        : prev_(std::move(prev)), is_desc_(is_desc) {
        sort_col_ = *get_col(prev_->cols(), column);
    }

    void beginTuple() override {
        tuples_.clear();
        current_ = 0;
        for (prev_->beginTuple(); !prev_->is_end(); prev_->nextTuple()) {
            tuples_.push_back(prev_->Next());
        }
        std::stable_sort(tuples_.begin(), tuples_.end(), [this](const auto &a, const auto &b) {
            bool a_null = a->is_null(sort_col_.offset);
            bool b_null = b->is_null(sort_col_.offset);
            // ASC 的 NULL 放在末尾，DESC 放在开头。
            if (a_null != b_null) return is_desc_ ? a_null : !a_null;
            if (a_null) return false;
            int cmp = ix_compare(a->data + sort_col_.offset, b->data + sort_col_.offset,
                                 sort_col_.type, sort_col_.len);
            return is_desc_ ? cmp > 0 : cmp < 0;
        });
    }
    void nextTuple() override { if (!is_end()) ++current_; }
    std::unique_ptr<RmRecord> Next() override {
        return is_end() ? nullptr : std::make_unique<RmRecord>(*tuples_[current_]);
    }
    bool is_end() const override { return current_ >= tuples_.size(); }
    Rid &rid() override { return _abstract_rid; }
    size_t tupleLen() const override { return prev_->tupleLen(); }
    const std::vector<ColMeta> &cols() const override { return prev_->cols(); }
};
