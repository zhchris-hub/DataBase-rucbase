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
#include "executor_abstract.h"
#include "transaction/transaction_helpers.h"

class InsertExecutor : public AbstractExecutor {
    SmManager *sm_;
    std::string table_;
    std::vector<Value> values_;
    Rid rid_{INVALID_PAGE_ID, -1};
public:
    InsertExecutor(SmManager *sm, const std::string &table, std::vector<Value> values, Context *ctx)
        : sm_(sm), table_(table), values_(std::move(values)) {
        context_ = ctx;
        if (values_.size() != sm_->db_.get_table(table_).cols.size()) throw InvalidValueCountError();
    }
    std::unique_ptr<RmRecord> Next() override {
        auto &tab = sm_->db_.get_table(table_);
        RmRecord record(sm_->fhs_.at(table_)->get_file_hdr().record_size);
        for (size_t i = 0; i < values_.size(); ++i) {
            auto value = values_[i];
            auto &col = tab.cols[i];
            if (value.type == TYPE_INT && col.type == TYPE_FLOAT) value.set_float(value.int_val);
            if (value.type != col.type)
                throw IncompatibleTypeError(coltype2str(col.type), coltype2str(value.type));
            value.raw.reset();
            value.init_raw(col.len);
            memcpy(record.data + col.offset, value.raw->data, col.len);
        }
        rid_ = txn_access::insert(sm_, table_, record, context_);
        return nullptr;
    }
    Rid &rid() override { return rid_; }
};
