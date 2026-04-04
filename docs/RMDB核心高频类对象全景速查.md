# RMDB 核心高频类对象全景速查（完整版）

> 目标：列出“高频类对象”的完整成员结构与作用，减少你频繁跳定义的痛苦。  
> 说明：以下内容聚焦**你当前阅读主线**涉及的类（执行层 + 计划层 + 核心存储接口）。

---

## 1) 总览：从 SQL 到执行结果的高频对象链路

```text
SQL 文本
 -> Parser(AST)
 -> Query(语义信息)
 -> Plan(执行计划)
 -> QlManager(执行调度)
 -> Executor(AbstractExecutor 及子类)
 -> RmRecord(记录数据)
 -> RecordPrinter / Context 输出
```

---

## 2) 执行层（Execution）— 类 + 完整成员清单

### 2.1 `AbstractExecutor`
**位置**：`rmdb/src/execution/executor_abstract.h`

**核心成员**
- `Rid _abstract_rid;`
- `Context *context_;`

**核心接口**
- `beginTuple()` / `nextTuple()` / `is_end()`
- `Next()` / `rid()`
- `cols()` / `tupleLen()` / `getType()`
- `get_col_offset(...)` / `get_col(...)`

**作用**：所有执行器统一协议父类。

---

### 2.2 `QlManager`
**位置**：`rmdb/src/execution/execution_manager.h`

**核心成员**
- `SmManager *sm_manager_;`
- `TransactionManager *txn_mgr_;`
- `Planner *planner_;`

**核心接口**
- `run_mutli_query(...)`
- `run_cmd_utility(...)`
- `select_from(...)`
- `run_dml(...)`

---

### 2.3 `SeqScanExecutor`
**位置**：`rmdb/src/execution/executor_seq_scan.h`

**成员**
- `std::string tab_name_;`
- `std::vector<Condition> conds_;`
- `RmFileHandle *fh_;`
- `std::vector<ColMeta> cols_;`
- `size_t len_;`
- `std::vector<Condition> fed_conds_;`
- `Rid rid_;`
- `std::unique_ptr<RecScan> scan_;`
- `SmManager *sm_manager_;`

---

### 2.4 `IndexScanExecutor`
**位置**：`rmdb/src/execution/executor_index_scan.h`

**成员**
- `std::string tab_name_;`
- `TabMeta tab_;`
- `std::vector<Condition> conds_;`
- `RmFileHandle *fh_;`
- `std::vector<ColMeta> cols_;`
- `size_t len_;`
- `std::vector<Condition> fed_conds_;`
- `std::vector<std::string> index_col_names_;`
- `IndexMeta index_meta_;`
- `Rid rid_;`
- `std::unique_ptr<RecScan> scan_;`
- `SmManager *sm_manager_;`

---

### 2.5 `ProjectionExecutor`
**位置**：`rmdb/src/execution/executor_projection.h`

**成员**
- `std::unique_ptr<AbstractExecutor> prev_;`
- `std::vector<ColMeta> cols_;`
- `size_t len_;`
- `std::vector<size_t> sel_idxs_;`

---

### 2.6 `AggregateExecutor`
**位置**：`rmdb/src/execution/executor_aggregate.h`

**成员**
- `std::unique_ptr<AbstractExecutor> child_;`
- `std::vector<AggregateFunction> agg_functions_;`
- `std::vector<ColMeta> group_by_cols_;`
- `std::vector<ColMeta> output_cols_;`
- `size_t output_len_;`
- `std::unordered_map<GroupKey, std::vector<AggregateState>, GroupKeyHash> group_states_;`
- `decltype(group_states_)::iterator current_group_;`
- `bool is_executed_;`
- `bool has_next_;`
- `Rid rid_;`

---

### 2.7 `InsertExecutor`
**位置**：`rmdb/src/execution/executor_insert.h`

**成员**
- `TabMeta tab_;`
- `std::vector<Value> values_;`
- `RmFileHandle *fh_;`
- `std::string tab_name_;`
- `Rid rid_;`
- `SmManager *sm_manager_;`

---

### 2.8 `DeleteExecutor`
**位置**：`rmdb/src/execution/executor_delete.h`

**成员**
- `TabMeta tab_;`
- `std::vector<Condition> conds_;`
- `RmFileHandle *fh_;`
- `std::vector<Rid> rids_;`
- `std::string tab_name_;`
- `SmManager *sm_manager_;`

---

### 2.9 `UpdateExecutor`
**位置**：`rmdb/src/execution/executor_update.h`

**成员**
- `TabMeta tab_;`
- `std::vector<Condition> conds_;`
- `RmFileHandle *fh_;`
- `std::vector<Rid> rids_;`
- `std::string tab_name_;`
- `std::vector<SetClause> set_clauses_;`
- `SmManager *sm_manager_;`

---

## 3) 计划层（Optimizer/Planner）— 类 + 完整成员清单

### 3.1 `Plan`
**位置**：`rmdb/src/optimizer/plan.h`

**成员**
- `PlanTag tag;`

---

### 3.2 `ScanPlan`
**成员**
- `std::string tab_name_;`
- `std::vector<ColMeta> cols_;`
- `std::vector<Condition> conds_;`
- `size_t len_;`
- `std::vector<Condition> fed_conds_;`
- `std::vector<std::string> index_col_names_;`

---

### 3.3 `JoinPlan`
**成员**
- `std::shared_ptr<Plan> left_;`
- `std::shared_ptr<Plan> right_;`
- `std::vector<Condition> conds_;`
- `JoinType type;`

---

### 3.4 `ProjectionPlan`
**成员**
- `std::shared_ptr<Plan> subplan_;`
- `std::vector<TabCol> sel_cols_;`

---

### 3.5 `SortPlan`
**成员**
- `std::shared_ptr<Plan> subplan_;`
- `TabCol sel_col_;`
- `bool is_desc_;`

---

### 3.6 `DMLPlan`
**成员**
- `std::shared_ptr<Plan> subplan_;`
- `std::string tab_name_;`
- `std::vector<Value> values_;`
- `std::vector<Condition> conds_;`
- `std::vector<SetClause> set_clauses_;`

---

### 3.7 `DDLPlan`
**成员**
- `std::string tab_name_;`
- `std::vector<std::string> tab_col_names_;`
- `std::vector<ColDef> cols_;`

---

### 3.8 `OtherPlan`
**成员**
- `std::string tab_name_;`

---

### 3.9 `SetKnobPlan`
**成员**
- `ast::SetKnobType set_knob_type_;`
- `bool bool_value_;`

---

### 3.10 `plannerInfo`
**成员**
- `std::shared_ptr<ast::SelectStmt> parse;`
- `std::vector<Condition> where_conds;`
- `std::vector<TabCol> sel_cols;`
- `std::shared_ptr<Plan> plan;`
- `std::vector<std::shared_ptr<Plan>> table_scan_executors;`
- `std::vector<SetClause> set_clauses;`

---

## 4) 公共上下文与输出

### 4.1 `Context`
**位置**：`rmdb/src/common/context.h`

**成员**
- `LockManager *lock_mgr_;`
- `LogManager *log_mgr_;`
- `Transaction *txn_;`
- `char *data_send_;`
- `int *offset_;`
- `bool ellipsis_;`

---

### 4.2 `RecordPrinter`
**位置**：`rmdb/src/record_printer.h`

**成员**
- `static constexpr size_t COL_WIDTH = 16;`
- `size_t num_cols;`

---

## 5) 存储与索引核心接口（高频调用点）

### 5.1 `RmFileHandle`
**位置**：`rmdb/src/record/rm_file_handle.h`

**关键成员**
- `DiskManager *disk_manager_;`
- `BufferPoolManager *buffer_pool_manager_;`
- `int fd_;`
- `RmFileHdr file_hdr_;`

**高频接口**
- `get_record(...)`
- `insert_record(...)`
- `delete_record(...)`
- `update_record(...)`

---

### 5.2 `IxIndexHandle`
**位置**：`rmdb/src/index/ix_index_handle.h`

**关键成员**
- `DiskManager *disk_manager_;`
- `BufferPoolManager *buffer_pool_manager_;`
- `int fd_;`
- `IxFileHdr* file_hdr_;`

**高频接口**
- `get_value(...)`
- `insert_entry(...)`
- `delete_entry(...)`

---

## 6) 你最应该先背住的“极简字段清单”（减少跳转）

- `JoinPlan`：`left_ / right_ / conds_`
- `ProjectionPlan`：`subplan_ / sel_cols_`
- `SortPlan`：`subplan_ / sel_col_ / is_desc_`
- `DMLPlan`：`subplan_ / tab_name_ / values_ / conds_ / set_clauses_`
- `ScanPlan`：`tab_name_ / conds_ / cols_ / len_ / index_col_names_`
- `AggregateExecutor`：`child_ / group_states_ / current_group_ / has_next_`

---

> 如果你还想把更底层类（比如 `TabMeta/ColMeta/Condition/Value`）也加进来，我可以继续补全。这个版本已经覆盖你当前最常跳的类成员。