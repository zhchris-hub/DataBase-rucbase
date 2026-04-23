# SQL执行流程与执行计划层讲解版

这份文档的目的很简单：

- 不追求写成一份特别正式的项目规范文档
- 就是把之前那次关于**RMDB 执行计划层**的回答整理成一份适合反复阅读的讲解稿
- 重点是帮助你从**SQL 执行流程**和**整个项目架构**的角度，真正看懂当前项目里的执行计划层

你可以把这份文档理解成：

> 一份“站在当前 RMDB 项目代码之上”，专门讲清楚 `SQL -> AST -> Query -> Plan -> Executor` 这条链路的阅读稿。

---

## 一、先给一句总定义

在这个项目里，可以把整条链路先粗暴地记成下面这样：

- **parser** 负责把 SQL 变成语法树
- **analyze** 负责把语法树变成语义正确、类型正确、列名补全后的内部查询对象 `Query`
- **optimizer / planner / plan** 负责把 `Query` 变成 `Plan` 树
- **portal** 负责把 `Plan` 树翻译成 `Executor` 树，并决定走哪种执行入口
- **execution / ql_manager** 负责真正跑执行器，访问存储/索引/事务模块，产出结果

也就是说，**执行计划层不是直接执行 SQL 的地方，但它决定 SQL 以后怎么执行**。

---

## 二、先从整条 SQL 执行链路看全局

结合当前项目真实入口，主链路在 `src/rmdb.cpp` 里非常清楚：

```cpp
std::shared_ptr<Query> query = analyze->do_analyze(ast::parse_tree);
std::shared_ptr<Plan> plan = optimizer->plan_query(query, context);
std::shared_ptr<PortalStmt> portalStmt = portal->start(plan, context);
portal->run(portalStmt, ql_manager.get(), &txn_id, context);
```

所以当前 RMDB 的核心流水线其实就是：

```text
SQL string
-> Parser
-> AST
-> Analyze
-> Query
-> Optimizer/Planner
-> Plan
-> Portal
-> Executor Tree / Utility Dispatch
-> QlManager
-> Storage / Index / Transaction / Log
-> Result
```

如果把它映射到项目架构图中，大致就是：

- **左边**
  - `parse`
  - `analyze`
- **中间 optimizer 大框**
  - `plan_query`
  - `do_planner`
  - `Plan` 树生成
- **中间 portal**
  - `start`
  - `run`
- **右边 executor / storage / transaction / log**
  - 真正执行与持久化

所以你以后看任何 SQL 执行问题，先不要一头扎进某个 executor 里，而是先问自己：

- 这条 SQL 现在在哪一层？
- 当前处理的是 `AST`、`Query`、`Plan`，还是 `Executor`？

这个区分非常关键。

---

## 三、执行计划层到底是什么

在当前项目里，所谓“执行计划层”，严格说不是某一个单独文件，而是一组协作层：

- `src/optimizer/plan.h`
  - 定义所有 `Plan` 节点类型
- `src/optimizer/optimizer.h`
  - 把 `Query` 分派给 `OtherPlan` 或 `Planner`
- `src/optimizer/planner.h/.cpp`
  - 真正生成 `ScanPlan` / `JoinPlan` / `SortPlan` / `ProjectionPlan` / `DMLPlan` / `DDLPlan`
- `src/portal.h`
  - 把 `Plan` 变成 `Executor`
  - 决定走 select / dml / ddl / utility 哪条执行路径

所以你可以把“执行计划层”理解为：

> 从 `Query` 开始，到 `Plan` 生成，再到 `Portal` 进行桥接转换这一整段。

也就是说，它不是单个点，而是一段中间地带。

---

## 四、一定要分清的三层：`Query`、`Plan`、`Executor`

这是最容易混的地方。

### 1. `Query` 不是执行计划

`Query` 定义在 `src/analyze/analyze.h`，里面存的主要是：

- `parse`
- `conds`
- `cols`
- `tables`
- `set_clauses`
- `values`

它的本质是：

- SQL 已经通过语义检查
- 列名已经补全
- `where` 条件已经变成内部 `Condition`
- 常量值已经变成内部 `Value`

但是它还没有决定：

- 扫描要不要走索引
- 多表怎么 join
- 要不要 sort
- 最后怎么 projection

所以：

- **`Query` 是语义对象**
- **不是执行策略对象**

### 2. `Plan` 才是执行计划

`Plan` 定义在 `src/optimizer/plan.h`，它描述的是：

- 这条 SQL 属于哪一类
- 打算怎么访问表
- 如何连接
- 是否排序
- 如何投影

所以：

- **`Plan` 是“怎么执行”的描述**
- **它还不是实际运行的东西**

### 3. `Executor` 才是真正执行器

`AbstractExecutor` 定义在 `src/execution/executor_abstract.h`，统一协议是：

- `beginTuple()`
- `nextTuple()`
- `Next()`
- `is_end()`
- `cols()`
- `tupleLen()`
- `rid()`

也就是说：

- **`Plan` 决定策略**
- **`Executor` 负责真正跑起来**

以后你只要一乱，就先回到这三句话：

- `Query`：语义化查询对象
- `Plan`：执行策略树
- `Executor`：真正跑的算子树

---

## 五、为什么执行计划层是“整个 SQL 执行的中转站”

因为它刚好卡在两个世界中间。

### 上游：SQL 语义世界

Analyze 这边关心的是：

- 表名是否存在
- 列名是否合法
- 条件左右类型是否匹配
- 常量值是否能转成内部格式

它不关心：

- 用不用索引
- join 顺序
- 是不是先 sort
- 是不是回表

### 下游：物理执行世界

Executor 这边关心的是：

- 扫哪张表
- 用哪个索引
- 从哪个边界开始扫
- 左右儿子是谁
- 每次返回一条什么样的 `RmRecord`

而执行计划层做的，就是把上游的语义问题翻译成下游的执行问题。

所以说它是“中转站”非常准确。

---

## 六、这个项目里 `Plan` 体系长什么样

`src/optimizer/plan.h` 里有几个核心计划节点。

### 1. `PlanTag`

项目里有这些关键标签：

```cpp
T_Insert
T_Update
T_Delete
T_select
T_SeqScan
T_IndexScan
T_NestLoop
T_SortMerge
T_Sort
T_Projection
```

这说明当前项目的计划层是**混合型**的：

- 有语句级计划
  - `T_Insert`
  - `T_Update`
  - `T_Delete`
  - `T_select`
- 也有算子级计划
  - `T_SeqScan`
  - `T_IndexScan`
  - `T_NestLoop`
  - `T_Sort`
  - `T_Projection`

所以不要把它想成特别纯粹的“逻辑计划系统”，它更像是一个教学型、实用型的执行计划树框架。

### 2. `ScanPlan`

表示表访问方式：

- 顺序扫描 `T_SeqScan`
- 索引扫描 `T_IndexScan`

内部关键信息包括：

- `tab_name_`
- `conds_`
- `index_col_names_`

所以 `ScanPlan` 已经在说：

- 扫哪张表
- 携带哪些条件
- 如果走索引，用哪组索引列

### 3. `JoinPlan`

表示两个子计划的连接：

- `left_`
- `right_`
- `conds_`

这是典型二叉树节点。

### 4. `ProjectionPlan`

表示最后输出哪些列。

### 5. `SortPlan`

表示 `ORDER BY`。

### 6. `DMLPlan`

这个特别重要。

它不是 scan / join 这种底层访问节点，而是**语句级的包装节点**。

例如：

- `SELECT` 最后会包成 `DMLPlan(T_select, subplan=ProjectionPlan(...))`
- `DELETE` 最后会包成 `DMLPlan(T_Delete, subplan=ScanPlan(...))`

所以你可以把它看成 SQL 语句在计划树最外层的“壳”。

### 7. `DDLPlan` / `OtherPlan` / `SetKnobPlan`

这些表示：

- DDL
- help/show
- begin/commit/rollback
- set knob

这些计划通常不需要构造完整的查询执行器树。

---

## 七、现在看真正的 SQL 执行流程

下面开始从项目真实代码角度看。

### 1. Parser 阶段：SQL string -> AST

这一层做的事情是：

- 词法分析
- 语法分析
- 生成 `ast::TreeNode`

它解决的是“这句话写得像不像合法 SQL”。

它不关心数据库中是否有这张表，也不关心这条 SQL 以后到底怎么执行。

所以：

- **Parser 输出的是语法树**
- **不是系统可执行的查询对象**

### 2. Analyze 阶段：AST -> Query

入口在：

- `Analyze::do_analyze()`
- 文件：`src/analyze/analyze.cpp`

它做的事情很关键。

#### 对 `SELECT`

会做这些事：

- 读取表名 `query->tables`
- 检查表是否存在
- 处理投影列 `query->cols`
- 如果是 `select *`，自动展开为所有列
- 如果列没写表名，自动推断并补全
- 把 AST 的条件表达式转成内部 `Condition`
- 校验条件左右两侧类型
- 把常量值序列化为内部原始数据

#### 对 `UPDATE`

会：

- 检查表是否存在
- 处理 `where` 条件
- 处理 `set_clauses`
- 做类型兼容和字符串长度检查

#### 对 `DELETE`

会：

- 检查表存在
- 处理 `where` 条件

#### 对 `INSERT`

会：

- 检查表存在
- 检查 value 个数是否匹配
- 检查每一列类型和长度
- 转换成内部 `Value`

所以这个阶段的本质可以直接记成：

```text
AST -> Query
```

也就是：

- Parser 保证“像 SQL”
- Analyze 保证“在当前数据库里说得通”

### 3. Optimizer / Planner 阶段：Query -> Plan

入口在：

- `Optimizer::plan_query()`
- 文件：`src/optimizer/optimizer.h`

这层做的是总分发。

逻辑很直接：

- 如果是 `help/show/begin/commit/...`
  - 生成 `OtherPlan`
- 如果是 `set knob`
  - 生成 `SetKnobPlan`
- 否则
  - 交给 `planner_->do_planner(query, context)`

所以当前项目里的 `Optimizer`，其实更像：

- 一个总入口
- 一个简单的分类分发器
- 一个进入 `Planner` 的门面

---

## 八、Planner 是怎么生成计划树的

这部分是理解执行计划层的核心。

### 1. `Planner::do_planner()`

它按 AST 类型分流。

#### `CREATE TABLE / DROP TABLE / CREATE INDEX / DROP INDEX`

生成 `DDLPlan`。

#### `INSERT`

生成 `DMLPlan(T_Insert, ...)`。

#### `DELETE`

先判断扫描方式，再包装成 `DMLPlan(T_Delete, ...)`。

#### `UPDATE`

先判断扫描方式，再包装成 `DMLPlan(T_Update, ...)`。

#### `SELECT`

会走：

- `generate_select_plan()`
- 最后再包一层 `DMLPlan(T_select, projection, ...)`

这说明一个很重要的事实：

> 在当前项目里，真正需要数据访问策略的 SQL，最后都会先落到 `Plan` 上。

### 2. `SELECT` 的计划生成最完整

`generate_select_plan()` 的流程是：

```text
logical_optimization(query)
-> physical_optimization(query)
-> ProjectionPlan(...)
```

这里要有一个现实认识：

- 当前项目虽然有“逻辑优化”和“物理优化”的名字
- 但 `logical_optimization()` 现在基本还是轻量 / 留空
- 真正有内容的是：
  - `make_one_rel()`
  - `generate_sort_plan()`

所以这个项目已经有了优化器框架，但还不是完整的复杂 cost-based optimizer。

---

## 九、`make_one_rel()`：查询计划骨架是怎么搭起来的

这个函数是你必须真正吃透的。

### 第一步：先为每张表生成 `ScanPlan`

对 `query->tables` 中的每张表：

- 从 `query->conds` 中取出能在该表上解决的条件
- 调 `get_index_cols()` 判断是否有可用索引
- 如果没有索引
  - 生成 `ScanPlan(T_SeqScan, ...)`
- 如果有索引
  - 生成 `ScanPlan(T_IndexScan, ...)`

这一步的意义非常大：

> Planner 会尽量把单表条件下推到扫描节点。

也就是说：

- 条件不是都等到 join 完以后再统一过滤
- 能在 scan 层处理的，尽量先在 scan 层处理

### 第二步：如果是多表，再构造 `JoinPlan`

如果 `tables.size() > 1`，它就会用剩余条件继续拼 join 树。

当前项目里的 join 构造逻辑比较直接：

- 先找一个连接条件构造第一层 join
- 然后继续把剩余表挂到 join 树上
- 必要时用 `push_conds()` 把条件下推到已有 join 节点

所以 join 构造思路可以记成：

- scan 先作为叶子
- join 再把这些叶子连成树

### 第三步：如果有 `ORDER BY`

再由 `generate_sort_plan()` 在上面套一层 `SortPlan`。

### 第四步：最后再套一层 `ProjectionPlan`

只保留 `SELECT` 需要输出的列。

所以一个典型单表查询的 `Plan` 树大致长这样：

```text
DMLPlan(T_select)
  -> ProjectionPlan
       -> ScanPlan
```

如果有排序：

```text
DMLPlan(T_select)
  -> ProjectionPlan
       -> SortPlan
            -> ScanPlan
```

如果是多表：

```text
DMLPlan(T_select)
  -> ProjectionPlan
       -> SortPlan (optional)
            -> JoinPlan
                 -> ScanPlan
                 -> ScanPlan
```

---

## 十、索引选择是在计划层做的，不是在执行器里临时决定的

这一点和你前面研究复合索引的内容是严格对应的。

`Planner::get_index_cols()` 的职责是：

- 遍历表上所有索引
- 按索引定义顺序匹配条件
- 根据最左前缀规则，计算可用前缀
- 选择最优索引

所以：

- **Planner 决定“用哪个索引”**
- **`IndexScanExecutor` 决定“这个索引怎么扫”**

这是职责边界。

你前面看的 `IndexScanExecutor`，负责的是：

- 拆分 `index_conds_` 和 `filter_conds_`
- 构造扫描上下界
- 调用 `lower_bound / upper_bound`
- 回表过滤

所以整个索引链路其实是：

```text
Planner::get_index_cols
-> ScanPlan(T_IndexScan, index_col_names_)
-> Portal::convert_plan_executor
-> IndexScanExecutor
-> IxScan / B+Tree
```

把它放进全局里以后，你会发现 `IndexScanExecutor` 只是整个 SQL 执行链中的一个叶子节点，而不是“全局索引总控中心”。

---

## 十一、Portal 是执行计划层和执行器层之间的桥

这一层在当前项目里非常关键。

文件：

- `src/portal.h`

### 1. `Portal::start(plan, context)`

它做的事情是：

> 把 `Plan` 转成 `PortalStmt`

`PortalStmt` 里面主要有：

- `tag`
- `sel_cols`
- `root`
- `plan`

你可以把 `PortalStmt` 看成一份“准备执行的任务封装”。

### 2. 它如何处理不同计划类型

#### `OtherPlan`

转成 `PORTAL_CMD_UTILITY`。

#### `DDLPlan`

转成 `PORTAL_MULTI_QUERY`。

#### `DMLPlan(T_select)`

它会：

- 取出里面的 `ProjectionPlan`
- 调 `convert_plan_executor()`
- 构造完整执行器树
- 返回 `PORTAL_ONE_SELECT`

#### `DMLPlan(T_Update)`

这里非常有意思。

它不是直接创建 `UpdateExecutor` 然后边扫边改，而是：

- 先把 `subplan_` 转成 scan executor
- 先扫描出所有符合条件的 `rid`
- 再创建 `UpdateExecutor(sm_manager_, tab_name, set_clauses, conds, rids, context)`

也就是说，当前项目里 `UPDATE` 的架构是：

```text
先找目标行 RID
-> 再批量更新这些 RID
```

#### `DMLPlan(T_Delete)`

也是同样思路：

- 先扫描出目标 `rid`
- 再创建 `DeleteExecutor`

#### `DMLPlan(T_Insert)`

则直接创建 `InsertExecutor`。

### 3. `Portal::convert_plan_executor()`

这个函数就是：

> `Plan` 树 -> `Executor` 树

映射关系很直接：

- `ProjectionPlan` -> `ProjectionExecutor`
- `ScanPlan(T_SeqScan)` -> `SeqScanExecutor`
- `ScanPlan(T_IndexScan)` -> `IndexScanExecutor`
- `JoinPlan` -> `NestedLoopJoinExecutor`
- `SortPlan` -> `SortExecutor`

所以：

- Planner 只负责造策略树
- Portal 负责把策略树翻译成真正可运行的执行器树

这也是为什么我一直强调：

> 在这个项目里，Portal 不是一个很薄的壳，它是计划层和执行层的关键桥梁。

---

## 十二、`QlManager` 才是真正“跑起来”的一层

文件：

- `src/execution/execution_manager.cpp`

它负责按 `PortalStmt` 的类型，走不同执行入口。

### 1. `select_from()`

对 `SELECT`，它会：

- 打印表头
- 用统一的迭代协议驱动执行器树

执行模型就是：

```text
beginTuple()
-> 判断 is_end()
-> Next()
-> nextTuple()
-> 循环
```

这一点非常重要，因为这说明整个查询执行层遵循的是典型迭代器模型。

### 2. `run_dml()`

对 DML：

```cpp
exec->Next();
```

也就是说：

- `InsertExecutor::Next()` 一次性完成插入
- `DeleteExecutor::Next()` 一次性完成删除
- `UpdateExecutor::Next()` 一次性完成更新

所以 DML 执行器更像“命令执行器”，而不是不断产出 tuple 的 iterator。

### 3. `run_mutli_query()`

负责 DDL：

- `create_table`
- `drop_table`
- `create_index`
- `drop_index`

### 4. `run_cmd_utility()`

负责：

- help
- show tables
- desc table
- show index
- begin / commit / abort / rollback
- set knob

所以你现在可以这样看：

- **Portal 决定任务怎么分类**
- **QlManager 负责按类别真的执行**

---

## 十三、按 SQL 类型分别看完整流程

下面把常见 SQL 再按类型串一次。

### 1. `SELECT` 的完整流程

```text
SELECT ...
-> parser 生成 SelectStmt AST
-> Analyze::do_analyze
   - 补全列名
   - 处理 where
   - 检查类型
   - 生成 Query
-> Optimizer::plan_query
-> Planner::do_planner
-> generate_select_plan
-> logical_optimization
-> physical_optimization
-> make_one_rel
   - 每张表生成 ScanPlan
   - 多表生成 JoinPlan
-> generate_sort_plan (如有 order by)
-> 外层包 ProjectionPlan
-> 再包一层 DMLPlan(T_select)
-> Portal::start
-> convert_plan_executor
   - ProjectionPlan -> ProjectionExecutor
   - ScanPlan -> SeqScanExecutor / IndexScanExecutor
   - JoinPlan -> NestedLoopJoinExecutor
-> Portal::run
-> QlManager::select_from
-> beginTuple / Next / nextTuple
-> 输出结果
```

结论：

- `SELECT` 是当前项目里最完整的“Plan 树 -> Executor 树”链路。

### 2. `DELETE` 的完整流程

```text
DELETE ...
-> Analyze 生成 Query
-> Planner 生成 ScanPlan
-> DMLPlan(T_Delete)
-> Portal::start
   -> 先把 subplan 转成 scan executor
   -> 扫出所有目标 rid
   -> 再构建 DeleteExecutor(rids)
-> Portal::run
-> QlManager::run_dml
-> DeleteExecutor::Next()
   -> 删除索引项
   -> 删除记录
```

结论：

- `DELETE` 不是 scan executor 直接删
- 而是先找 RID，再删 RID

### 3. `UPDATE` 的完整流程

```text
UPDATE ...
-> Analyze
-> Planner 生成 ScanPlan
-> DMLPlan(T_Update)
-> Portal::start
   -> 先扫描出 rid
   -> 再创建 UpdateExecutor
-> QlManager::run_dml
-> UpdateExecutor::Next()
   -> 删除旧索引
   -> 修改记录
   -> 写回记录
   -> 插入新索引
```

结论：

- `UPDATE` 也不是边扫边改
- 而是先定位目标 `rid`，再统一修改

### 4. `INSERT` 的完整流程

```text
INSERT ...
-> Analyze
-> DMLPlan(T_Insert)
-> Portal::start
   -> 直接构建 InsertExecutor
-> QlManager::run_dml
-> InsertExecutor::Next()
   -> 组装记录
   -> 插入表文件
   -> 插入所有相关索引
```

### 5. `DDL / Utility` 的流程

#### DDL

```text
CREATE TABLE / DROP INDEX ...
-> DDLPlan
-> PortalStmt(PORTAL_MULTI_QUERY)
-> QlManager::run_mutli_query
-> SmManager
```

#### Utility

```text
HELP / SHOW / BEGIN / COMMIT ...
-> OtherPlan / SetKnobPlan
-> PortalStmt(PORTAL_CMD_UTILITY)
-> QlManager::run_cmd_utility
```

这些通常不需要完整查询执行器树。

---

## 十四、把 `IndexScanExecutor` 放回全局里看

你前面深入看的 `IndexScanExecutor`，放到全局链路中，其实位置非常明确：

```text
Planner::get_index_cols
-> ScanPlan(T_IndexScan)
-> Portal::convert_plan_executor
-> IndexScanExecutor
-> IxScan / B+Tree
```

所以它：

- 不是 SQL 入口
- 不是全局执行引擎
- 不是索引选择器

它只是：

> 在 Planner 已经决定使用索引之后，执行器层里负责“如何扫这个索引”的一个叶子节点。

它上接：

- `ScanPlan`

它下接：

- `IxIndexHandle`
- `IxScan`
- `RmFileHandle`

所以你以后再看它的时候，就不会把它的职责想得过大。

---

## 十五、当前项目架构里最重要的四次转换

这是理解 SQL 执行流程时最值得记住的东西。

### 1. `AST -> Query`

这是语义对象转换。

### 2. `Query -> Plan`

这是策略对象转换。

### 3. `Plan -> Executor`

这是执行对象转换。

### 4. `PortalStmt -> QlManager -> 底层模块`

这是运行时调度。

你之所以会觉得“每条 SQL 的执行流程完全不明白”，往往不是因为某个函数太难，而是因为这四次转换混在一起看了。

正确的看法应该是：

- **Analyze 负责规范化**
- **Planner 负责决策化**
- **Portal 负责执行化**
- **QlManager 负责真正跑起来**

---

## 十六、当前项目执行计划层的几个架构特点

这部分我直接说现实情况。

### 1. 这是一套教学型、分层清晰但还不算完全成熟的计划框架

优点：

- `Query / Plan / Executor` 三层已经分清
- Portal 桥梁很明确
- 单表扫描、索引扫描、连接、排序、投影都有骨架

不足：

- `logical_optimization()` 还比较轻
- join 选择还不复杂
- 还不是完整 cost-based optimizer
- `SortMerge` 有 tag 和 knob，但执行器映射当前仍主要落到 `NestedLoopJoinExecutor`

所以你一定要有一个现实感：

- 框架已经搭好了
- 但不是所有预留能力都完全落地了

### 2. DML 采用“先找 RID，再修改”的策略

这点在当前项目里非常明显。

优点：

- 逻辑清晰
- 易于复用 scan executor

代价：

- 对大批量操作未必是最优方案

### 3. Planner 和 Executor 在索引问题上分工清晰

这点其实设计得是很好的：

- Planner 选索引
- Executor 负责怎么扫索引

### 4. Portal 在这个项目里很重

很多教材里会把 Portal 讲得很轻，但在当前项目里，Portal 承担的事情很多：

- 计划分类
- 计划转执行器
- DML 的 RID 预收集
- 执行入口分派

所以它绝对不是可有可无的一层。

---

## 十七、我建议你以后脑子里就记这一张总图

```text
1. SQL 文本进入系统
   -> parser 生成 AST

2. analyze 处理 AST
   -> 检查表/列/类型
   -> 补全列名
   -> 生成 Query

3. optimizer/planner 处理 Query
   -> utility 直接生成 OtherPlan / SetKnobPlan
   -> DDL 生成 DDLPlan
   -> DML/SELECT 生成 Scan/Join/Sort/Projection 组成的 Plan 树
   -> 最外层包装成 DMLPlan

4. portal 处理 Plan
   -> 把 Plan 分类成 PortalStmt
   -> 把查询型 Plan 转成 Executor 树
   -> 对 update/delete 先扫描出 rid，再创建真正修改执行器

5. ql_manager 执行
   -> select: 迭代 executor tree 输出结果
   -> dml: 调具体执行器执行修改
   -> ddl/utility: 调 sm_manager / txn_manager

6. 底层模块完成真实数据访问
   -> record file
   -> index(B+ tree)
   -> lock/transaction
   -> log/buffer/disk
```

这张图如果你真的记住了，以后再看任何函数都不容易迷路。

---

## 十八、建议的学习顺序

如果你接下来真想把执行计划层吃透，我建议按下面顺序看。

### 第一阶段：先看对象流转

按这个顺序：

- `rmdb.cpp`
- `analyze.h/.cpp`
- `optimizer.h`
- `plan.h`
- `planner.cpp`
- `portal.h`
- `execution_manager.cpp`

这个阶段目标不是细抠每一行，而是看懂：

```text
AST -> Query -> Plan -> PortalStmt -> Executor
```

### 第二阶段：再看 Plan 树怎么长

重点看：

- `ScanPlan`
- `JoinPlan`
- `SortPlan`
- `ProjectionPlan`
- `DMLPlan`

目标是：

- 看到一条 SQL，你脑子里能画出它的 `Plan` 树

### 第三阶段：最后看 Executor 树怎么跑

重点看：

- `executor_abstract.h`
- `executor_seq_scan.h`
- `executor_index_scan.h`
- `executor_nestedloop_join.h`
- `executor_projection.h`
- `execution_manager.cpp`

目标是：

- 看到一棵执行器树，你能说出 `beginTuple / Next / nextTuple` 怎么一步步流动

---

## 十九、最后给一句结论版

如果你现在只想记一句话，那就记这个：

> 在当前 RMDB 项目里，执行计划层的本质，就是把 Analyze 产出的 `Query`，变成可被 Portal 转译、可被 Executor 实际运行的 `Plan` 树。

再展开一点就是：

- **Analyze** 保证 SQL 语义合法
- **Planner** 决定执行策略
- **Portal** 把策略翻译成算子树
- **QlManager** 真正驱动算子树执行
- **Storage / Index / Txn / Log** 提供底层能力

如果你把这几层关系真的理顺了，后面再看单个函数，比如：

- `Planner::get_index_cols()`
- `Portal::convert_plan_executor()`
- `QlManager::select_from()`
- `IndexScanExecutor::build_scan_bounds()`

你都会知道它到底处在整条链路的哪一个位置，而不会再觉得“到处都像入口，到处都像核心”。
