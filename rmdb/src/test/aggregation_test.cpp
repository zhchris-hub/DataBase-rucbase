#include <gtest/gtest.h>
#include <filesystem>
#include <memory>
#include <optional>
#include <stdexcept>
#include <unistd.h>
#include "analyze/analyze.h"
#include "optimizer/optimizer.h"
#include "portal.h"

namespace {

struct QueryResult {
    std::vector<ColMeta> cols;
    std::vector<std::string> captions;
    std::vector<RmRecord> rows;
};

int int_at(const QueryResult &result, size_t row, size_t col) {
    int value;
    memcpy(&value, result.rows.at(row).data + result.cols.at(col).offset, sizeof(value));
    return value;
}

float float_at(const QueryResult &result, size_t row, size_t col) {
    float value;
    memcpy(&value, result.rows.at(row).data + result.cols.at(col).offset, sizeof(value));
    return value;
}

std::string text_at(const QueryResult &result, size_t row, size_t col) {
    const auto &meta = result.cols.at(col);
    const char *data = result.rows.at(row).data + meta.offset;
    return std::string(data, strnlen(data, meta.len));
}

class VectorExecutor : public AbstractExecutor {
    std::vector<ColMeta> cols_;
    std::vector<RmRecord> rows_;
    size_t current_ = 0;
public:
    VectorExecutor(std::vector<ColMeta> cols, std::vector<RmRecord> rows)
        : cols_(std::move(cols)), rows_(std::move(rows)) {}
    void beginTuple() override { current_ = 0; }
    void nextTuple() override { if (!is_end()) ++current_; }
    bool is_end() const override { return current_ >= rows_.size(); }
    std::unique_ptr<RmRecord> Next() override {
        return is_end() ? nullptr : std::make_unique<RmRecord>(rows_[current_]);
    }
    Rid &rid() override { return _abstract_rid; }
    const std::vector<ColMeta> &cols() const override { return cols_; }
    size_t tupleLen() const override { return cols_.back().offset + cols_.back().len; }
};

std::unique_ptr<AbstractExecutor> nullable_values(std::initializer_list<std::optional<int>> values) {
    std::vector<ColMeta> cols{{"t", "v", TYPE_INT, sizeof(int), 0, false}};
    std::vector<RmRecord> rows;
    for (const auto &value : values) {
        rows.emplace_back(sizeof(int));
        if (value) memcpy(rows.back().data, &*value, sizeof(int));
        else rows.back().set_null(0);
    }
    return std::make_unique<VectorExecutor>(std::move(cols), std::move(rows));
}

std::vector<AggregateSpec> scalar_aggregates() {
    std::vector<AggregateSpec> result;
    for (auto kind : {ast::AggregateKind::Count, ast::AggregateKind::Count,
                     ast::AggregateKind::Sum, ast::AggregateKind::Avg,
                     ast::AggregateKind::Min, ast::AggregateKind::Max}) {
        AggregateSpec spec;
        spec.kind = kind;
        spec.input = {"t", "v"};
        spec.output = {"agg", "a" + std::to_string(result.size())};
        spec.count_star = result.empty();
        if (kind == ast::AggregateKind::Avg) spec.output_type = TYPE_FLOAT;
        result.push_back(spec);
    }
    return result;
}

QueryResult collect(AbstractExecutor &executor) {
    QueryResult result;
    result.cols = executor.cols();
    for (executor.beginTuple(); !executor.is_end(); executor.nextTuple()) {
        result.rows.push_back(*executor.Next());
    }
    return result;
}

TEST(AggregationOperatorTest, NullableInputsAndRescanReset) {
    AggregateExecutor aggregate(nullable_values({std::nullopt, 6, -2, std::nullopt}),
                                scalar_aggregates(), {}, nullptr);
    for (int scan = 0; scan < 2; ++scan) {
        auto result = collect(aggregate);
        ASSERT_EQ(result.rows.size(), 1U);
        EXPECT_EQ(int_at(result, 0, 0), 4);
        EXPECT_EQ(int_at(result, 0, 1), 2);
        EXPECT_EQ(int_at(result, 0, 2), 4);
        EXPECT_FLOAT_EQ(float_at(result, 0, 3), 2.0f);
        EXPECT_EQ(int_at(result, 0, 4), -2);
        EXPECT_EQ(int_at(result, 0, 5), 6);
    }
    AggregateExecutor all_null(nullable_values({std::nullopt, std::nullopt}),
                               scalar_aggregates(), {}, nullptr);
    auto result = collect(all_null);
    ASSERT_EQ(result.rows.size(), 1U);
    EXPECT_EQ(int_at(result, 0, 0), 2);
    EXPECT_EQ(int_at(result, 0, 1), 0);
    for (size_t i = 2; i < result.cols.size(); ++i) {
        EXPECT_TRUE(result.rows[0].is_null(result.cols[i].offset));
    }
}

TEST(AggregationOperatorTest, NullGroupsAndSortOrder) {
    AggregateExecutor grouped(nullable_values({std::nullopt, 6, std::nullopt, 6}),
                              scalar_aggregates(), {{"t", "v"}}, nullptr);
    auto groups = collect(grouped);
    ASSERT_EQ(groups.rows.size(), 2U);
    EXPECT_TRUE(groups.rows[0].is_null(groups.cols[0].offset));
    EXPECT_EQ(int_at(groups, 0, 1), 2);
    EXPECT_EQ(int_at(groups, 0, 2), 0);
    EXPECT_EQ(int_at(groups, 1, 0), 6);
    EXPECT_EQ(int_at(groups, 1, 1), 2);
    std::vector<RmRecord> right_rows;
    right_rows.emplace_back(sizeof(int));
    right_rows.back().set_null(0);
    auto right = std::make_unique<VectorExecutor>(
        std::vector<ColMeta>{{"r", "v", TYPE_INT, sizeof(int), 0, false}}, std::move(right_rows));
    NestedLoopJoinExecutor joined(nullable_values({std::nullopt, 6}), std::move(right), {});
    for (int scan = 0; scan < 2; ++scan) {
        auto rows = collect(joined);
        ASSERT_EQ(rows.rows.size(), 2U);
        EXPECT_TRUE(rows.rows[0].is_null(0));
        EXPECT_TRUE(rows.rows[0].is_null(sizeof(int)));
        EXPECT_TRUE(rows.rows[1].is_null(sizeof(int)));
        EXPECT_EQ(int_at(rows, 1, 0), 6);
    }
    for (bool descending : {false, true}) {
        SortExecutor sorted(nullable_values({6, std::nullopt, -2}), {"t", "v"}, descending);
        EXPECT_EQ(sorted.tupleLen(), sizeof(int));
        for (int scan = 0; scan < 2; ++scan) {
            auto result = collect(sorted);
            ASSERT_EQ(result.rows.size(), 3U);
            EXPECT_TRUE(result.rows[descending ? 0 : 2].is_null(0));
            EXPECT_EQ(int_at(result, descending ? 1 : 0, 0), descending ? 6 : -2);
            EXPECT_EQ(int_at(result, descending ? 2 : 1, 0), descending ? -2 : 6);
        }
    }
}

class AggregationSqlTest : public ::testing::Test {
protected:
    std::filesystem::path original_;
    std::filesystem::path temp_;
    std::unique_ptr<DiskManager> disk_;
    std::unique_ptr<BufferPoolManager> buffer_;
    std::unique_ptr<RmManager> records_;
    std::unique_ptr<IxManager> indexes_;
    std::unique_ptr<SmManager> system_;
    std::unique_ptr<LockManager> locks_;
    std::unique_ptr<TransactionManager> transactions_;
    std::unique_ptr<LogManager> logs_;

    void SetUp() override {
        original_ = std::filesystem::current_path();
        char name[] = "/tmp/rmdb_aggregate_XXXXXX";
        char *path = mkdtemp(name);
        ASSERT_NE(path, nullptr);
        temp_ = path;
        std::filesystem::current_path(temp_);
        disk_ = std::make_unique<DiskManager>();
        buffer_ = std::make_unique<BufferPoolManager>(64, disk_.get());
        records_ = std::make_unique<RmManager>(disk_.get(), buffer_.get());
        indexes_ = std::make_unique<IxManager>(disk_.get(), buffer_.get());
        system_ = std::make_unique<SmManager>(disk_.get(), buffer_.get(), records_.get(), indexes_.get());
        locks_ = std::make_unique<LockManager>();
        transactions_ = std::make_unique<TransactionManager>(locks_.get(), system_.get());
        logs_ = std::make_unique<LogManager>(disk_.get());
        system_->create_db("db");
        system_->open_db("db");
    }

    void TearDown() override {
        if (system_) system_->close_db();
        std::filesystem::current_path(original_);
        logs_.reset();
        transactions_.reset();
        locks_.reset();
        system_.reset();
        indexes_.reset();
        records_.reset();
        buffer_.reset();
        disk_.reset();
        std::filesystem::remove_all(temp_);
    }

    QueryResult run(const std::string &sql) {
        ast::parse_tree.reset();
        YY_BUFFER_STATE input = yy_scan_string(sql.c_str());
        int status = yyparse();
        yy_delete_buffer(input);
        if (status != 0 || !ast::parse_tree) throw std::runtime_error("SQL parse failed: " + sql);
        Analyze analyze(system_.get());
        auto query = analyze.do_analyze(ast::parse_tree);
        ast::parse_tree.reset();
        Planner planner(system_.get());
        Optimizer optimizer(system_.get(), &planner);
        Portal portal(system_.get());
        QlManager ql(system_.get(), transactions_.get(), &planner);
        auto *txn = transactions_->begin(nullptr, logs_.get());
        Context context(locks_.get(), logs_.get(), txn);
        context.txn_mgr_ = transactions_.get();
        QueryResult result;
        try {
            auto statement = portal.start(optimizer.plan_query(query, &context), &context);
            if (statement->tag == PORTAL_ONE_SELECT) {
                result.cols = statement->root->cols();
                for (const auto &col : statement->sel_cols) result.captions.push_back(col.col_name);
                for (statement->root->beginTuple(); !statement->root->is_end(); statement->root->nextTuple()) {
                    auto row = statement->root->Next();
                    if (!row) throw std::runtime_error("Missing SELECT record");
                    result.rows.push_back(*row);
                }
            } else {
                txn_id_t id = txn->get_transaction_id();
                portal.run(statement, &ql, &id, &context);
            }
            transactions_->commit(txn, logs_.get());
        } catch (...) {
            transactions_->abort(txn, logs_.get());
            throw;
        }
        return result;
    }

    std::shared_ptr<ScanPlan> scan_plan(const std::string &sql) {
        ast::parse_tree.reset();
        YY_BUFFER_STATE input = yy_scan_string(sql.c_str());
        int status = yyparse();
        yy_delete_buffer(input);
        if (status != 0 || !ast::parse_tree) throw std::runtime_error("SQL parse failed");
        Analyze analyze(system_.get());
        auto query = analyze.do_analyze(ast::parse_tree);
        ast::parse_tree.reset();
        Planner planner(system_.get());
        auto dml = std::dynamic_pointer_cast<DMLPlan>(planner.do_planner(query, nullptr));
        auto projection = std::dynamic_pointer_cast<ProjectionPlan>(dml->subplan_);
        return std::dynamic_pointer_cast<ScanPlan>(projection->subplan_);
    }

    void populate() {
        run("create table sales (dept int, value int, weight float, label char(8));");
        run("insert into sales values (1, 2, 1.5, 'beta');");
        run("insert into sales values (1, 5, 2.5, 'alpha');");
        run("insert into sales values (2, 9, 4.0, 'gamma');");
    }
};

TEST_F(AggregationSqlTest, ScalarAggregatesAndOutputTypes) {
    populate();
    auto result = run("select count(*), count(value), sum(value), avg(value), min(value), max(value), sum(weight), avg(weight) from sales;");
    ASSERT_EQ(result.rows.size(), 1U);
    ASSERT_EQ(result.cols.size(), 8U);
    EXPECT_EQ(int_at(result, 0, 0), 3);
    EXPECT_EQ(int_at(result, 0, 1), 3);
    EXPECT_EQ(int_at(result, 0, 2), 16);
    EXPECT_FLOAT_EQ(float_at(result, 0, 3), 16.0f / 3);
    EXPECT_EQ(result.cols[3].type, TYPE_FLOAT);
    EXPECT_EQ(int_at(result, 0, 4), 2);
    EXPECT_EQ(int_at(result, 0, 5), 9);
    EXPECT_FLOAT_EQ(float_at(result, 0, 6), 8.0f);
    EXPECT_FLOAT_EQ(float_at(result, 0, 7), 8.0f / 3);
}

TEST_F(AggregationSqlTest, GroupingFilteringAndAggregateAliases) {
    populate();
    auto result = run("select dept as d, sum(value) as total, count(*) as n from sales where value > 2 group by dept order by total desc;");
    ASSERT_EQ(result.rows.size(), 2U);
    EXPECT_EQ(result.captions, (std::vector<std::string>{"d", "total", "n"}));
    EXPECT_EQ(int_at(result, 0, 0), 2);
    EXPECT_EQ(int_at(result, 0, 1), 9);
    EXPECT_EQ(int_at(result, 1, 0), 1);
    EXPECT_EQ(int_at(result, 1, 1), 5);
    EXPECT_EQ(int_at(result, 0, 2), 1);
    auto by_expression = run("select dept, sum(value) from sales group by dept order by sum(value);");
    EXPECT_EQ(int_at(by_expression, 0, 0), 1);
    EXPECT_EQ(int_at(by_expression, 1, 0), 2);
}

TEST_F(AggregationSqlTest, MultipleGroupingColumnsAndGroupingWithoutAggregate) {
    populate();
    run("insert into sales values (1, 2, 1.0, 'delta');");
    auto result = run("select dept, value, count(*) as n from sales group by dept, value order by n desc;");
    ASSERT_EQ(result.rows.size(), 3U);
    EXPECT_EQ(int_at(result, 0, 0), 1);
    EXPECT_EQ(int_at(result, 0, 1), 2);
    EXPECT_EQ(int_at(result, 0, 2), 2);
    auto groups = run("select dept from sales group by dept order by dept;");
    ASSERT_EQ(groups.rows.size(), 2U);
    EXPECT_EQ(int_at(groups, 0, 0), 1);
    EXPECT_EQ(int_at(groups, 1, 0), 2);
}

TEST_F(AggregationSqlTest, EmptyInputProducesZeroCountAndNullValues) {
    populate();
    auto result = run("select count(*), count(value), sum(value), avg(value), min(value), max(label) from sales where value > 100;");
    ASSERT_EQ(result.rows.size(), 1U);
    EXPECT_EQ(int_at(result, 0, 0), 0);
    EXPECT_EQ(int_at(result, 0, 1), 0);
    for (size_t i = 2; i < result.cols.size(); ++i) {
        EXPECT_TRUE(result.rows[0].is_null(result.cols[i].offset));
    }
    auto grouped = run("select dept, count(*) from sales where value > 100 group by dept;");
    EXPECT_TRUE(grouped.rows.empty());
    auto sorted = run("select sum(value) as total from sales where value > 100 order by total;");
    ASSERT_EQ(sorted.rows.size(), 1U);
    EXPECT_TRUE(sorted.rows[0].is_null(sorted.cols[0].offset));
}

TEST_F(AggregationSqlTest, StringMinMaxAndNumericValidation) {
    populate();
    auto result = run("select min(label), max(label), count(label) from sales;");
    ASSERT_EQ(result.rows.size(), 1U);
    EXPECT_EQ(text_at(result, 0, 0), "alpha");
    EXPECT_EQ(text_at(result, 0, 1), "gamma");
    EXPECT_EQ(int_at(result, 0, 2), 3);
    EXPECT_THROW(run("select sum(label) from sales;"), RMDBError);
    EXPECT_THROW(run("select avg(label) from sales;"), RMDBError);
}

TEST_F(AggregationSqlTest, InvalidGroupingAndUnknownColumnsAreRejected) {
    populate();
    EXPECT_THROW(run("select dept, count(*) from sales;"), RMDBError);
    EXPECT_THROW(run("select value, sum(value) from sales group by dept;"), RMDBError);
    EXPECT_THROW(run("select sum(missing) from sales;"), RMDBError);
    EXPECT_THROW(run("select count(*) from sales group by missing;"), RMDBError);
    EXPECT_THROW(run("select sum(*) from sales;"), RMDBError);
    EXPECT_THROW(run("select sum(value) from sales order by value;"), RMDBError);
    EXPECT_THROW(run("select dept as x, value as x from sales order by x;"), RMDBError);
}

TEST_F(AggregationSqlTest, ThreeWayJoinRescansAndFeedsAggregation) {
    for (const std::string table : {"a", "b", "c"}) {
        run("create table " + table + " (v int);");
        run("insert into " + table + " values (1);");
        run("insert into " + table + " values (2);");
    }
    auto product = run("select count(*), sum(a.v) from a, b, c;");
    ASSERT_EQ(product.rows.size(), 1U);
    EXPECT_EQ(int_at(product, 0, 0), 8);
    EXPECT_EQ(int_at(product, 0, 1), 12);
    auto joined = run("select a.v, count(*) from a, b, c where a.v = b.v and b.v = c.v group by a.v order by a.v;");
    ASSERT_EQ(joined.rows.size(), 2U);
    EXPECT_EQ(int_at(joined, 0, 0), 1);
    EXPECT_EQ(int_at(joined, 1, 0), 2);
    EXPECT_EQ(int_at(joined, 0, 1), 1);
    EXPECT_EQ(int_at(joined, 1, 1), 1);
    auto local_predicate = run("select count(*) from a, b where b.v = b.v;");
    ASSERT_EQ(local_predicate.rows.size(), 1U);
    EXPECT_EQ(int_at(local_predicate, 0, 0), 4);
}

TEST_F(AggregationSqlTest, OrderingUsesQualifiedColumnAndSelectedAlias) {
    populate();
    auto ordinary = run("select value as amount from sales order by amount desc;");
    ASSERT_EQ(ordinary.rows.size(), 3U);
    EXPECT_EQ(int_at(ordinary, 0, 0), 9);
    EXPECT_EQ(int_at(ordinary, 2, 0), 2);
    run("create table other (dept int);");
    run("insert into other values (7);");
    auto qualified = run("select sales.dept, other.dept from sales, other order by sales.dept desc;");
    EXPECT_EQ(int_at(qualified, 0, 0), 2);
    EXPECT_THROW(run("select sales.dept from sales, other order by dept;"), RMDBError);
}

TEST_F(AggregationSqlTest, PlannerUsesCompositeAndRangeIndexes) {
    populate();
    run("create index sales(dept, value);");
    std::string exact = "select value from sales where value = 5 and dept = 1 and weight > 0.0;";
    auto composite = scan_plan(exact);
    ASSERT_NE(composite, nullptr);
    EXPECT_EQ(composite->tag, T_IndexScan);
    EXPECT_EQ(composite->index_col_names_, (std::vector<std::string>{"dept", "value"}));
    auto point = run(exact);
    ASSERT_EQ(point.rows.size(), 1U);
    EXPECT_EQ(int_at(point, 0, 0), 5);
    run("create index sales(value);");
    std::string range_sql = "select value from sales where value > 2 and value <= 9 and value < 9;";
    auto range = scan_plan(range_sql);
    ASSERT_NE(range, nullptr);
    EXPECT_EQ(range->tag, T_IndexScan);
    EXPECT_EQ(range->index_col_names_, (std::vector<std::string>{"value"}));
    auto bounded = run(range_sql);
    ASSERT_EQ(bounded.rows.size(), 1U);
    EXPECT_EQ(int_at(bounded, 0, 0), 5);
    auto empty = run("select count(*) from sales where value >= 9 and value < 9;");
    EXPECT_EQ(int_at(empty, 0, 0), 0);
}

TEST_F(AggregationSqlTest, AssignmentConversionsAndTypeErrors) {
    run("create table conversions (n int, f float, s char(8));");
    run("insert into conversions values (3.9, 7, 'ok');");
    auto initial = run("select n, f from conversions;");
    ASSERT_EQ(initial.rows.size(), 1U);
    EXPECT_EQ(int_at(initial, 0, 0), 3);
    EXPECT_FLOAT_EQ(float_at(initial, 0, 1), 7.0f);
    run("update conversions set n = 2.9;");
    EXPECT_THROW(run("update conversions set s = 1;"), IncompatibleTypeError);
    EXPECT_THROW(run("select count(*) from conversions where s = 1;"), IncompatibleTypeError);
    EXPECT_THROW(run("insert into conversions values (1, 2, 3);"), IncompatibleTypeError);
    EXPECT_THROW(run("insert into conversions values (2147483648.0, 1, 'x');"), RMDBError);
    EXPECT_THROW(run("update conversions set n = -2147483904.0;"), RMDBError);
    EXPECT_THROW(run("update conversions set f = 999999999999999999999999999999999999999999.0;"), RMDBError);
    auto unchanged = run("select count(*), sum(n) from conversions;");
    EXPECT_EQ(int_at(unchanged, 0, 0), 1);
    EXPECT_EQ(int_at(unchanged, 0, 1), 2);
}

TEST_F(AggregationSqlTest, CharacterComparisonsRespectEachColumnWidth) {
    run("create table names (shortname char(2), longname char(8));");
    run("insert into names values ('ab', 'ab');");
    run("insert into names values ('ab', 'abc');");
    auto same_table = run("select count(*) from names where shortname = longname;");
    EXPECT_EQ(int_at(same_table, 0, 0), 1);
    run("create table narrow (name char(2));");
    run("insert into narrow values ('ab');");
    auto joined = run("select count(*) from names, narrow where names.longname = narrow.name;");
    EXPECT_EQ(int_at(joined, 0, 0), 1);
    auto reversed = run("select count(*) from narrow, names where narrow.name = names.longname;");
    EXPECT_EQ(int_at(reversed, 0, 0), 1);
}

TEST_F(AggregationSqlTest, IntegerSumOverflowIsReported) {
    run("create table numbers (v int);");
    run("insert into numbers values (2147483647);");
    run("insert into numbers values (1);");
    EXPECT_THROW(run("select sum(v) from numbers;"), RMDBError);
    auto average = run("select avg(v) from numbers;");
    ASSERT_EQ(average.rows.size(), 1U);
    EXPECT_FLOAT_EQ(float_at(average, 0, 0), 1073741824.0f);
}

}  // namespace
