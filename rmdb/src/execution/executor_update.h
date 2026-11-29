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

class UpdateExecutor : public AbstractExecutor {
    SmManager *sm_;
    std::string table_;
    std::vector<SetClause> clauses_;
    std::vector<Rid> rids_;
public:
    UpdateExecutor(SmManager *sm, const std::string &table, std::vector<SetClause> clauses,
                   std::vector<Condition>, std::vector<Rid> rids, Context *ctx)
        : sm_(sm), table_(table), clauses_(std::move(clauses)), rids_(std::move(rids)) { context_ = ctx; }
    std::unique_ptr<RmRecord> Next() override {
        txn_access::lock_write(sm_, table_, context_);
        for (auto rid : rids_) {
            auto record = txn_access::read(sm_, table_, rid, context_);
            if (!record) throw RMDBError("Record no longer visible");
            for (auto &clause : clauses_) {
                auto col = get_col(sm_->db_.get_table(table_).cols, clause.lhs);
                auto value = clause.rhs;
                if (value.type == TYPE_INT && col->type == TYPE_FLOAT) value.set_float(value.int_val);
                if (value.type != col->type)
                    throw IncompatibleTypeError(coltype2str(col->type), coltype2str(value.type));
                value.raw.reset();
                value.init_raw(col->len);
                memcpy(record->data + col->offset, value.raw->data, col->len);
            }
            txn_access::update(sm_, table_, rid, *record, context_);
        }
        return nullptr;
    }
    Rid &rid() override { return _abstract_rid; }
};
