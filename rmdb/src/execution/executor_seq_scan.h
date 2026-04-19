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

class SeqScanExecutor : public AbstractExecutor {
   private:
    std::string tab_name_;              // 表的名称
    std::vector<Condition> conds_;      // scan的条件
    RmFileHandle *fh_;                  // 表的数据文件句柄
    std::vector<ColMeta> cols_;         // scan后生成的记录的字段
    size_t len_;                        // scan后生成的每条记录的长度
    std::vector<Condition> fed_conds_;  // 同conds_，两个字段相同

    Rid rid_;
    std::unique_ptr<RecScan> scan_;     // table_iterator

    SmManager *sm_manager_;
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
        for(auto &cond : conds_)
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
        while(!scan_->is_end()){
            rid_ = scan_->rid();
            auto record = fh_->get_record(rid_, context_);
            if(eval_conds(*record))
            {
                return;
            }
            scan_->next();
        }
    }

   public:
    SeqScanExecutor(SmManager *sm_manager, std::string tab_name, std::vector<Condition> conds, Context *context) {
        sm_manager_ = sm_manager;
        tab_name_ = std::move(tab_name);
        conds_ = std::move(conds);
        TabMeta &tab = sm_manager_->db_.get_table(tab_name_);
        fh_ = sm_manager_->fhs_.at(tab_name_).get();
        cols_ = tab.cols;
        len_ = cols_.back().offset + cols_.back().len;

        context_ = context;

        fed_conds_ = conds_;
    }

    void beginTuple() override {
        scan_ = std::make_unique<RmScan>(fh_);
        find_next_valid_tuple();
    }

    void nextTuple() override {
        scan_->next();
        find_next_valid_tuple();
    }

    std::unique_ptr<RmRecord> Next() override {
        return fh_->get_record(rid_, context_);
    }

    bool is_end() const override {
        return scan_->is_end();
    }
    Rid &rid() override { return rid_; }

    size_t tupleLen() const override { return len_; }
    
    const std::vector<ColMeta> &cols() const override { return cols_; }
};