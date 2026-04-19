# RMDB 执行层（Execution Layer）完全指南

> 本文档覆盖执行层的**架构设计、每个算子的实现细节、核心数据结构、调用链路、公共模式，以及后续拓展方向**。

---

## 目录

1. [执行层概述](#1-执行层概述)
2. [架构全景图](#2-架构全景图)
3. [核心数据结构](#3-核心数据结构)
4. [迭代器模型（Volcano Model）](#4-迭代器模型volcano-model)
5. [算子基类 AbstractExecutor](#5-算子基类-abstractexecutor)
6. [扫描算子](#6-扫描算子)
   - 6.1 SeqScanExecutor
   - 6.2 IndexScanExecutor
7. [DML 算子](#7-dml-算子)
   - 7.1 InsertExecutor
   - 7.2 DeleteExecutor
   - 7.3 UpdateExecutor
8. [连接算子](#8-连接算子)
   - 8.1 NestedLoopJoinExecutor
9. [投影算子](#9-投影算子)
   - 9.1 ProjectionExecutor
10. [排序算子](#10-排序算子)
    - 10.1 SortExecutor
11. [聚合算子](#11-聚合算子)
    - 11.1 AggregateExecutor
12. [执行管理器 QlManager](#12-执行管理器-qlmanager)
13. [Portal 层：从计划到算子树](#13-portal-层从计划到算子树)
14. [逻辑计划节点 Plan](#14-逻辑计划节点-plan)
15. [公共模式与复用代码](#15-公共模式与复用代码)
16. [完整调用链路](#16-完整调用链路)
17. [已知问题与注意事项](#17-已知问题与注意事项)
18. [后续拓展方向](#18-后续拓展方向)
19. [文件清单](#19-文件清单)

---

## 1. 执行层概述

执行层是 RMDB 的**查询执行引擎**，负责将优化器生成的查询计划（Plan）转换为物理算子树（Executor Tree），并通过迭代器模型逐条产出记录。

### 执行层的职责

- **SELECT**：通过扫描算子 + 连接算子 + 投影算子 + 排序/聚合算子，逐条产出结果记录
- **INSERT/DELETE/UPDATE**：通过 DML 算子，一次性完成所有数据修改（含索引维护）
- **DDL**：通过 `QlManager::run_mutli_query` 委托给 `SmManager` 执行

### 执行层在系统中的位置

```
SQL 文本
   ↓
Parser（语法解析器）→ AST
   ↓
Analyzer（语义分析器）→ Query
   ↓
Planner（优化器）→ Plan（逻辑计划）
   ↓
Portal（计划转换）→ Executor Tree（物理算子树）  ← 【执行层】
   ↓
执行引擎（迭代器模型）→ 结果记录
   ↓
Client（客户端输出）
```

---

## 2. 架构全景图

### 算子分类

```
AbstractExecutor（基类）
├── 扫描算子（叶子节点，直接从存储层读数据）
│   ├── SeqScanExecutor      — 顺序全表扫描
│   └── IndexScanExecutor    — 基于B+树索引的范围扫描
│
├── DML 算子（数据修改，调用一次 Next() 完成所有操作）
│   ├── InsertExecutor       — 插入记录 + 维护索引
│   ├── DeleteExecutor       — 删除记录 + 维护索引
│   └── UpdateExecutor       — 更新记录 + 维护索引
│
├── 连接算子（双子节点）
│   └── NestedLoopJoinExecutor — 嵌套循环连接
│
├── 投影算子（单子节点）
│   └── ProjectionExecutor   — 列裁剪
│
├── 排序算子（单子节点，物化算子）
│   └── SortExecutor         — ORDER BY 排序
│
└── 聚合算子（单子节点，物化算子）
    └── AggregateExecutor    — COUNT/SUM/AVG/MAX/MIN + GROUP BY
```

### 典型算子树示例

**SELECT name, age FROM student WHERE age > 20 ORDER BY age DESC**

```
ProjectionExecutor (name, age)
       ↓
  SortExecutor (age DESC)
       ↓
  SeqScanExecutor (student, age > 20)
```

**SELECT s.name, c.course_name FROM student s JOIN course c ON s.id = c.student_id WHERE c.score > 80**

```
ProjectionExecutor (s.name, c.course_name)
       ↓
NestedLoopJoinExecutor (s.id = c.student_id)
       ↓                    ↓
SeqScanExecutor(student)  SeqScanExecutor(course, score > 80)
```

---

## 3. 核心数据结构

### 3.1 RmRecord — 记录

```cpp
// rmdb/src/record/rm_defs.h
struct RmRecord {
    char* data;       // 记录的原始二进制数据
    int size;         // 记录大小（字节）
    bool allocated_;  // 是否已分配内存
};
```

- 记录是**定长的二进制字节块**
- 每个字段按照 `ColMeta.offset` 存放在 `data` 中
- 构造方式：`RmRecord(int size_)` 或 `RmRecord(int size_, char* data_)`

### 3.2 Rid — 记录标识

```cpp
// rmdb/src/defs.h
struct Rid {
    int page_no;  // 页号
    int slot_no;  // 槽号
};
```

- 唯一标识一条记录在数据文件中的**物理位置**
- 用于 `fh_->get_record(rid, context)` 获取记录

### 3.3 Iid — 索引标识

```cpp
// rmdb/src/index/ix_defs.h
struct Iid {
    int page_no;  // B+树叶子页号
    int slot_no;  // 叶子页内的槽号
};
```

- 唯一标识一个索引条目在 B+ 树中的位置
- 用于 `IxScan` 的范围扫描边界

### 3.4 ColMeta — 列元数据

```cpp
// rmdb/src/system/sm_meta.h
struct ColMeta {
    std::string tab_name;  // 所属表名
    std::string name;      // 列名
    ColType type;          // 类型：TYPE_INT / TYPE_FLOAT / TYPE_STRING
    int len;               // 长度（字节）
    int offset;            // 在记录中的偏移量
    bool index;            // 是否有索引
};
```

### 3.5 Condition — 条件

```cpp
// rmdb/src/common/common.h
struct Condition {
    TabCol lhs_col;      // 左操作数（列）
    CompOp op;           // 比较运算符：OP_EQ, OP_NE, OP_LT, OP_GT, OP_LE, OP_GE
    bool is_rhs_val;     // 右操作数是常量值还是列
    TabCol rhs_col;      // 右操作数（列），is_rhs_val=false 时有效
    Value rhs_val;       // 右操作数（值），is_rhs_val=true 时有效
};
```

### 3.6 Value — 常量值

```cpp
// rmdb/src/common/common.h
struct Value {
    ColType type;
    int int_val;
    float float_val;
    std::string str_val;
    std::shared_ptr<RmRecord> raw;  // 序列化后的二进制数据

    void init_raw(int len);  // 将 int_val/float_val/str_val 序列化到 raw->data
};
```

- `raw` 是关键字段：调用 `init_raw(len)` 后，`raw->data` 存储了可以直接与记录字段做二进制比较的数据
- 在条件判断中，`cond.rhs_val.raw->data` 就是右侧常量的二进制表示

### 3.7 SetClause — 更新子句

```cpp
// rmdb/src/common/common.h
struct SetClause {
    TabCol lhs;   // 要修改的列
    Value rhs;    // 新值
};
```

### 3.8 RecScan — 底层扫描器接口

```cpp
// rmdb/src/defs.h
class RecScan {
public:
    virtual ~RecScan() = default;
    virtual void next() = 0;
    virtual bool is_end() const = 0;
    virtual Rid rid() const = 0;
};
```

两个实现：
- **RmScan**：顺序遍历数据文件的所有记录（用于 SeqScan）
- **IxScan**：遍历 B+ 树索引的叶子节点在 [lower, upper) 范围内的条目（用于 IndexScan）

> **重要区分**：RecScan 是**存储层/索引层**的底层遍历器，只提供 `next()/is_end()/rid()`。AbstractExecutor 是**执行层**的算子接口，提供 `beginTuple()/nextTuple()/Next()/is_end()`。执行层算子内部使用 RecScan 来实现遍历。

---

## 4. 迭代器模型（Volcano Model）

RMDB 采用经典的 **Volcano/Iterator 模型**：

```
上层算子调用 → beginTuple() → nextTuple() → Next() → is_end()
                    ↓              ↓           ↓
底层算子/存储层 ← 初始化扫描    ← 移到下一条  ← 返回当前记录
```

### 核心接口

| 方法 | 作用 | 调用时机 |
|------|------|----------|
| `beginTuple()` | 初始化扫描器，定位到第一条有效记录 | 开始迭代前调用 |
| `nextTuple()` | 移动到下一条有效记录 | 每次取完一条后调用 |
| `Next()` | 返回当前记录（`unique_ptr<RmRecord>`） | 需要获取数据时调用 |
| `is_end()` | 判断是否已遍历完所有记录 | 循环条件判断 |

### 标准调用模式

```cpp
// 上层（QlManager::select_from）的调用方式
for (executor->beginTuple(); !executor->is_end(); executor->nextTuple()) {
    auto record = executor->Next();
    // 处理 record...
}
```

### 两类算子的行为差异

| | 扫描/连接/投影/排序/聚合算子 | DML 算子（Insert/Delete/Update） |
|---|---|---|
| **迭代方式** | 多次调用 beginTuple/nextTuple | 只调用一次 Next() |
| **Next() 返回** | 当前记录 | nullptr |
| **执行时机** | 逐条产出 | 一次性完成所有操作 |

---

## 5. 算子基类 AbstractExecutor

```
文件：rmdb/src/execution/executor_abstract.h
```

```cpp
class AbstractExecutor {
public:
    Rid _abstract_rid;             // 默认 rid（DML 算子使用）
    Context *context_;             // 执行上下文（事务、锁管理器、日志管理器）

    virtual void beginTuple() {}
    virtual void nextTuple() {}
    virtual bool is_end() const { return true; }
    virtual Rid &rid() = 0;                          // 纯虚函数
    virtual std::unique_ptr<RmRecord> Next() = 0;    // 纯虚函数
    virtual size_t tupleLen() const { return 0; }
    virtual const std::vector<ColMeta> &cols() const { ... }
    virtual ColMeta get_col_offset(const TabCol &target) { ... }
    virtual std::string getType() { return "AbstractExecutor"; }

    // 工具函数：在列元数据中查找指定列
    std::vector<ColMeta>::const_iterator get_col(
        const std::vector<ColMeta> &rec_cols, const TabCol &target);
};
```

### 关键方法说明

- **`rid()`**：纯虚函数，必须实现。扫描算子返回当前记录的 Rid，DML 算子返回 `_abstract_rid`
- **`Next()`**：纯虚函数，必须实现。扫描算子返回记录，DML 算子返回 nullptr
- **`get_col()`**：工具函数，通过 `TabCol{tab_name, col_name}` 在列元数据中查找并返回迭代器，找不到抛 `ColumnNotFoundError`
- **`tupleLen()`** 和 **`cols()`**：上层算子（如 Projection、NestedLoopJoin）需要知道子算子的记录长度和列信息

---

## 6. 扫描算子

### 6.1 SeqScanExecutor — 顺序扫描

```
文件：rmdb/src/execution/executor_seq_scan.h
类型：叶子算子（无子节点）
用途：全表扫描 + WHERE 条件过滤
底层扫描器：RmScan
```

#### 成员变量

| 变量 | 类型 | 作用 |
|------|------|------|
| `tab_name_` | string | 表名 |
| `conds_` / `fed_conds_` | vector\<Condition\> | WHERE 过滤条件（两者相同） |
| `fh_` | RmFileHandle* | 表数据文件句柄 |
| `cols_` | vector\<ColMeta\> | 表的所有列元数据 |
| `len_` | size_t | 一条记录的总长度 |
| `rid_` | Rid | 当前有效记录的位置 |
| `scan_` | unique_ptr\<RecScan\> | 底层扫描器（RmScan） |
| `sm_manager_` | SmManager* | 系统管理器 |

#### 核心逻辑

```
beginTuple():
  1. scan_ = new RmScan(fh_)    // 创建底层扫描器
  2. find_next_valid_tuple()     // 定位第一条满足条件的记录

nextTuple():
  1. scan_->next()               // 移到下一条
  2. find_next_valid_tuple()     // 跳过不满足条件的记录

Next():
  return fh_->get_record(rid_, context_)  // 返回当前记录

find_next_valid_tuple():
  while (!scan_->is_end()):
    rid_ = scan_->rid()
    record = fh_->get_record(rid_)
    if eval_conds(record):       // 所有条件都满足
      return                     // 找到了，停在这里
    scan_->next()                // 不满足，继续下一条
```

#### 条件判断函数

```
eval_cond(cond, record):
  1. 从 record 中取出左操作数数据：lhs_data = record.data + lhs_col.offset
  2. 取右操作数数据：
     - 常量值：rhs_data = cond.rhs_val.raw->data
     - 列引用：rhs_data = record.data + rhs_col.offset
  3. 用 ix_compare() 比较，根据 cond.op 返回 true/false

eval_conds(record):
  所有 cond 都满足 → true（AND 语义）
  任一 cond 不满足 → false
  conds_ 为空 → true（无条件时返回所有记录）
```

#### 为什么 scan_ 在 beginTuple() 中创建而非构造函数？

因为某些场景（如 NestedLoopJoin 中右表需要多次扫描），需要反复调用 `beginTuple()` 来**重置扫描器**。如果在构造函数中创建，就无法重新开始扫描。

---

### 6.2 IndexScanExecutor — 索引扫描

```
文件：rmdb/src/execution/executor_index_scan.h
类型：叶子算子（无子节点）
用途：利用 B+ 树索引进行范围扫描，比 SeqScan 更高效
底层扫描器：IxScan
```

#### 与 SeqScan 的对比

| | SeqScan | IndexScan |
|---|---|---|
| **底层扫描器** | RmScan（遍历数据文件） | IxScan（遍历 B+ 树叶子节点） |
| **扫描范围** | 整张表 | 索引范围 [lower, upper) |
| **适用场景** | 无索引或全表扫描 | 有匹配索引时 |
| **额外成员** | 无 | index_col_names_, index_meta_ |

#### 构造函数特殊逻辑：条件交换

```cpp
// 如果条件的左列不属于本表（如 B.id = A.id），需要交换
if (cond.lhs_col.tab_name != tab_name_) {
    std::swap(cond.lhs_col, cond.rhs_col);
    cond.op = swap_op.at(cond.op);  // < 变 >, <= 变 >= 等
}
```

#### beginTuple() — 索引范围计算（核心）

```
1. 获取 IxIndexHandle
2. 默认范围：lower = leaf_begin(), upper = leaf_end()（整棵树）
3. 根据 fed_conds_ 缩小范围：
   - OP_EQ: lower = lower_bound(key), upper = upper_bound(key)  → [key, key]
   - OP_LT: upper = lower_bound(key)   → [begin, key)
   - OP_GT: lower = upper_bound(key)   → (key, end)
   - OP_LE: upper = upper_bound(key)   → [begin, key]
   - OP_GE: lower = lower_bound(key)   → [key, end)
4. scan_ = new IxScan(ih, lower, upper, bpm)
5. find_next_valid_tuple()
```

#### lower_bound 和 upper_bound 语义

| 函数 | 语义 | 返回 |
|------|------|------|
| `ih->lower_bound(key)` | 第一个 **>=** key 的位置 | Iid |
| `ih->upper_bound(key)` | 第一个 **>** key 的位置 | Iid |
| `ih->leaf_begin()` | B+ 树最左叶子节点第一个位置 | Iid |
| `ih->leaf_end()` | B+ 树最右叶子节点的结束位置 | Iid |

**IxScan 的范围是左闭右开 [lower, upper)**，这就是为什么不同操作符对应不同的 bound 函数。

---

## 7. DML 算子

DML 算子的共同特点：
- 只调用**一次** `Next()`，在其中完成所有操作
- 返回 `nullptr`（不产出记录）
- 由 `QlManager::run_dml()` 触发：`exec->Next()`
- Delete 和 Update 的 `rids_` 是由 Portal 层预先用扫描算子收集好的

### 7.1 InsertExecutor — 插入

```
文件：rmdb/src/execution/executor_insert.h
```

#### Next() 流程

```
1. 构建 RmRecord（按列顺序填充 values_ 到 record.data）
   - 类型检查：col.type != val.type → 抛 IncompatibleTypeError
   - val.init_raw(col.len) → 序列化值
   - memcpy(rec.data + col.offset, val.raw->data, col.len)
2. 插入数据文件：rid_ = fh_->insert_record(rec.data, context_)
3. 维护索引：对每个索引
   - 拼装 key：从 rec.data 中按索引列的 offset/len 拷贝
   - ih->insert_entry(key, rid_, txn_)
```

### 7.2 DeleteExecutor — 删除

```
文件：rmdb/src/execution/executor_delete.h
```

#### Next() 流程

```
for each rid in rids_:
  1. record = fh_->get_record(rid, context_)
  2. 删除索引：对每个索引
     - 从 record 中拼装 key
     - ih->delete_entry(key, txn_)
  3. 删除记录：fh_->delete_record(rid, context_)
```

### 7.3 UpdateExecutor — 更新

```
文件：rmdb/src/execution/executor_update.h
```

#### Next() 流程

```
for each rid in rids_:
  1. record = fh_->get_record(rid, context_)
  2. 删除旧索引：对每个索引
     - 从 record（旧数据）中拼装 key
     - ih->delete_entry(key, txn_)
  3. 修改记录数据：
     for each set_clause:
       col = get_col(tab_.cols, clause.lhs)
       memcpy(record->data + col->offset, clause.rhs.raw->data, col->len)
  4. 写回数据文件：fh_->update_record(rid, record->data, context_)
  5. 插入新索引：对每个索引
     - 从 record（新数据）中拼装 key
     - ih->insert_entry(key, rid, txn_)
```

#### 操作顺序至关重要

```
删除旧索引 → 修改记录 → 写回文件 → 插入新索引
```

不能先插入新索引再删旧索引，否则可能导致唯一索引冲突。

### 索引 key 拼装（三个 DML 算子通用）

```cpp
char *key = new char[index.col_tot_len];
int offset = 0;
for (size_t j = 0; j < index.cols.size(); j++) {
    memcpy(key + offset, record->data + index.cols[j].offset, index.cols[j].len);
    offset += index.cols[j].len;
}
// 使用 key...
delete[] key;
```

对于组合索引，key 是多个列的二进制数据**按顺序拼接**。

---

## 8. 连接算子

### 8.1 NestedLoopJoinExecutor — 嵌套循环连接

```
文件：rmdb/src/execution/executor_nestedloop_join.h
类型：双子节点算子
用途：实现 FROM A, B WHERE A.x = B.y 的连接操作
```

#### 构造函数

```
1. len_ = left_->tupleLen() + right_->tupleLen()
2. cols_ = left 的列 + right 的列（right 的 offset 需要加上 left 的长度）
3. fed_conds_ = 连接条件
```

#### 记录拼接

连接后的记录 = 左记录 + 右记录（二进制拼接）：

```
|<--- left_->tupleLen() --->|<--- right_->tupleLen() --->|
|      左表记录数据          |      右表记录数据           |
```

右表列的 `offset` 在构造时加上了 `left_->tupleLen()`，所以 `eval_cond` 可以直接用统一的 offset 访问。

#### 核心逻辑 find_next_valid_tuple()

```
while (!left_->is_end()):
  while (!right_->is_end()):
    join_record = 拼接(left_->Next(), right_->Next())
    if eval_conds(join_record):
      return   // 找到匹配的组合
    right_->nextTuple()
  right_->beginTuple()  // 右表重新开始
  left_->nextTuple()    // 左表前进一条
isend = true
```

这是经典的**双重循环**：外循环遍历左表，内循环遍历右表。每次左表前进一条，右表都要从头扫描一遍。

#### beginTuple / nextTuple

```
beginTuple():
  left_->beginTuple()
  right_->beginTuple()
  find_next_valid_tuple()

nextTuple():
  right_->nextTuple()       // 从上次匹配位置的下一条继续
  find_next_valid_tuple()
```

---

## 9. 投影算子

### 9.1 ProjectionExecutor — 列裁剪

```
文件：rmdb/src/execution/executor_projection.h
类型：单子节点算子
用途：SELECT a, b FROM ... 中只取 a, b 列
```

#### 构造函数

```
1. 遍历 sel_cols（用户 SELECT 的列）
2. 在子算子的列中找到对应位置 → sel_idxs_
3. 重新计算 offset（投影后的列是紧密排列的）
4. len_ = 所有投影列长度之和
```

#### Next()

```
1. prev_record = prev_->Next()  // 从子算子拿完整记录
2. proj_record = new RmRecord(len_)
3. for each 投影列 i:
     memcpy(proj_record + proj_col.offset,
            prev_record + prev_col.offset,
            prev_col.len)
4. return proj_record
```

投影算子**不做过滤**，只做列裁剪。`beginTuple/nextTuple/is_end` 直接委托给子算子。

---

## 10. 排序算子

### 10.1 SortExecutor — ORDER BY 排序

```
文件：rmdb/src/execution/execution_sort.h
类型：单子节点算子（物化算子）
用途：ORDER BY col [ASC|DESC]
```

#### 物化算子的特点

与流式算子不同，排序算子**必须先读取所有记录**，才能排序后输出。因此它在 `beginTuple()` 中就完成了所有数据的读取和排序。

#### 成员变量

| 变量 | 类型 | 作用 |
|------|------|------|
| `prev_` | unique_ptr\<AbstractExecutor\> | 子算子 |
| `cols_` | ColMeta | 排序列的元数据 |
| `is_desc_` | bool | 是否降序 |
| `tuples_` | vector\<unique_ptr\<RmRecord\>\> | 存储所有记录 |
| `current_index_` | size_t | 当前输出位置 |
| `tuple_num` | size_t | 记录总数 |

#### beginTuple()

```
1. prev_->beginTuple()
2. 读取所有记录到 tuples_：
   while (!prev_->is_end()):
     tuples_.push_back(prev_->Next())
     prev_->nextTuple()
3. std::sort 排序：
   比较函数（lambda）：
     cmp = ix_compare(a 的排序列数据, b 的排序列数据, type, len)
     降序：cmp > 0 → a 排前面
     升序：cmp < 0 → a 排前面
4. current_index_ = 0
```

#### Next()

```
return RmRecord(tuples_[current_index_])  // 返回拷贝，不是移动
```

#### 当前限制

- 只支持**单列排序**（`ColMeta cols_` 是单个对象）
- 框架注释已标明需要自行修改支持多列

---

## 11. 聚合算子

### 11.1 AggregateExecutor — 聚合函数

```
文件：rmdb/src/execution/executor_aggregate.h + executor_aggregate.cpp
类型：单子节点算子（物化算子）
用途：COUNT / SUM / AVG / MAX / MIN + GROUP BY
```

#### 核心数据结构

**AggregateType — 聚合函数类型枚举**

```
COUNT, SUM, AVG, MAX, MIN
```

**AggregateFunction — 聚合函数描述符**

```cpp
struct AggregateFunction {
    AggregateType type;    // 聚合类型
    std::string col_name;  // 聚合列名（COUNT(*)时为空）
    std::string alias;     // 结果列别名
    ColType col_type;      // 列数据类型
    int col_len;           // 列长度
};
```

**GroupKey — 分组键**

```cpp
class GroupKey {
    std::vector<char> key_data_;  // 分组键的二进制数据
    size_t key_len_;
};
```

将 GROUP BY 涉及的多个列的值**按顺序拼接**成一个二进制 key，用于 unordered_map 分组。

**AggregateState — 聚合中间状态**

```cpp
struct AggregateState {
    long long count = 0;
    double sum = 0.0;
    double max_val = -inf;
    double min_val = +inf;
    bool has_value = false;
};
```

#### 执行流程

```
beginTuple():
  if (!is_executed_):
    executeAggregation()       // 一次性计算所有分组的聚合结果
    current_group_ = group_states_.begin()

executeAggregation():
  1. child_->beginTuple()
  2. while (!child_->is_end()):
       record = child_->Next()
       group_key = buildGroupKey(record)     // 构建分组键
       states = group_states_[group_key]     // 获取该分组的状态
       updateAggregateState(record, states)  // 更新聚合值
  3. 如果无 GROUP BY 且无数据 → 仍返回一行（如 COUNT 返回 0）

nextTuple():
  current_group_++

Next():
  return buildOutputRecord(current_group_->first, current_group_->second)
```

#### 输出记录格式

```
|<--- GROUP BY 列 --->|<--- 聚合结果列 --->|
```

每个分组输出一行，GROUP BY 列的值 + 各聚合函数的计算结果。

#### 聚合计算逻辑

| 类型 | 更新逻辑 | 输出 |
|------|----------|------|
| COUNT | state.count++ | int |
| SUM | state.sum += value | int 或 float |
| AVG | state.sum += value, state.count++ | float (sum/count) |
| MAX | state.max_val = max(max_val, value) | int 或 float |
| MIN | state.min_val = min(min_val, value) | int 或 float |

#### 当前限制

- 只支持 INT 和 FLOAT 类型的聚合
- STRING 类型的 SUM/AVG 不支持（会抛异常）
- 不支持 HAVING 子句
- 不支持 DISTINCT

---

## 12. 执行管理器 QlManager

```
文件：rmdb/src/execution/execution_manager.h + execution_manager.cpp
```

QlManager 是执行层的**入口**，提供三个执行接口：

### run_mutli_query — 执行 DDL

```cpp
void run_mutli_query(std::shared_ptr<Plan> plan, Context *context);
```

处理 CREATE TABLE / DROP TABLE / CREATE INDEX / DROP INDEX，直接委托给 SmManager。

### run_cmd_utility — 执行工具命令

```cpp
void run_cmd_utility(std::shared_ptr<Plan> plan, txn_id_t *txn_id, Context *context);
```

处理 HELP / SHOW TABLES / DESC TABLE / BEGIN / COMMIT / ABORT / ROLLBACK / SET 命令。

### select_from — 执行 SELECT 并输出

```cpp
void select_from(std::unique_ptr<AbstractExecutor> executorTreeRoot,
                 std::vector<TabCol> sel_cols, Context *context);
```

这是 SELECT 语句的核心执行入口：

```
1. 打印表头（列名）
2. for (executorTreeRoot->beginTuple(); !executorTreeRoot->is_end(); executorTreeRoot->nextTuple()):
     record = executorTreeRoot->Next()
     将每个字段转为 string 并打印
     同时写入 output.txt
3. 打印记录数
```

支持的类型转换：
- INT → `std::to_string(*(int *)buf)`
- FLOAT → `std::to_string(*(float *)buf)`
- STRING → `std::string(buf, len)`

### run_dml — 执行 DML

```cpp
void run_dml(std::unique_ptr<AbstractExecutor> exec);
```

极其简单：`exec->Next()`。因为 DML 算子的 Next() 内部已经完成了所有操作。

---

## 13. Portal 层：从计划到算子树

```
文件：rmdb/src/portal.h
```

Portal 是**计划（Plan）到物理算子树（Executor Tree）的桥梁**。

### start() — 创建 PortalStmt

根据 Plan 类型，决定执行方式：

| Plan 类型 | Portal 类型 | 执行方式 |
|-----------|-------------|----------|
| OtherPlan / SetKnobPlan | PORTAL_CMD_UTILITY | run_cmd_utility |
| DDLPlan | PORTAL_MULTI_QUERY | run_mutli_query |
| DMLPlan (T_select) | PORTAL_ONE_SELECT | select_from |
| DMLPlan (T_Insert) | PORTAL_DML_WITHOUT_SELECT | run_dml |
| DMLPlan (T_Delete) | PORTAL_DML_WITHOUT_SELECT | run_dml |
| DMLPlan (T_Update) | PORTAL_DML_WITHOUT_SELECT | run_dml |

### Delete/Update 的特殊处理

```cpp
// Delete 和 Update 需要先收集所有 rid
std::unique_ptr<AbstractExecutor> scan = convert_plan_executor(x->subplan_, context);
std::vector<Rid> rids;
for (scan->beginTuple(); !scan->is_end(); scan->nextTuple()) {
    rids.push_back(scan->rid());
}
// 然后创建 DML 算子
auto root = std::make_unique<DeleteExecutor>(..., rids, ...);
```

为什么要**预先收集 rid**？因为在删除/更新过程中，修改数据会影响扫描器的遍历（如删除当前记录后，scan 的指针可能失效）。预先收集 rid 可以避免这个问题。

### convert_plan_executor() — 递归转换

```
ProjectionPlan  → ProjectionExecutor(convert(子计划))
ScanPlan(SeqScan)  → SeqScanExecutor
ScanPlan(IndexScan) → IndexScanExecutor
JoinPlan → NestedLoopJoinExecutor(convert(左), convert(右))
SortPlan → SortExecutor(convert(子计划))
```

---

## 14. 逻辑计划节点 Plan

```
文件：rmdb/src/optimizer/plan.h
```

每种 SQL 操作对应一个 Plan 子类：

```
Plan（基类）
├── ScanPlan        — 扫描计划（SeqScan 或 IndexScan）
│   ├── tab_name_
│   ├── conds_
│   ├── cols_
│   └── index_col_names_
│
├── JoinPlan        — 连接计划
│   ├── left_       — 左子计划
│   ├── right_      — 右子计划
│   ├── conds_      — 连接条件
│   └── type        — 连接类型（目前只有 INNER_JOIN）
│
├── ProjectionPlan  — 投影计划
│   ├── subplan_
│   └── sel_cols_
│
├── SortPlan        — 排序计划
│   ├── subplan_
│   ├── sel_col_    — 排序列（单列）
│   └── is_desc_
│
├── DMLPlan         — DML 计划（Insert/Delete/Update/Select）
│   ├── subplan_    — 子计划（Select 时为查询树）
│   ├── tab_name_
│   ├── values_     — Insert 的值
│   ├── conds_      — WHERE 条件
│   └── set_clauses_ — Update 的 SET 子句
│
├── DDLPlan         — DDL 计划（Create/Drop Table/Index）
├── OtherPlan       — 工具命令计划
└── SetKnobPlan     — SET 配置计划
```

### PlanTag 枚举

```cpp
enum PlanTag {
    T_Invalid, T_Help, T_ShowTable, T_DescTable,
    T_CreateTable, T_DropTable, T_CreateIndex, T_DropIndex,
    T_SetKnob,
    T_Insert, T_Update, T_Delete, T_select,
    T_Transaction_begin, T_Transaction_commit, T_Transaction_abort, T_Transaction_rollback,
    T_SeqScan, T_IndexScan,
    T_NestLoop, T_SortMerge,
    T_Sort, T_Projection
};
```

---

## 15. 公共模式与复用代码

### 15.1 eval_cond / eval_conds — 条件判断

被 SeqScan、IndexScan、NestedLoopJoin 三个算子各自独立实现（代码相同）。

```cpp
bool eval_cond(const Condition &cond, const RmRecord &record) {
    auto lhs_col = get_col(cols_, cond.lhs_col);
    char *lhs_data = record.data + lhs_col->offset;
    char *rhs_data = cond.is_rhs_val ?
        cond.rhs_val.raw->data :
        record.data + get_col(cols_, cond.rhs_col)->offset;
    int cmp = ix_compare(lhs_data, rhs_data, lhs_col->type, lhs_col->len);
    switch (cond.op) { /* OP_EQ/NE/LT/GT/LE/GE */ }
}

bool eval_conds(const RmRecord &record) {
    for (auto &cond : conds_)
        if (!eval_cond(cond, record)) return false;
    return true;  // AND 语义
}
```

**优化建议**：可以将这两个函数提取到基类或工具类中，避免代码重复。

### 15.2 find_next_valid_tuple — 查找下一条有效记录

SeqScan 和 IndexScan 的实现几乎一样：

```cpp
void find_next_valid_tuple() {
    while (!scan_->is_end()) {
        rid_ = scan_->rid();
        auto record = fh_->get_record(rid_, context_);
        if (eval_conds(*record)) break;
        scan_->next();
    }
}
```

### 15.3 索引 key 拼装

Insert、Delete、Update 三个 DML 算子都有相同的索引 key 拼装代码：

```cpp
char *key = new char[index.col_tot_len];
int offset = 0;
for (size_t j = 0; j < index.cols.size(); j++) {
    memcpy(key + offset, record->data + index.cols[j].offset, index.cols[j].len);
    offset += index.cols[j].len;
}
```

### 15.4 ix_compare — 类型安全的值比较

来自索引层，支持 INT/FLOAT/STRING 的二进制比较。被所有需要条件判断的算子复用。

---

## 16. 完整调用链路

### SELECT 语句

```
客户端: "SELECT name FROM student WHERE age > 20 ORDER BY age"
  ↓
Parser → AST (SelectStmt)
  ↓
Analyzer → Query
  ↓
Planner → Plan:
  DMLPlan(T_select)
    └── ProjectionPlan(name)
          └── SortPlan(age, ASC)
                └── ScanPlan(T_SeqScan, student, age > 20)
  ↓
Portal::start() → PortalStmt(PORTAL_ONE_SELECT)
  convert_plan_executor() 递归转换：
    ProjectionExecutor
      └── SortExecutor
            └── SeqScanExecutor
  ↓
Portal::run() → QlManager::select_from()
  for (root->beginTuple(); !root->is_end(); root->nextTuple()):
    record = root->Next()
    → ProjectionExecutor::Next()
      → SortExecutor::Next()  // 返回排序后的第 current_index_ 条
      → 投影裁剪
    打印 record
```

### INSERT 语句

```
客户端: "INSERT INTO student VALUES (1, 'Alice', 20)"
  ↓
Parser → AST (InsertStmt)
  ↓
Planner → DMLPlan(T_Insert)
  ↓
Portal::start() → PortalStmt(PORTAL_DML_WITHOUT_SELECT)
  InsertExecutor(sm_manager, "student", values, context)
  ↓
Portal::run() → QlManager::run_dml()
  exec->Next()
    → 构建 RmRecord
    → fh_->insert_record()
    → 对每个索引: ih->insert_entry()
```

### DELETE 语句

```
客户端: "DELETE FROM student WHERE age < 18"
  ↓
Portal::start():
  1. scan = SeqScanExecutor(student, age < 18)
  2. 收集 rids：for (scan->beginTuple(); ...; scan->nextTuple()) rids.push_back(scan->rid())
  3. root = DeleteExecutor(sm_manager, "student", conds, rids, context)
  ↓
Portal::run() → QlManager::run_dml()
  exec->Next()
    → for each rid: 删除索引 + 删除记录
```

### UPDATE 语句

```
客户端: "UPDATE student SET age = 21 WHERE name = 'Alice'"
  ↓
Portal::start():
  1. scan = SeqScanExecutor(student, name = 'Alice')
  2. 收集 rids
  3. root = UpdateExecutor(sm_manager, "student", set_clauses, conds, rids, context)
  ↓
Portal::run() → QlManager::run_dml()
  exec->Next()
    → for each rid: 删旧索引 → 改记录 → 写回 → 插新索引
```

---

## 17. 已知问题与注意事项

### 17.1 SortExecutor.tupleLen() 返回值错误

当前代码：
```cpp
size_t tupleLen() const override { return tuple_num; }
```

`tuple_num` 是**记录条数**，不是**记录长度**。应改为：
```cpp
size_t tupleLen() const override { return prev_->tupleLen(); }
```

### 17.2 SortExecutor.cols_ 类型问题

当前 `cols_` 的类型是 `ColMeta`（单个），但变量名暗示应该是 `vector<ColMeta>`。实际上这里只用于存排序列的元数据，用作排序比较。注释原文是"框架中只支持一个键排序"。

### 17.3 UpdateExecutor 中 update_record 的调用顺序

当前代码是先 `fh_->update_record`，再插入新索引。这在语义上可能有问题：如果插入新索引失败（如唯一约束冲突），记录已经被修改了。更安全的做法是先检查新 key 是否冲突，再写入。

### 17.4 eval_cond/eval_conds 代码重复

SeqScan、IndexScan、NestedLoopJoin 三个算子各自有一份相同的实现。建议提取到 AbstractExecutor 基类或公共工具函数中。

### 17.5 IndexScanExecutor.eval_conds 使用 conds_ 而非 fed_conds_

当前代码中 `eval_conds` 遍历的是 `conds_`，而不是 `fed_conds_`。虽然在构造函数最后 `fed_conds_ = conds_`（条件交换后赋值），但 `eval_conds` 直接用了 `conds_`，这在条件交换后可能导致问题，因为 `conds_` 已经被修改了，所以实际上是正确的。但为了清晰性，建议统一使用 `fed_conds_`。

### 17.6 DML 算子缺少 key 的内存管理

当前使用 `new char[]` + `delete[] key` 手动管理内存。建议改用 `std::vector<char>` 或 RAII 方式，避免异常时内存泄漏。

### 17.7 ProjectionExecutor.is_end() 缺少 const override

```cpp
bool is_end() {  // 缺少 const 和 override
```

应改为：
```cpp
bool is_end() const override {
```

### 17.8 【已修复】AggregateExecutor.executeAggregation() 死循环

**问题**：循环中只调用了 `child_->Next()` 获取记录，但从未调用 `child_->nextTuple()` 推进子算子游标，导致 `child_->is_end()` 永远为 false → 死循环。

**修复前**：
```cpp
while (!child_->is_end()) {
    auto record = child_->Next();
    // ...处理记录...
    updateAggregateState(*record, states);
    // ← 缺少 child_->nextTuple()
}
```

**修复后**：
```cpp
while (!child_->is_end()) {
    auto record = child_->Next();
    // ...处理记录...
    updateAggregateState(*record, states);
    child_->nextTuple();  // ← 补上游标推进
}
```

### 17.9 【已修复】AggregateExecutor.Next() 重复推进游标

**问题**：`Next()` 内部调用了 `nextTuple()`，而 `QlManager::select_from()` 的标准调用模式是：
```cpp
for (root->beginTuple(); !root->is_end(); root->nextTuple()) {
    auto record = root->Next();  // Next() 内部又调了 nextTuple()
}                                // 循环体末尾再调一次 nextTuple()
```
导致每次循环推进两步，**跳过一半的分组结果**。

**修复前**：
```cpp
std::unique_ptr<RmRecord> AggregateExecutor::Next() {
    if (is_end()) return nullptr;
    auto result = buildOutputRecord(current_group_->first, current_group_->second);
    nextTuple();   // ← 多余，违反迭代器协议
    return result;
}
```

**修复后**：
```cpp
std::unique_ptr<RmRecord> AggregateExecutor::Next() {
    if (is_end()) return nullptr;
    return buildOutputRecord(current_group_->first, current_group_->second);
}
```

### 17.10 【已修复】AggregateExecutor 构造函数中 GROUP BY 列的 offset 未重新计算

**问题**：构造 `output_cols_` 时，直接把子算子中 GROUP BY 列的 `ColMeta` 原封不动 push 进去，`offset` 保留的是子算子中的原始偏移。但 `buildOutputRecord()` 构建输出记录时，GROUP BY 数据从 offset 0 开始紧密排列。`QlManager::select_from()` 按 `col.offset` 读数据时会读到错误位置。

**示例**：子算子列为 `[id(offset=0), name(offset=4), age(offset=24)]`，GROUP BY age：
- 输出记录中 age 实际在 offset 0
- 但 `output_cols_[0].offset = 24`（原始偏移）→ 读错位置

**修复前**：
```cpp
for (const auto& col : group_by_cols_) {
    output_cols_.push_back(col);          // offset 未修正
    output_len_ += col.len;
}
```

**修复后**：
```cpp
for (const auto& col : group_by_cols_) {
    auto output_col = col;
    output_col.offset = output_len_;      // 从 0 开始重新计算
    output_cols_.push_back(output_col);
    output_len_ += output_col.len;
}
```

---

## 18. 后续拓展方向

### 18.1 多列排序（优先级：高）

当前 SortExecutor 只支持单列排序。需要修改的文件链：

```
ast.h (OrderBy) → yacc.y (语法规则) → plan.h (SortPlan) → 
planner.cpp (generate_sort_plan) → portal.h → execution_sort.h
```

核心改动：
- `ColMeta cols_` → `vector<ColMeta> sort_cols_`
- `bool is_desc_` → `vector<bool> is_descs_`
- 排序 lambda：逐列比较，第一列相同比第二列...

### 18.2 Sort-Merge Join（优先级：中）

当前只有 NestedLoopJoin（O(n*m) 复杂度）。对于有序数据，Sort-Merge Join 更高效（O(n+m)）。

框架已预留了 `T_SortMerge` PlanTag 和 `SetKnobType::EnableSortMerge`。

实现思路：
1. 对两个子算子按连接键排序
2. 双指针同步推进
3. 处理重复键的情况

### 18.3 Hash Join（优先级：中）

对于等值连接，Hash Join 通常最快：
1. Build 阶段：对小表建哈希表
2. Probe 阶段：扫描大表，用哈希表匹配

### 18.4 HAVING 子句（优先级：中）

在 AggregateExecutor 输出后增加条件过滤。可以在聚合算子后面套一个条件过滤算子。

### 18.5 DISTINCT（优先级：中）

可以用 Sort + 去重 实现，或者用 Hash 去重。

### 18.6 LIMIT / OFFSET（优先级：低）

新增 LimitExecutor：
- 记录已输出条数
- 超过 limit 时 is_end() 返回 true
- offset 条记录跳过不输出

### 18.7 子查询支持（优先级：低）

支持 `WHERE col IN (SELECT ...)` 等子查询语法。需要在执行层支持嵌套的算子树。

### 18.8 事务与锁集成（优先级：高）

当前执行层**未实现事务逻辑**。需要在以下位置加锁：
- **扫描算子**：读记录前加共享锁（S锁）
- **DML 算子**：修改记录前加排他锁（X锁）
- **表级**：加意向锁（IS/IX）

具体策略：
- 执行层加表级意向锁
- 记录层（rm_file_handle）和索引层（ix_index_handle）加行级锁

### 18.9 日志与恢复（优先级：高）

DML 操作需要写 WAL 日志：
- INSERT：写 InsertLog
- DELETE：写 DeleteLog（记录旧数据）
- UPDATE：写 UpdateLog（记录旧数据和新数据）

### 18.10 执行层优化

- **向量化执行**：每次处理一批记录而非一条，提高 CPU 缓存利用率
- **编译执行**：将算子树编译为机器码，消除虚函数调用开销
- **并行执行**：多线程并行扫描和计算
- **索引优化**：自动选择最优索引（已有优化器基础支持）
- **谓词下推**：将过滤条件尽量下推到扫描层

---

## 19. 文件清单

| 文件 | 作用 | 状态 |
|------|------|------|
| `executor_abstract.h` | 算子基类，定义迭代器接口和工具函数 | ✅ 框架提供 |
| `executor_seq_scan.h` | 顺序扫描算子 | ✅ 已实现 |
| `executor_index_scan.h` | 索引扫描算子 | ✅ 已实现 |
| `executor_insert.h` | 插入算子 | ✅ 框架已实现 |
| `executor_delete.h` | 删除算子 | ✅ 已实现 |
| `executor_update.h` | 更新算子 | ✅ 已实现 |
| `executor_nestedloop_join.h` | 嵌套循环连接算子 | ✅ 已实现 |
| `executor_projection.h` | 投影算子 | ✅ 已实现 |
| `execution_sort.h` | 排序算子 | ✅ 已实现（单列） |
| `executor_aggregate.h/.cpp` | 聚合算子 | ✅ 已实现 |
| `execution_manager.h/.cpp` | 执行管理器 QlManager | ✅ 框架提供 |
| `execution_defs.h` | 执行层公共定义 | ✅ 框架提供 |
| `execution_common.h` | MVCC 相关工具函数（预留） | ⬜ 待实现 |
| `execution.h` | 执行层总头文件 | ✅ 框架提供 |

---

> **文档版本**：v1.0  
> **最后更新**：2026-04-19  
> **覆盖范围**：执行层全部 10 个算子 + 执行管理器 + Portal + 逻辑计划 + 拓展方向
