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

class SortExecutor : public AbstractExecutor {
   private:
    std::unique_ptr<AbstractExecutor> prev_;
    ColMeta cols_;                              // 框架中只支持一个键排序，需要自行修改数据结构支持多个键排序
    size_t tuple_num;
    bool is_desc_;
    std::vector<size_t> used_tuple;
    std::unique_ptr<RmRecord> current_tuple;
    std::vector<std::unique_ptr<RmRecord>> tuples_;  // 存所有记录
    size_t current_index_;                            // 当前指向第几条

   public:
    SortExecutor(std::unique_ptr<AbstractExecutor> prev, TabCol sel_cols, bool is_desc) {
        prev_ = std::move(prev);
        cols_ = prev_->get_col_offset(sel_cols);
        is_desc_ = is_desc;
        tuple_num = 0;
        used_tuple.clear();
    }

    void beginTuple() override { 
        //从子算子中读取所有记录
        prev_->beginTuple();
        tuples_.clear();
        while (!prev_->is_end()) {
            tuples_.push_back(prev_->Next());
            prev_->nextTuple();
        }
        
        //排序
        std::sort(tuples_.begin(), tuples_.end(), 
            [this](const std::unique_ptr<RmRecord>& a, const std::unique_ptr<RmRecord>& b) {
                int cmp = ix_compare(a->data + cols_.offset, b->data + cols_.offset, cols_.type, cols_.len);
                if(is_desc_){ return cmp > 0; } //降序
                return cmp < 0; //升序
            }
        );

        //指向第一条数据
        current_index_ = 0;
        tuple_num = tuples_.size();
    }

    void nextTuple() override {
        current_index_++;
    }

    std::unique_ptr<RmRecord> Next() override {
        if (current_index_ >= tuple_num) {
            return nullptr;
        }
        return std::make_unique<RmRecord>(tuples_[current_index_]->size, tuples_[current_index_]->data);
    }

    Rid &rid() override { return _abstract_rid; }

    bool is_end() const override {return current_index_ >= tuple_num;}

    size_t tupleLen() const override {return tuple_num;}

    const std::vector<ColMeta> &cols() const override {return prev_->cols();}
};
