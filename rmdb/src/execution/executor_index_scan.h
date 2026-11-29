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
#include <optional>
#include "executor_seq_scan.h"

class IndexScanExecutor : public AbstractExecutor {
    SmManager *sm_;
    std::string table_;
    std::vector<Condition> conditions_;
    std::vector<std::string> index_columns_;
    IndexMeta index_;
    std::vector<ColMeta> columns_;
    size_t length_ = 0;
    Rid current_{INVALID_PAGE_ID, -1};
    std::unique_ptr<IxScan> scan_;
    std::unique_ptr<SeqScanExecutor> snapshot_scan_;
    bool empty_ = false;

    bool matches(const RmRecord &record) {
        for (auto &cond : conditions_) {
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
        while (!empty_ && scan_ && !scan_->is_end()) {
            current_ = scan_->rid();
            auto record = sm_->fhs_.at(table_)->get_record(current_, context_);
            if (matches(*record)) return;
            scan_->next();
        }
    }
public:
    IndexScanExecutor(SmManager *sm, std::string table, std::vector<Condition> conditions,
                      std::vector<std::string> index_columns, Context *ctx)
        : sm_(sm), table_(std::move(table)), conditions_(std::move(conditions)),
          index_columns_(std::move(index_columns)) {
        context_ = ctx;
        auto &tab = sm_->db_.get_table(table_);
        columns_ = tab.cols;
        index_ = *tab.get_index_meta(index_columns_);
        if (!columns_.empty()) length_ = columns_.back().offset + columns_.back().len;
        for (auto &cond : conditions_) {
            if (cond.lhs_col.tab_name != table_ && !cond.is_rhs_val) {
                std::swap(cond.lhs_col, cond.rhs_col);
                if (cond.op == OP_LT) cond.op = OP_GT;
                else if (cond.op == OP_GT) cond.op = OP_LT;
                else if (cond.op == OP_LE) cond.op = OP_GE;
                else if (cond.op == OP_GE) cond.op = OP_LE;
            }
        }
    }
    void beginTuple() override {
        empty_ = false;
        snapshot_scan_.reset();
        scan_.reset();
        if (context_ && context_->txn_mgr_ && context_->txn_mgr_->is_mvcc()) {
            // 当前索引不包含旧键，快照模式从版本化记录集选择，避免漏读历史版本。
            snapshot_scan_ = std::make_unique<SeqScanExecutor>(sm_, table_, conditions_, context_);
            snapshot_scan_->beginTuple();
            return;
        }
        txn_access::lock_read(sm_, table_, context_);
        auto guarded = txn_access::guard(context_);
        auto name = sm_->get_ix_manager()->get_index_name(table_, index_columns_);
        auto *ih = sm_->ihs_.at(name).get();
        auto lower = ih->leaf_begin(), upper = ih->leaf_end();
        std::vector<char> exact(index_.col_tot_len);
        bool has_exact = true;
        size_t offset = 0;
        for (auto &col : index_.cols) {
            const Condition *found = nullptr;
            for (auto &cond : conditions_)
                if (cond.is_rhs_val && cond.op == OP_EQ && cond.lhs_col.tab_name == table_ &&
                    cond.lhs_col.col_name == col.name) { found = &cond; break; }
            if (!found) { has_exact = false; break; }
            memcpy(exact.data() + offset, found->rhs_val.raw->data, col.len);
            offset += col.len;
        }
        if (has_exact) {
            lower = ih->lower_bound(exact.data());
            upper = ih->upper_bound(exact.data());
        } else if (index_.cols.size() == 1) {
            auto &col = index_.cols.front();
            std::optional<std::vector<char>> low, high;
            bool low_inclusive = true, high_inclusive = true;
            for (auto &cond : conditions_) {
                if (!cond.is_rhs_val || cond.lhs_col.tab_name != table_ || cond.lhs_col.col_name != col.name)
                    continue;
                std::vector<char> key(cond.rhs_val.raw->data, cond.rhs_val.raw->data + col.len);
                if (cond.op == OP_GT || cond.op == OP_GE) {
                    int cmp = low ? ix_compare(key.data(), low->data(), col.type, col.len) : 1;
                    if (cmp > 0 || (cmp == 0 && cond.op == OP_GT)) {
                        low = key;
                        low_inclusive = cond.op == OP_GE;
                    }
                }
                if (cond.op == OP_LT || cond.op == OP_LE) {
                    int cmp = high ? ix_compare(key.data(), high->data(), col.type, col.len) : -1;
                    if (cmp < 0 || (cmp == 0 && cond.op == OP_LT)) {
                        high = key;
                        high_inclusive = cond.op == OP_LE;
                    }
                }
            }
            if (low && high) {
                int cmp = ix_compare(low->data(), high->data(), col.type, col.len);
                empty_ = cmp > 0 || (cmp == 0 && (!low_inclusive || !high_inclusive));
            }
            if (low) lower = low_inclusive ? ih->lower_bound(low->data()) : ih->upper_bound(low->data());
            if (high) upper = high_inclusive ? ih->upper_bound(high->data()) : ih->lower_bound(high->data());
        }
        scan_ = std::make_unique<IxScan>(ih, lower, upper, sm_->get_bpm());
        advance();
    }
    void nextTuple() override {
        if (snapshot_scan_) { snapshot_scan_->nextTuple(); return; }
        if (!is_end()) scan_->next();
        advance();
    }
    std::unique_ptr<RmRecord> Next() override {
        if (snapshot_scan_) return snapshot_scan_->Next();
        return is_end() ? nullptr : sm_->fhs_.at(table_)->get_record(current_, context_);
    }
    bool is_end() const override {
        return snapshot_scan_ ? snapshot_scan_->is_end() : empty_ || !scan_ || scan_->is_end();
    }
    Rid &rid() override { return snapshot_scan_ ? snapshot_scan_->rid() : current_; }
    size_t tupleLen() const override { return length_; }
    const std::vector<ColMeta> &cols() const override { return columns_; }
};
