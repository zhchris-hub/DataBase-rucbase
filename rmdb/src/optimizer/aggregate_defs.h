#pragma once

#include "common/common.h"
#include "parser/ast.h"

struct AggregateSpec {
    ast::AggregateKind kind = ast::AggregateKind::Count;
    TabCol input;
    TabCol output;
    bool count_star = false;
    ColType input_type = TYPE_INT;
    ColType output_type = TYPE_INT;
    int output_len = sizeof(int);
};

inline std::string aggregate_name(ast::AggregateKind kind) {
    switch (kind) {
        case ast::AggregateKind::Count: return "COUNT";
        case ast::AggregateKind::Sum: return "SUM";
        case ast::AggregateKind::Avg: return "AVG";
        case ast::AggregateKind::Max: return "MAX";
        case ast::AggregateKind::Min: return "MIN";
        default: throw InternalError("Unknown aggregate function");
    }
}
