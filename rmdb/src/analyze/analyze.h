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

#include <cassert>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "parser/parser.h"
#include "system/sm.h"
#include "common/common.h"
#include "optimizer/aggregate_defs.h"

class Query{
    public:
    std::shared_ptr<ast::TreeNode> parse;
    // TODO jointree
    // where条件
    std::vector<Condition> conds;
    // 投影列
    std::vector<TabCol> cols;
    // 表名
    std::vector<std::string> tables;
    // update 的set 值
    std::vector<SetClause> set_clauses;
    //insert 的values值
    std::vector<Value> values;
    bool is_aggregate = false;
    std::vector<TabCol> group_by;
    std::vector<AggregateSpec> aggregates;
    std::vector<TabCol> output_cols;
    TabCol order_col;

    Query(){}

};

class Analyze
{
private:
    SmManager *sm_manager_;
public:
    Analyze(SmManager *sm_manager) : sm_manager_(sm_manager){}
    ~Analyze(){}

    std::shared_ptr<Query> do_analyze(std::shared_ptr<ast::TreeNode> root);

private:
    void analyze_select(const std::shared_ptr<ast::SelectStmt> &stmt, Query &query);
    // 校验列是否存在，若未指定表名则自动推断并补全
    TabCol check_column(const std::vector<ColMeta> &all_cols, TabCol target);
    // 获取指定表名列表中所有表的全部列元数据，拼接到 all_cols 中
    void get_all_cols(const std::vector<std::string> &tab_names, std::vector<ColMeta> &all_cols);
    // 将 Parser 层的 AST 条件(BinaryExpr) 转换为系统内部的 Condition 结构（纯格式转换，不做语义检查）
    void get_clause(const std::vector<std::shared_ptr<ast::BinaryExpr>> &sv_conds, std::vector<Condition> &conds);
    // 对 WHERE 条件做语义检查：补全列的表名、验证列存在性、检查左右类型匹配、将 Value 序列化为 raw 字节
    void check_clause(const std::vector<std::string> &tab_names, std::vector<Condition> &conds);
    // 将 Parser 层的 AST 值节点(ast::Value) 转换为系统内部的 Value 结构
    Value convert_sv_value(const std::shared_ptr<ast::Value> &sv_val);
    // 将 Parser 层的比较运算符枚举(ast::SvCompOp) 转换为系统内部的 CompOp 枚举
    CompOp convert_sv_comp_op(ast::SvCompOp op);
};

