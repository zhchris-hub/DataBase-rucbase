/* Copyright (c) 2023 Renmin University of China
RMDB is licensed under Mulan PSL v2.
You can use this software according to the terms and conditions of the Mulan PSL v2.
You may obtain a copy of Mulan PSL v2 at:
        http://license.coscl.org.cn/MulanPSL2
THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
See the Mulan PSL v2 for more details. */

#include "executor_aggregate.h"
#include <cmath>
#include <cstring>
#include <limits>

AggregateExecutor::AggregateExecutor(std::unique_ptr<AbstractExecutor> child,
                                    const std::vector<AggregateSpec> &aggregates,
                                    const std::vector<TabCol> &group_by, Context *context)
    : child_(std::move(child)), aggregates_(aggregates) {
    context_ = context;
    for (const auto &key : group_by) {
        ColMeta source = *get_col(child_->cols(), key);
        group_cols_.push_back(source);
        source.offset = static_cast<int>(output_len_);
        output_len_ += source.len;
        output_cols_.push_back(source);
    }
    for (const auto &aggregate : aggregates_) {
        ColMeta input{};
        if (!aggregate.count_star) input = *get_col(child_->cols(), aggregate.input);
        input_cols_.push_back(input);
        ColMeta output{};
        output.tab_name = aggregate.output.tab_name;
        output.name = aggregate.output.col_name;
        output.type = aggregate.output_type;
        output.len = aggregate.output_len;
        output.offset = static_cast<int>(output_len_);
        output.index = false;
        output_len_ += output.len;
        output_cols_.push_back(output);
    }
}

std::string AggregateExecutor::group_key(const RmRecord &record) const {
    std::string key;
    for (const auto &col : group_cols_) {
        bool null = record.is_null(col.offset);
        key.push_back(null ? 1 : 0);
        if (null) {
            key.append(col.len, '\0');
        } else if (col.type == TYPE_FLOAT) {
            float value;
            memcpy(&value, record.data + col.offset, sizeof(value));
            // 正负零属于同一组，NaN 也使用统一编码。
            if (value == 0) value = 0;
            if (std::isnan(value)) value = std::numeric_limits<float>::quiet_NaN();
            key.append(reinterpret_cast<const char *>(&value), sizeof(value));
        } else {
            key.append(record.data + col.offset, col.len);
        }
    }
    return key;
}

size_t AggregateExecutor::add_group(const RmRecord *record) {
    Group group;
    group.values = std::make_unique<RmRecord>(static_cast<int>(output_len_));
    memset(group.values->data, 0, output_len_);
    group.states.resize(aggregates_.size());
    for (size_t i = 0; i < group_cols_.size(); ++i) {
        const auto &input = group_cols_[i];
        const auto &output = output_cols_[i];
        if (record->is_null(input.offset)) {
            group.values->set_null(output.offset);
        } else {
            memcpy(group.values->data + output.offset, record->data + input.offset, input.len);
        }
    }
    groups_.push_back(std::move(group));
    return groups_.size() - 1;
}

void AggregateExecutor::accumulate(Group &group, const RmRecord &record) {
    for (size_t i = 0; i < aggregates_.size(); ++i) {
        const auto &aggregate = aggregates_[i];
        const auto &col = input_cols_[i];
        auto &state = group.states[i];
        if (!aggregate.count_star && record.is_null(col.offset)) continue;
        ++state.count;
        if (aggregate.kind == ast::AggregateKind::Count) continue;
        const char *value = record.data + col.offset;
        if (aggregate.kind == ast::AggregateKind::Min || aggregate.kind == ast::AggregateKind::Max) {
            int cmp = state.has_value ? ix_compare(value, state.extreme.data(), col.type, col.len) : 0;
            if (!state.has_value || (aggregate.kind == ast::AggregateKind::Min ? cmp < 0 : cmp > 0)) {
                state.extreme.assign(value, value + col.len);
            }
        } else if (col.type == TYPE_INT) {
            int number;
            memcpy(&number, value, sizeof(number));
            state.sum += number;
        } else {
            float number;
            memcpy(&number, value, sizeof(number));
            state.sum += number;
        }
        state.has_value = true;
    }
}

void AggregateExecutor::beginTuple() {
    groups_.clear();
    group_index_.clear();
    current_ = 0;
    child_->beginTuple();
    while (!child_->is_end()) {
        auto record = child_->Next();
        if (!record) throw InternalError("Aggregate child returned no record");
        std::string key = group_key(*record);
        auto found = group_index_.find(key);
        size_t index;
        if (found == group_index_.end()) {
            index = add_group(record.get());
            group_index_.emplace(std::move(key), index);
        } else {
            index = found->second;
        }
        accumulate(groups_[index], *record);
        child_->nextTuple();
    }
    // 无分组的空输入仍产生一行：COUNT 为 0，其他聚合为 NULL。
    if (group_cols_.empty() && groups_.empty()) add_group(nullptr);
}

void AggregateExecutor::nextTuple() {
    if (!is_end()) ++current_;
}

std::unique_ptr<RmRecord> AggregateExecutor::Next() {
    if (is_end()) return nullptr;
    const auto &group = groups_[current_];
    auto result = std::make_unique<RmRecord>(*group.values);
    for (size_t i = 0; i < aggregates_.size(); ++i) {
        const auto &aggregate = aggregates_[i];
        const auto &state = group.states[i];
        const auto &col = output_cols_[group_cols_.size() + i];
        char *output = result->data + col.offset;
        if (aggregate.kind == ast::AggregateKind::Count) {
            if (state.count > static_cast<uint64_t>(std::numeric_limits<int>::max())) {
                throw RMDBError("COUNT result exceeds INT range");
            }
            int count = static_cast<int>(state.count);
            memcpy(output, &count, sizeof(count));
        } else if (!state.has_value) {
            result->set_null(col.offset);
        } else if (aggregate.kind == ast::AggregateKind::Min || aggregate.kind == ast::AggregateKind::Max) {
            memcpy(output, state.extreme.data(), col.len);
        } else {
            long double number = aggregate.kind == ast::AggregateKind::Avg ?
                                 state.sum / state.count : state.sum;
            if (col.type == TYPE_INT) {
                if (number < std::numeric_limits<int>::min() || number > std::numeric_limits<int>::max()) {
                    throw RMDBError("SUM result exceeds INT range");
                }
                int value = static_cast<int>(number);
                memcpy(output, &value, sizeof(value));
            } else {
                if (std::isfinite(number) && std::fabs(number) > std::numeric_limits<float>::max()) {
                    throw RMDBError("Aggregate result exceeds FLOAT range");
                }
                float value = static_cast<float>(number);
                memcpy(output, &value, sizeof(value));
            }
        }
    }
    return result;
}
