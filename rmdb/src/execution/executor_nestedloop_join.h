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
#include <string_view>
#include "index/ix.h"
#include "system/sm.h"

class NestedLoopJoinExecutor : public AbstractExecutor {
   private:
    std::unique_ptr<AbstractExecutor> left_;    // 左儿子节点（需要join的表）
    std::unique_ptr<AbstractExecutor> right_;   // 右儿子节点（需要join的表）
    size_t len_;                                // join后获得的每条记录的长度
    std::vector<ColMeta> cols_;                 // join后获得的记录的字段

    std::vector<Condition> fed_conds_;          // join条件
    bool isend;

    //条件判断函数
    bool eval_cond(const Condition &cond, const RmRecord &record)
    {
        auto lhs_col = get_col(cols_, cond.lhs_col);
        if (record.is_null(lhs_col->offset)) return false;
        char *lhs_data = record.data + lhs_col->offset;
        
        const char *rhs_data;
        int rhs_len = lhs_col->len;
        if(cond.is_rhs_val){
            rhs_data = cond.rhs_val.raw->data;
        }else{
            auto rhs_col = get_col(cols_, cond.rhs_col);
            if (record.is_null(rhs_col->offset)) return false;
            rhs_data = record.data + rhs_col->offset;
            rhs_len = rhs_col->len;
        }
        int cmp;
        if (lhs_col->type == TYPE_STRING) {
            auto text = [](const char *data, int len) {
                std::string_view value(data, len);
                while (!value.empty() && value.back() == '\0') value.remove_suffix(1);
                return value;
            };
            cmp = text(lhs_data, lhs_col->len).compare(text(rhs_data, rhs_len));
        } else {
            cmp = ix_compare(lhs_data, rhs_data, lhs_col->type, lhs_col->len);
        }
        
        switch(cond.op)
        {
            case OP_EQ: return cmp == 0;
            case OP_NE: return cmp != 0;
            case OP_LT: return cmp < 0;
            case OP_GT: return cmp > 0;
            case OP_LE: return cmp <= 0;
            case OP_GE: return cmp >= 0;
            default: return false;
        }
    }


    bool eval_conds(const RmRecord &record)
    {
        for(auto &cond : fed_conds_)
        {
            if(!eval_cond(cond, record))
            {
                return false;
            }
        }
        return true;
    }
    std::unique_ptr<RmRecord> combine_current() {
        auto left_record = left_->Next();
        auto right_record = right_->Next();
        auto joined = std::make_unique<RmRecord>(len_);
        memcpy(joined->data, left_record->data, left_->tupleLen());
        memcpy(joined->data + left_->tupleLen(), right_record->data, right_->tupleLen());
        for (const auto &col : left_->cols()) {
            if (left_record->is_null(col.offset)) joined->set_null(col.offset);
        }
        for (const auto &col : right_->cols()) {
            if (right_record->is_null(col.offset)) joined->set_null(left_->tupleLen() + col.offset);
        }
        return joined;
    }

    //找到下一条有效数据
    void find_next_valid_tuple(){
        while(!left_->is_end()){
            while(!right_->is_end()){
                auto join_record = combine_current();
                if(eval_conds(*join_record)){
                    return;
                }
                right_->nextTuple();
            }
            right_->beginTuple();
            left_->nextTuple();
        }
        isend = true;
    }

   public:
    NestedLoopJoinExecutor(std::unique_ptr<AbstractExecutor> left, std::unique_ptr<AbstractExecutor> right, 
                            std::vector<Condition> conds) {
        left_ = std::move(left);
        right_ = std::move(right);
        len_ = left_->tupleLen() + right_->tupleLen();
        cols_ = left_->cols();
        auto right_cols = right_->cols();
        for (auto &col : right_cols) {
            col.offset += left_->tupleLen();
        }

        cols_.insert(cols_.end(), right_cols.begin(), right_cols.end());
        isend = false;
        fed_conds_ = std::move(conds);

    }

    void beginTuple() override {
        isend = false;
        left_->beginTuple();
        right_->beginTuple();
        find_next_valid_tuple();
    }

    void nextTuple() override {
        if (isend) return;
        right_->nextTuple();
        find_next_valid_tuple();
    }

    std::unique_ptr<RmRecord> Next() override {
        return is_end() ? nullptr : combine_current();
    }

    bool is_end() const override {
        return isend;
    }

    Rid &rid() override { return _abstract_rid; }

    size_t tupleLen() const override { return len_; }
    
    const std::vector<ColMeta> &cols() const override { return cols_; }
};