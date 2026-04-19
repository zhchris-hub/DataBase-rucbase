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
#include <cstring>
#include <limits>

AggregateExecutor::AggregateExecutor(std::unique_ptr<AbstractExecutor> child,
                                   const std::vector<AggregateFunction>& agg_functions,
                                   const std::vector<ColMeta>& group_by_cols,
                                   Context* context)
    : child_(std::move(child)), agg_functions_(agg_functions), group_by_cols_(group_by_cols),
      is_executed_(false), has_next_(false) {
    
    context_ = context;
    
    // 构建输出列信息
    output_len_ = 0;
    
    // 添加 GROUP BY 列到输出
    for (const auto& col : group_by_cols_) {
        auto output_col = col;
        output_col.offset = output_len_;
        output_cols_.push_back(output_col);
        output_len_ += output_col.len;
    }
    
    // 添加聚合函数结果列到输出
    for (const auto& agg_func : agg_functions_) {
        ColMeta result_col;
        result_col.tab_name = "";  // 聚合结果没有表名
        //注意在聚合函数（字段）时，最后会会变成 字段
        result_col.name = agg_func.alias.empty() ? 
            (agg_func.col_name.empty() ? "COUNT(*)" : agg_func.col_name) : agg_func.alias;
        result_col.type = agg_func.col_type;
        result_col.len = agg_func.col_len;
        result_col.offset = output_len_;
        
        output_cols_.push_back(result_col);
        output_len_ += result_col.len;
    } 
}

void AggregateExecutor::beginTuple() {
    if (!is_executed_) {
        executeAggregation();
        is_executed_ = true;
        current_group_ = group_states_.begin();
        has_next_ = (current_group_ != group_states_.end());
    }
}

void AggregateExecutor::nextTuple() {
    if (has_next_) {
        ++current_group_;
        has_next_ = (current_group_ != group_states_.end());
    }
}

bool AggregateExecutor::is_end() const {
    return !has_next_;
}

std::unique_ptr<RmRecord> AggregateExecutor::Next() {
    if (is_end()) {
        return nullptr;
    }
    
    return buildOutputRecord(current_group_->first, current_group_->second);
}

void AggregateExecutor::executeAggregation() {
    // 清空之前的状态
    group_states_.clear();
    
    // 初始化子执行器
    child_->beginTuple();
    
    // 处理所有输入记录
    while (!child_->is_end()) {
        auto record = child_->Next();
        if (!record) break;
        
        // 构建分组键
        GroupKey group_key = buildGroupKey(*record);
        
        // 获取或创建该分组的聚合状态
        auto& states = group_states_[group_key];
        if (states.empty()) {
            states.resize(agg_functions_.size());
        }
        
        // 更新聚合状态
        updateAggregateState(*record, states);
        child_->nextTuple();
    }
    
    // 如果没有GROUP BY且没有数据，仍需要返回聚合结果（如COUNT返回0）
    if (group_by_cols_.empty() && group_states_.empty()) {
        GroupKey empty_key;
        auto& states = group_states_[empty_key];
        states.resize(agg_functions_.size());
        // 状态已经初始化为默认值
    }
}

GroupKey AggregateExecutor::buildGroupKey(const RmRecord& record) {
    if (group_by_cols_.empty()) {
        return GroupKey();  // 空键，所有记录分为一组
    }
    
    size_t key_len = 0;
    for (const auto& col : group_by_cols_) {
        key_len += col.len;
    }
    
    std::vector<char> key_data(key_len);
    size_t offset = 0;
    
    for (const auto& col : group_by_cols_) {
        memcpy(key_data.data() + offset, record.data + col.offset, col.len);
        offset += col.len;
    }
    
    return GroupKey(key_data.data(), key_len);
}

void AggregateExecutor::updateAggregateState(const RmRecord& record, 
                                            std::vector<AggregateState>& states) {
    for (size_t i = 0; i < agg_functions_.size(); ++i) {
        const auto& agg_func = agg_functions_[i];
        auto& state = states[i];
        
        switch (agg_func.type) {
            case AggregateType::COUNT: {
                if (agg_func.col_name.empty()) {
                    // COUNT(*)
                    state.count++;
                } else {
                    // COUNT(column) - 需要检查NULL值
                    // 这里简化处理，假设没有NULL值
                    state.count++;
                }
                state.has_value = true;
                break;
            }
            
            case AggregateType::SUM:
            case AggregateType::AVG: {
                double value = getColumnValue(record, agg_func.col_name, agg_func.col_type);
                state.sum += value;
                state.count++;
                state.has_value = true;
                break;
            }
            
            case AggregateType::MAX: {
                double value = getColumnValue(record, agg_func.col_name, agg_func.col_type);
                if (!state.has_value || value > state.max_val) {
                    state.max_val = value;
                    state.has_value = true;
                }
                break;
            }
            
            case AggregateType::MIN: {
                double value = getColumnValue(record, agg_func.col_name, agg_func.col_type);
                if (!state.has_value || value < state.min_val) {
                    state.min_val = value;
                    state.has_value = true;
                }
                break;
            }
        }
    }
}

std::unique_ptr<RmRecord> AggregateExecutor::buildOutputRecord(const GroupKey& group_key,
                                                              const std::vector<AggregateState>& states) {
    auto result = std::make_unique<RmRecord>(output_len_);
    char* output_data = result->data;
    
    // 填充 GROUP BY 列的值
    if (!group_by_cols_.empty()) {
        memcpy(output_data, group_key.data(), group_key.size());
    }
    
    // 填充聚合函数结果
    for (size_t i = 0; i < agg_functions_.size(); ++i) {
        const auto& agg_func = agg_functions_[i];
        const auto& state = states[i];
        size_t col_index = group_by_cols_.size() + i;
        size_t offset = output_cols_[col_index].offset;
        
        setOutputValue(output_data, offset, state, agg_func.type, agg_func.col_type);
    }
    
    return result;
}

double AggregateExecutor::getColumnValue(const RmRecord& record, const std::string& col_name, 
                                        ColType col_type) {
    // 在子执行器的输出列中查找指定列
    const auto& child_cols = child_->cols();
    auto col_it = std::find_if(child_cols.begin(), child_cols.end(),
        [&col_name](const ColMeta& col) { return col.name == col_name; });
    
    if (col_it == child_cols.end()) {
        throw ColumnNotFoundError(col_name);
    }
    
    const char* col_data = record.data + col_it->offset;
    
    switch (col_type) {
        case TYPE_INT:
            return static_cast<double>(*reinterpret_cast<const int*>(col_data));
        case TYPE_FLOAT:
            return static_cast<double>(*reinterpret_cast<const float*>(col_data));
        default:
            throw InternalError("Unsupported column type for aggregation");
    }
}

void AggregateExecutor::setOutputValue(char* output_data, size_t offset, 
                                      const AggregateState& state, 
                                      AggregateType agg_type, ColType col_type) {
    switch (agg_type) {
        case AggregateType::COUNT: {
            int count_result = static_cast<int>(state.count);
            memcpy(output_data + offset, &count_result, sizeof(int));
            break;
        }
        
        case AggregateType::SUM: {
            if (col_type == TYPE_INT) {
                int sum_result = static_cast<int>(state.sum);
                memcpy(output_data + offset, &sum_result, sizeof(int));
            } else if (col_type == TYPE_FLOAT) {
                float sum_result = static_cast<float>(state.sum);
                memcpy(output_data + offset, &sum_result, sizeof(float));
            }
            break;
        }
        
        case AggregateType::AVG: {
            if (state.count > 0) {
                float avg_result = static_cast<float>(state.sum / state.count);
                memcpy(output_data + offset, &avg_result, sizeof(float));
            } else {
                float avg_result = 0.0f;
                memcpy(output_data + offset, &avg_result, sizeof(float));
            }
            break;
        }
        
        case AggregateType::MAX: {
            if (col_type == TYPE_INT) {
                int max_result = state.has_value ? static_cast<int>(state.max_val) : 0;
                memcpy(output_data + offset, &max_result, sizeof(int));
            } else if (col_type == TYPE_FLOAT) {
                float max_result = state.has_value ? static_cast<float>(state.max_val) : 0.0f;
                memcpy(output_data + offset, &max_result, sizeof(float));
            }
            break;
        }
        
        case AggregateType::MIN: {
            if (col_type == TYPE_INT) {
                int min_result = state.has_value ? static_cast<int>(state.min_val) : 0;
                memcpy(output_data + offset, &min_result, sizeof(int));
            } else if (col_type == TYPE_FLOAT) {
                float min_result = state.has_value ? static_cast<float>(state.min_val) : 0.0f;
                memcpy(output_data + offset, &min_result, sizeof(float));
            }
            break;
        }
    }
}