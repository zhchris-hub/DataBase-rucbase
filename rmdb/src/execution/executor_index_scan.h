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

class IndexScanExecutor : public AbstractExecutor {
   private:
    std::string tab_name_;                      // 表名称
    TabMeta tab_;                               // 表的元数据
    std::vector<Condition> conds_;              // 扫描条件
    RmFileHandle *fh_;                          // 表的数据文件句柄
    std::vector<ColMeta> cols_;                 // 需要读取的字段
    size_t len_;                                // 选取出来的一条记录的长度
    std::vector<Condition> fed_conds_;          // 扫描条件，和conds_字段相同

    std::vector<std::string> index_col_names_;  // index scan涉及到的索引包含的字段
    IndexMeta index_meta_;                      // index scan涉及到的索引元数据

    Rid rid_;
    std::unique_ptr<RecScan> scan_;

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
        while (!scan_->is_end()) {
            rid_ = scan_->rid();
            auto record = fh_->get_record(rid_, context_);
            if (eval_conds(*record)) {
                break;
            }
            scan_->next();
        }
    }
   public:
    IndexScanExecutor(SmManager *sm_manager, std::string tab_name, std::vector<Condition> conds, std::vector<std::string> index_col_names,
                    Context *context) {
        sm_manager_ = sm_manager;
        context_ = context;
        tab_name_ = std::move(tab_name);
        tab_ = sm_manager_->db_.get_table(tab_name_);
        conds_ = std::move(conds);
        // index_no_ = index_no;
        index_col_names_ = index_col_names; 
        index_meta_ = *(tab_.get_index_meta(index_col_names_));
        fh_ = sm_manager_->fhs_.at(tab_name_).get();
        cols_ = tab_.cols;
        len_ = cols_.back().offset + cols_.back().len;
        std::map<CompOp, CompOp> swap_op = {
            {OP_EQ, OP_EQ}, {OP_NE, OP_NE}, {OP_LT, OP_GT}, {OP_GT, OP_LT}, {OP_LE, OP_GE}, {OP_GE, OP_LE},
        };

        for (auto &cond : conds_) {
            if (cond.lhs_col.tab_name != tab_name_) {
                // lhs is on other table, now rhs must be on this table
                assert(!cond.is_rhs_val && cond.rhs_col.tab_name == tab_name_);
                // swap lhs and rhs
                std::swap(cond.lhs_col, cond.rhs_col);
                cond.op = swap_op.at(cond.op);
            }
        }
        fed_conds_ = conds_;
    }

    void beginTuple() override {
        auto ih = sm_manager_->ihs_.at(sm_manager_->get_ix_manager()->get_index_name(tab_name_, index_col_names_)).get();

        //默认扫描整个索引
        Iid lower = ih->leaf_begin();
        Iid upper = ih->leaf_end();

        //更具条件缩小范围
        for(auto &cond : fed_conds_) {
            if(cond.is_rhs_val){
                char *key = cond.rhs_val.raw->data;
                if(cond.op == OP_EQ){
                    lower = ih->lower_bound(key);
                    upper = ih->upper_bound(key);
                }else if(cond.op == OP_LT){
                    upper = ih->lower_bound(key);
                }else if(cond.op == OP_GT){
                    lower = ih->upper_bound(key);
                }else if(cond.op == OP_LE){
                    upper = ih->upper_bound(key);
                }else if(cond.op == OP_GE){
                    lower = ih->lower_bound(key);
                }
            }
        }
        scan_ = std::make_unique<IxScan>(ih, lower, upper, sm_manager_->get_bpm());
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
    size_t tupleLen() const override {
        return len_;
    }

    const std::vector<ColMeta> &cols() const { return cols_; }
    Rid &rid() override { return rid_; }
};