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

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>
#include "executor_abstract.h"
#include "optimizer/aggregate_defs.h"

class AggregateExecutor : public AbstractExecutor {
    struct State {
        uint64_t count = 0;
        long double sum = 0;
        bool has_value = false;
        std::vector<char> extreme;
    };
    struct Group {
        std::unique_ptr<RmRecord> values;
        std::vector<State> states;
    };

    std::unique_ptr<AbstractExecutor> child_;
    std::vector<AggregateSpec> aggregates_;
    std::vector<ColMeta> group_cols_;
    std::vector<ColMeta> input_cols_;
    std::vector<ColMeta> output_cols_;
    size_t output_len_ = 0;
    std::vector<Group> groups_;
    std::unordered_map<std::string, size_t> group_index_;
    size_t current_ = 0;
    Rid rid_{-1, -1};

    std::string group_key(const RmRecord &record) const;
    size_t add_group(const RmRecord *record);
    void accumulate(Group &group, const RmRecord &record);

public:
    AggregateExecutor(std::unique_ptr<AbstractExecutor> child,
                      const std::vector<AggregateSpec> &aggregates,
                      const std::vector<TabCol> &group_by, Context *context);
    void beginTuple() override;
    void nextTuple() override;
    bool is_end() const override { return current_ >= groups_.size(); }
    std::unique_ptr<RmRecord> Next() override;
    Rid &rid() override { return rid_; }
    size_t tupleLen() const override { return output_len_; }
    const std::vector<ColMeta> &cols() const override { return output_cols_; }
    std::string getType() override { return "AggregateExecutor"; }
};
