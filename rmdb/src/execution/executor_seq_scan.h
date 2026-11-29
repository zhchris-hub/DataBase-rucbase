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
#include <string_view>
#include "executor_abstract.h"
#include "transaction/transaction_helpers.h"

class SeqScanExecutor : public AbstractExecutor {
    SmManager *sm_;
    std::string table_;
    std::vector<Condition> conditions_;
    std::vector<ColMeta> columns_;
    std::vector<TransactionManager::VisibleRow> rows_;
    size_t position_ = 0;
    size_t length_ = 0;
    Rid current_{INVALID_PAGE_ID, -1};
    bool matches(const RmRecord &record) {
        for (const auto &cond : conditions_) {
            auto lhs = get_col(columns_, cond.lhs_col);
            if (record.is_null(lhs->offset)) return false;
            const char *rhs;
            int rhs_length = lhs->len;
            if (cond.is_rhs_val) rhs = cond.rhs_val.raw->data;
            else {
                auto rhs_col = get_col(columns_, cond.rhs_col);
                if (record.is_null(rhs_col->offset)) return false;
                rhs = record.data + rhs_col->offset;
                rhs_length = rhs_col->len;
            }
            int cmp;
            if (lhs->type == TYPE_STRING) {
                std::string_view left(record.data + lhs->offset, lhs->len), right(rhs, rhs_length);
                while (!left.empty() && left.back() == '\0') left.remove_suffix(1);
                while (!right.empty() && right.back() == '\0') right.remove_suffix(1);
                cmp = left.compare(right);
            } else cmp = ix_compare(record.data + lhs->offset, rhs, lhs->type, lhs->len);
            bool accepted = cond.op == OP_EQ ? cmp == 0 : cond.op == OP_NE ? cmp != 0 :
                            cond.op == OP_LT ? cmp < 0 : cond.op == OP_GT ? cmp > 0 :
                            cond.op == OP_LE ? cmp <= 0 : cmp >= 0;
            if (!accepted) return false;
        }
        return true;
    }
    void advance() {
        while (position_ < rows_.size() && !matches(rows_[position_].second)) ++position_;
        if (!is_end()) current_ = rows_[position_].first;
    }
public:
    SeqScanExecutor(SmManager *sm, std::string table, std::vector<Condition> conditions, Context *ctx)
        : sm_(sm), table_(std::move(table)), conditions_(std::move(conditions)) {
        context_ = ctx;
        columns_ = sm_->db_.get_table(table_).cols;
        if (!columns_.empty()) length_ = columns_.back().offset + columns_.back().len;
    }
    void beginTuple() override {
        rows_ = txn_access::scan(sm_, table_, context_);
        position_ = 0;
        advance();
    }
    void nextTuple() override {
        if (!is_end()) ++position_;
        advance();
    }
    std::unique_ptr<RmRecord> Next() override {
        return is_end() ? nullptr : std::make_unique<RmRecord>(rows_[position_].second);
    }
    bool is_end() const override { return position_ >= rows_.size(); }
    Rid &rid() override { return current_; }
    size_t tupleLen() const override { return length_; }
    const std::vector<ColMeta> &cols() const override { return columns_; }
};
