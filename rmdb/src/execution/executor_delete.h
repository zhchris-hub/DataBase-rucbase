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

class DeleteExecutor : public AbstractExecutor {
    SmManager *sm_;
    std::string table_;
    std::vector<Rid> rids_;
public:
    DeleteExecutor(SmManager *sm, const std::string &table, std::vector<Condition>,
                   std::vector<Rid> rids, Context *ctx)
        : sm_(sm), table_(table), rids_(std::move(rids)) { context_ = ctx; }
    std::unique_ptr<RmRecord> Next() override {
        for (auto rid : rids_) txn_access::erase(sm_, table_, rid, context_);
        return nullptr;
    }
    Rid &rid() override { return _abstract_rid; }
};
