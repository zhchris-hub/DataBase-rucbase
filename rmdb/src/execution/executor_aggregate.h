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

#include "execution_defs.h"
#include "execution_manager.h"
#include "executor_abstract.h"
#include "index/ix.h"
#include "system/sm.h"
#include <unordered_map>
#include <vector>
#include <memory>

// 聚合函数类型枚举
enum class AggregateType {
    COUNT,
    SUM,
    AVG,
    MAX,
    MIN
};

// 聚合函数描述符
struct AggregateFunction {
    AggregateType type;
    std::string col_name;       // 聚合的列名，COUNT(*)时为空
    std::string alias;          // 结果列的别名
    ColType col_type;           // 列的数据类型
    int col_len;                // 列的长度
    
    AggregateFunction(AggregateType t, const std::string& col = "", const std::string& a = "")
        : type(t), col_name(col), alias(a), col_type(TYPE_INT), col_len(4) {}
};

// 分组键类型（用于GROUP BY）
class GroupKey {
private:
    std::vector<char> key_data_;
    size_t key_len_;
    
public:
    GroupKey() : key_len_(0) {}
    
    GroupKey(const char* data, size_t len) : key_len_(len) {
        key_data_.resize(len);
        memcpy(key_data_.data(), data, len);
    }
    
    const char* data() const { return key_data_.data(); }
    size_t size() const { return key_len_; }
    
    bool operator==(const GroupKey& other) const {
        return key_len_ == other.key_len_ && 
               memcmp(key_data_.data(), other.key_data_.data(), key_len_) == 0;
    }
};

// GroupKey的哈希函数
struct GroupKeyHash {
    size_t operator()(const GroupKey& key) const {
        size_t hash = 0;
        const char* data = key.data();
        for (size_t i = 0; i < key.size(); ++i) {
            hash = hash * 31 + static_cast<unsigned char>(data[i]);
        }
        return hash;
    }
};

// 聚合状态
struct AggregateState {
    long long count = 0;
    double sum = 0.0;
    double max_val = std::numeric_limits<double>::lowest();
    double min_val = std::numeric_limits<double>::max();
    bool has_value = false; // 是否存在值
    
    void reset() {
        count = 0;
        sum = 0.0;
        max_val = std::numeric_limits<double>::lowest();
        min_val = std::numeric_limits<double>::max();
        has_value = false;
    }
};

class AggregateExecutor : public AbstractExecutor {
private:
    std::unique_ptr<AbstractExecutor> child_;           // 子执行器
    std::vector<AggregateFunction> agg_functions_;      // 聚合函数列表
    std::vector<ColMeta> group_by_cols_;                // GROUP BY 列
    std::vector<ColMeta> output_cols_;                  // 输出列信息
    size_t output_len_;                                 // 输出记录长度
    
    // 分组聚合状态
    std::unordered_map<GroupKey, std::vector<AggregateState>, GroupKeyHash> group_states_;
    
    // 迭代器状态
    decltype(group_states_)::iterator current_group_;
    bool is_executed_;  // 是否已经执行过聚合计算       
    bool has_next_;     // 是否有结果可以输出
    
    Rid rid_;

public:
    AggregateExecutor(std::unique_ptr<AbstractExecutor> child,
                     const std::vector<AggregateFunction>& agg_functions,
                     const std::vector<ColMeta>& group_by_cols,
                     Context* context);

    void beginTuple() override;
    void nextTuple() override;
    bool is_end() const override;
    std::unique_ptr<RmRecord> Next() override;
    Rid& rid() override { return rid_; }
    
    size_t tupleLen() const override { return output_len_; }
    const std::vector<ColMeta>& cols() const override { return output_cols_; }
    std::string getType() override { return "AggregateExecutor"; }

private:
    // 执行聚合计算
    void executeAggregation();
    
    // 构建分组键
    GroupKey buildGroupKey(const RmRecord& record);
    
    // 更新聚合状态
    void updateAggregateState(const RmRecord& record, std::vector<AggregateState>& states);
    
    // 从聚合状态构建输出记录
    std::unique_ptr<RmRecord> buildOutputRecord(const GroupKey& group_key, 
                                               const std::vector<AggregateState>& states);
    
    // 获取记录中指定列的数值
    double getColumnValue(const RmRecord& record, const std::string& col_name, ColType col_type);
    
    // 设置输出记录中的值
    void setOutputValue(char* output_data, size_t offset, const AggregateState& state, 
                       AggregateType agg_type, ColType col_type);
};