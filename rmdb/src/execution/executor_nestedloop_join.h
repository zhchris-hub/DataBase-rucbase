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
        char *lhs_data = record.data + lhs_col->offset;
        
        char *rhs_data;
        if(cond.is_rhs_val){
            rhs_data = cond.rhs_val.raw->data;
        }else{
            auto rhs_col = get_col(cols_, cond.rhs_col);
            rhs_data = record.data + rhs_col->offset;
        }
        //直接复用这个索引层ix_compare函数
        int cmp = ix_compare(lhs_data, rhs_data, lhs_col->type, lhs_col->len);
        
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
    //找到下一条有效数据
    void find_next_valid_tuple(){
        while(!left_->is_end()){
            while(!right_->is_end()){
                //拼接左右记录
                auto left_record = left_->Next();
                auto right_record = right_->Next();
                auto join_record = std::make_unique<RmRecord>(len_);
                memcpy(join_record->data, left_record->data, left_->tupleLen());
                memcpy(join_record->data + left_->tupleLen(), right_record->data, right_->tupleLen());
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
        left_->beginTuple();
        right_->beginTuple();
        find_next_valid_tuple();
    }

    void nextTuple() override {
        right_->nextTuple();
        find_next_valid_tuple();
    }

    std::unique_ptr<RmRecord> Next() override {
        auto left_record = left_->Next();
        auto right_record = right_->Next();
        auto join_record = std::make_unique<RmRecord>(len_);
        memcpy(join_record->data, left_record->data, left_->tupleLen());
        memcpy(join_record->data + left_->tupleLen(), right_record->data, right_->tupleLen());
        return join_record;
    }

    bool is_end() const override {
        return isend;
    }

    Rid &rid() override { return _abstract_rid; }

    size_t tupleLen() const override { return len_; }
    
    const std::vector<ColMeta> &cols() const override { return cols_; }
};