/* Copyright (c) 2023 Renmin University of China
RMDB is licensed under Mulan PSL v2.
You can use this software according to the terms and conditions of the Mulan PSL v2.
You may obtain a copy of Mulan PSL v2 at:
        http://license.coscl.org.cn/MulanPSL2
THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
See the Mulan PSL v2 for more details. */

#include "analyze.h"
#include <algorithm>
#include <cmath>
#include <limits>

namespace {

void coerce_assignment(Value &value, const ColMeta &column) {
    if (column.type == TYPE_FLOAT && value.type == TYPE_INT) {
        value.set_float(static_cast<float>(value.int_val));
    } else if (column.type == TYPE_INT && value.type == TYPE_FLOAT) {
        double truncated = std::trunc(static_cast<double>(value.float_val));
        if (!std::isfinite(truncated) || truncated < std::numeric_limits<int>::min() ||
            truncated > std::numeric_limits<int>::max()) {
            throw RMDBError("Numeric value exceeds INT range");
        }
        value.set_int(static_cast<int>(truncated));
    }
    if (column.type != value.type) {
        throw IncompatibleTypeError(coltype2str(column.type), coltype2str(value.type));
    }
    if (value.type == TYPE_STRING && value.str_val.size() > static_cast<size_t>(column.len)) {
        throw StringOverflowError();
    }
}

}  // namespace

/**
 * @description: 分析器，进行语义分析和查询重写，需要检查不符合语义规定的部分
 * @param {shared_ptr<ast::TreeNode>} parse parser生成的结果集
 * @return {shared_ptr<Query>} Query 
 */
std::shared_ptr<Query> Analyze::do_analyze(std::shared_ptr<ast::TreeNode> parse)
{
    std::shared_ptr<Query> query = std::make_shared<Query>();
    if (auto x = std::dynamic_pointer_cast<ast::SelectStmt>(parse))
    {
        analyze_select(x, *query);
    } else if (auto x = std::dynamic_pointer_cast<ast::UpdateStmt>(parse)) {
        if(!sm_manager_->db_.is_table(x->tab_name)){
            throw TableNotFoundError(x->tab_name);
        }
        query->tables.push_back(x->tab_name);
        get_clause(x->conds, query->conds);
        check_clause(query->tables, query->conds);
        TabMeta &tab = sm_manager_->db_.get_table(x->tab_name);
        for (auto &sv_set : x->set_clauses) {
            SetClause clause;
            clause.lhs = {.tab_name = x->tab_name, .col_name = sv_set->col_name};
            auto col = tab.get_col(sv_set->col_name);  // 列不存在会抛 ColumnNotFoundError
            clause.rhs = convert_sv_value(sv_set->val);
            coerce_assignment(clause.rhs, *col);
            clause.rhs.init_raw(col->len);
            query->set_clauses.push_back(clause);
        }

    } else if (auto x = std::dynamic_pointer_cast<ast::DeleteStmt>(parse)) {
        if(!sm_manager_->db_.is_table(x->tab_name)) {
            throw TableNotFoundError(x->tab_name);
        }
        query->tables.push_back(x->tab_name);
        //处理where条件
        get_clause(x->conds, query->conds);
        check_clause({x->tab_name}, query->conds);        
    } else if (auto x = std::dynamic_pointer_cast<ast::InsertStmt>(parse)) {
        if(!sm_manager_->db_.is_table(x->tab_name)) {
            throw TableNotFoundError(x->tab_name);
        }
        query->tables.push_back(x->tab_name);
        if(x->vals.empty() || x->vals.size() != sm_manager_->db_.get_table(x->tab_name).cols.size()){
            throw InvalidValueCountError();
        }
        const TabMeta &tab = sm_manager_->db_.get_table(x->tab_name);
        for(size_t i = 0; i < x->vals.size() ; i++)
        {
            Value val = convert_sv_value(x->vals[i]);
            const ColMeta &col = tab.cols[i];
            coerce_assignment(val, col);
            query->values.push_back(std::move(val));
        }
    } else {
        // do nothing
    }
    query->parse = std::move(parse);
    return query;
}


void Analyze::analyze_select(const std::shared_ptr<ast::SelectStmt> &stmt, Query &query) {
    query.tables = stmt->tabs;
    for (const auto &name : query.tables) {
        if (!sm_manager_->db_.is_table(name)) throw TableNotFoundError(name);
    }
    std::vector<ColMeta> all_cols;
    get_all_cols(query.tables, all_cols);
    const auto same_col = [](const TabCol &a, const TabCol &b) {
        return a.tab_name == b.tab_name && a.col_name == b.col_name;
    };
    for (const auto &col : stmt->group_by) {
        TabCol resolved = check_column(all_cols, {col->tab_name, col->col_name});
        if (std::none_of(query.group_by.begin(), query.group_by.end(),
                         [&](const TabCol &other) { return same_col(resolved, other); })) {
            query.group_by.push_back(resolved);
        }
    }
    query.is_aggregate = !query.group_by.empty() ||
        std::any_of(stmt->cols.begin(), stmt->cols.end(), [](const auto &col) {
            return col->aggregate != ast::AggregateKind::None;
        });

    auto selected = stmt->cols;
    if (selected.empty()) {
        for (const auto &col : all_cols) {
            selected.push_back(std::make_shared<ast::Col>(col.tab_name, col.name));
        }
    }
    auto resolve_aggregate = [&](const std::shared_ptr<ast::Col> &item) {
        AggregateSpec spec;
        spec.kind = item->aggregate;
        spec.count_star = item->col_name == "*";
        if (spec.count_star) {
            if (spec.kind != ast::AggregateKind::Count) {
                throw RMDBError("Only COUNT accepts '*'");
            }
        } else {
            spec.input = check_column(all_cols, {item->tab_name, item->col_name});
            const auto &col = *sm_manager_->db_.get_table(spec.input.tab_name).get_col(spec.input.col_name);
            spec.input_type = col.type;
            spec.output_type = col.type;
            spec.output_len = col.len;
            if ((spec.kind == ast::AggregateKind::Sum || spec.kind == ast::AggregateKind::Avg) &&
                col.type == TYPE_STRING) {
                throw RMDBError("SUM and AVG require a numeric column");
            }
        }
        if (spec.kind == ast::AggregateKind::Count) {
            spec.output_type = TYPE_INT;
            spec.output_len = sizeof(int);
        } else if (spec.kind == ast::AggregateKind::Avg) {
            spec.output_type = TYPE_FLOAT;
            spec.output_len = sizeof(float);
        }
        return spec;
    };

    for (const auto &item : selected) {
        TabCol source;
        std::string caption = item->col_name;
        if (item->aggregate == ast::AggregateKind::None) {
            source = check_column(all_cols, {item->tab_name, item->col_name});
            if (query.is_aggregate && std::none_of(query.group_by.begin(), query.group_by.end(),
                [&](const TabCol &group) { return same_col(group, source); })) {
                throw RMDBError("Selected column must appear in GROUP BY: " + source.col_name);
            }
        } else {
            AggregateSpec spec = resolve_aggregate(item);
            spec.output = {"__aggregate", "a" + std::to_string(query.aggregates.size())};
            source = spec.output;
            query.aggregates.push_back(spec);
            std::string argument = item->tab_name.empty() ? item->col_name :
                                   item->tab_name + "." + item->col_name;
            caption = aggregate_name(item->aggregate) + "(" + argument + ")";
        }
        query.cols.push_back(source);
        query.output_cols.push_back({"", item->alias.empty() ? caption : item->alias});
    }

    get_clause(stmt->conds, query.conds);
    check_clause(query.tables, query.conds);
    if (!stmt->has_sort) return;
    const auto &order = stmt->order->cols;
    if (order->aggregate != ast::AggregateKind::None) {
        if (!query.is_aggregate) throw RMDBError("ORDER BY aggregate must appear in SELECT");
        AggregateSpec target = resolve_aggregate(order);
        auto found = std::find_if(query.aggregates.begin(), query.aggregates.end(), [&](const auto &spec) {
            return spec.kind == target.kind && spec.count_star == target.count_star &&
                   (spec.count_star || same_col(spec.input, target.input));
        });
        if (found == query.aggregates.end()) throw RMDBError("ORDER BY aggregate must appear in SELECT");
        query.order_col = found->output;
        return;
    }
    int alias_index = -1;
    if (order->tab_name.empty()) {
        for (size_t i = 0; i < selected.size(); ++i) {
            if (!selected[i]->alias.empty() && selected[i]->alias == order->col_name) {
                if (alias_index >= 0) throw AmbiguousColumnError(order->col_name);
                alias_index = static_cast<int>(i);
            }
        }
    }
    if (alias_index >= 0) {
        query.order_col = query.cols[alias_index];
    } else {
        query.order_col = check_column(all_cols, {order->tab_name, order->col_name});
        if (query.is_aggregate && std::none_of(query.group_by.begin(), query.group_by.end(),
            [&](const TabCol &group) { return same_col(group, query.order_col); })) {
            throw RMDBError("ORDER BY column must appear in GROUP BY");
        }
    }
}


TabCol Analyze::check_column(const std::vector<ColMeta> &all_cols, TabCol target) {
    if (target.tab_name.empty()) {
        // Table name not specified, infer table name from column name
        std::string tab_name;
        for (auto &col : all_cols) {
            if (col.name == target.col_name) {
                if (!tab_name.empty()) {
                    throw AmbiguousColumnError(target.col_name);
                }
                tab_name = col.tab_name;
            }
        }
        if (tab_name.empty()) {
            throw ColumnNotFoundError(target.col_name);
        }
        target.tab_name = tab_name;
    } else {
        bool found = false;
        for (auto &col : all_cols) {
            if (col.tab_name == target.tab_name && col.name == target.col_name) {
                found = true;
                break;
            }
        }
        if (!found) {
            throw ColumnNotFoundError(target.col_name);
        }
    }
    return target;
}

void Analyze::get_all_cols(const std::vector<std::string> &tab_names, std::vector<ColMeta> &all_cols) {
    for (auto &sel_tab_name : tab_names) {
        // 这里db_不能写成get_db(), 注意要传指针
        const auto &sel_tab_cols = sm_manager_->db_.get_table(sel_tab_name).cols;
        all_cols.insert(all_cols.end(), sel_tab_cols.begin(), sel_tab_cols.end());
    }
}

void Analyze::get_clause(const std::vector<std::shared_ptr<ast::BinaryExpr>> &sv_conds, std::vector<Condition> &conds) {
    conds.clear();
    for (auto &expr : sv_conds) {
        Condition cond;
        cond.lhs_col = {.tab_name = expr->lhs->tab_name, .col_name = expr->lhs->col_name};
        cond.op = convert_sv_comp_op(expr->op);
        if (auto rhs_val = std::dynamic_pointer_cast<ast::Value>(expr->rhs)) {
            cond.is_rhs_val = true;
            cond.rhs_val = convert_sv_value(rhs_val);
        } else if (auto rhs_col = std::dynamic_pointer_cast<ast::Col>(expr->rhs)) {
            cond.is_rhs_val = false;
            cond.rhs_col = {.tab_name = rhs_col->tab_name, .col_name = rhs_col->col_name};
        }
        conds.push_back(cond);
    }
}

void Analyze::check_clause(const std::vector<std::string> &tab_names, std::vector<Condition> &conds) {
    // auto all_cols = get_all_cols(tab_names);
    std::vector<ColMeta> all_cols;
    get_all_cols(tab_names, all_cols);
    // Get raw values in where clause
    for (auto &cond : conds) {
        // Infer table name from column name
        cond.lhs_col = check_column(all_cols, cond.lhs_col);
        if (!cond.is_rhs_val) {
            cond.rhs_col = check_column(all_cols, cond.rhs_col);
        }
        TabMeta &lhs_tab = sm_manager_->db_.get_table(cond.lhs_col.tab_name);
        auto lhs_col = lhs_tab.get_col(cond.lhs_col.col_name);
        ColType lhs_type = lhs_col->type;
        ColType rhs_type;
        if (cond.is_rhs_val) {
            // int → float 隐式提升（安全，不丢精度）
            if (lhs_type == TYPE_FLOAT && cond.rhs_val.type == TYPE_INT) {
                cond.rhs_val.set_float((float)cond.rhs_val.int_val);
            }
            rhs_type = cond.rhs_val.type;
        } else {
            TabMeta &rhs_tab = sm_manager_->db_.get_table(cond.rhs_col.tab_name);
            auto rhs_col = rhs_tab.get_col(cond.rhs_col.col_name);
            rhs_type = rhs_col->type;
        }
        if (lhs_type != rhs_type) {
            throw IncompatibleTypeError(coltype2str(lhs_type), coltype2str(rhs_type));
        }
        if (cond.is_rhs_val) cond.rhs_val.init_raw(lhs_col->len);
    }
}


Value Analyze::convert_sv_value(const std::shared_ptr<ast::Value> &sv_val) {
    Value val;
    if (auto int_lit = std::dynamic_pointer_cast<ast::IntLit>(sv_val)) {
        val.set_int(int_lit->val);
    } else if (auto float_lit = std::dynamic_pointer_cast<ast::FloatLit>(sv_val)) {
        if (!std::isfinite(float_lit->val)) throw RMDBError("Numeric value exceeds FLOAT range");
        val.set_float(float_lit->val);
    } else if (auto str_lit = std::dynamic_pointer_cast<ast::StringLit>(sv_val)) {
        val.set_str(str_lit->val);
    } else {
        throw InternalError("Unexpected sv value type");
    }
    return val;
}

CompOp Analyze::convert_sv_comp_op(ast::SvCompOp op) {
    std::map<ast::SvCompOp, CompOp> m = {
        {ast::SV_OP_EQ, OP_EQ}, {ast::SV_OP_NE, OP_NE}, {ast::SV_OP_LT, OP_LT},
        {ast::SV_OP_GT, OP_GT}, {ast::SV_OP_LE, OP_LE}, {ast::SV_OP_GE, OP_GE},
    };
    return m.at(op);
}
