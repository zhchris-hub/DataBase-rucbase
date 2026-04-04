# RMDB 项目结构详解

## 一、RMDB 整体架构与核心处理流程

RMDB 是一款关系型数据库，系统核心包含查询解析、查询优化、查询执行、索引、事务、日志、存储七大模块，整体采用分层设计，底层模块为上层提供通用接口。

### 核心 SQL 处理流程

1. **客户端请求**：客户端通过 TCP 发送 SQL 语句
2. **语法解析**：parser（语法解析器）生成抽象语法树（AST）
3. **语义分析**：analyze（语义分析器）做语义检查（表/字段存在性验证），生成 Query 类（查询树）
4. **查询优化**：optimizer（查询优化器）调用 plan_query() 生成查询执行计划（Plan 类）
5. **执行计划**：portal 模块执行计划
   - **start 阶段**：初始化资源并转换为算子树
   - **run 阶段**：调用算子 Next() 接口执行
   - **drop 阶段**：释放资源
6. **交互模块**：执行过程中与事务管理器、锁管理器、存储模块、日志管理器交互，完成事务管理、并发控制、数据读写、日志记录

### 系统架构图

```
┌─────────────────────────────────────────────────────────┐
│                      客户端 (TCP)                        │
└────────────────────┬────────────────────────────────────┘
                     │ SQL 语句
┌────────────────────▼────────────────────────────────────┐
│                  Parser (语法解析)                       │
│                      生成 AST                            │
└────────────────────┬────────────────────────────────────┘
                     │
┌────────────────────▼────────────────────────────────────┐
│                 Analyze (语义分析)                       │
│                   生成 Query 树                          │
└────────────────────┬────────────────────────────────────┘
                     │
┌────────────────────▼────────────────────────────────────┐
│                Optimizer (查询优化)                      │
│                  生成执行计划 Plan                       │
└────────────────────┬────────────────────────────────────┘
                     │
┌────────────────────▼────────────────────────────────────┐
│                  Portal (执行引擎)                       │
│              start → run → drop                          │
└─────┬──────────┬──────────┬──────────┬─────────────────┘
      │          │          │          │
      ▼          ▼          ▼          ▼
┌─────────┐ ┌────────┐ ┌────────┐ ┌──────────┐
│ 事务管理 │ │ 锁管理 │ │ 存储层 │ │ 日志管理 │
└─────────┘ └────────┘ └────────┘ └──────────┘
```


## 二、核心模块设计与实现

### (一) 存储管理（Storage Management）

#### 1. 核心知识点
- 数据库存储模型
- 文件存储组织（堆/顺序/B+树/Hash 文件）
- 元数据存储
- 定长记录组织
- 缓冲区管理策略

#### 2. 代码目录对应
- `src/record`（记录存储）
- `src/replacer`（缓冲区替换）
- `src/storage`（文件存储）
- `src/system`（元数据存储）

这些是 RMDB 的底层核心模块。

#### 3. 核心设计

##### 数据库物理存储
- 每个数据库对应同名文件夹
- 包含 `<database>.meta`（元数据）和 `<database>.log`（日志）
- 表的记录存储在同名文件中
- 以 **4KB 固定大小的数据页（Page）** 为单位分页管理

##### 核心子模块

**文件存储（src/storage）**

核心为 Page、DiskManager、BufferPoolManager 三大类：

**Page（数据页）**
- 数据管理基本单位，含页头 + 数据区
- 区分记录页/索引页
- 仅 `data_` 字段在内存/磁盘交换
- 其余字段（脏页标记、pin 计数、读写锁）仅在内存中

**DiskManager（磁盘管理器）**
- 负责磁盘文件操作
- 通过哈希表维护文件路径与文件描述符（fd）的映射
- 提供页面读写接口

**BufferPoolManager（缓冲池管理器）**
- 管理内存缓冲池（由帧 frame 组成）
- 通过页表映射 Page 与 frame
- 结合 LRUReplacer 实现页面替换
- 脏页仅在替换时刷盘

**缓冲区管理（src/replacer）**

实现 LRU 页面置换算法：
- 通过 `LRUReplacer` 类维护可淘汰帧列表
- 保证缓冲池高效利用
- 支持 pin/unpin 操作控制页面是否可被替换

**记录存储（src/record）**

提供记录的增删改查接口：

核心类：
- `RmFileHandle`：管理记录文件
- `RmPageHandle`：封装数据页

关键设计：
- 通过 `Rid`（page_no + slot_no）唯一标识记录
- 采用 Bitmap 管理数据页的记录分配
- 支持定长记录的高效存储

**元数据存储（src/system）**

层级管理结构：
- `DbMeta`：数据库元数据
- `TabMeta`：表元数据
- `ColMeta`：字段元数据
- `IndexMeta`：索引元数据

元数据管理：
- 在 DDL 执行时写入 `.meta` 文件
- 数据库打开时加载到内存
- 提供统一的元数据访问接口


### (二) 索引（Index）

#### 1. 核心知识点
- 顺序索引
- B+树索引
- 哈希索引
- Bitmap 索引的结构与实现

#### 2. 代码目录对应
- `src/index`：核心实现 B+树索引，其余索引为扩展方向

#### 3. 核心设计

##### B+树物理存储
- 以文件形式存于磁盘
- 每个节点对应一个数据页
- 元组解析为 `<key, value>` 插入
  - key：索引列数据
  - value：记录 Rid

##### 核心数据结构

**IxFileHdr（文件头）**
- 管理 B+树文件元数据
- 记录根节点页号
- 记录叶子节点页号
- 记录节点最大键值对数等

**IxPageHdr（页面头）**
- 管理 B+树节点（页面）元数据
- 记录父节点
- 记录键值对数量
- 标识是否为叶子节点
- 维护叶子节点前后指针（用于范围查询）

**操作类**
- `IxNodeHandle`：节点操作
- `IxIndexHandle`：B+树操作（插入、删除、查找）
- `IxManager`：索引创建/删除/加载
- `IxScan`：叶子节点遍历（范围查询）

##### B+树特性
- 所有数据存储在叶子节点
- 叶子节点通过指针连接，支持高效范围查询
- 内部节点只存储键值，用于导航
- 树的高度较低，减少磁盘 I/O


### (三) 并发控制（Concurrency Control）

#### 1. 核心知识点
- 两阶段封锁协议（2PL）
- 死锁预防
- 严格 2PL
- 级联回滚

#### 2. 代码目录对应
- `src/transaction`：含事务管理器和锁管理器
- `src/transaction/concurrency`：并发控制算法

#### 3. 核心设计

##### 事务管理

**Transaction 类**
维护事务上下文：
- 事务 ID
- 事务状态（GROWING/SHRINKING/COMMITTED/ABORTED）
- 隔离级别
- 写集合（用于回滚）
- 锁集合（持有的锁）

**TransactionManager 类**
提供核心方法：
- `begin()`：开始事务
- `commit()`：提交事务
- `abort()`：终止事务
- 维护全局事务表

##### 锁管理

**LockManager 类**

支持的锁类型：
- **行级锁**：
  - 共享锁（S锁）：读锁
  - 排他锁（X锁）：写锁
- **表级锁**：
  - 意向共享锁（IS锁）
  - 意向排他锁（IX锁）

核心功能：
- 通过 `LockDataId` 唯一标识加锁对象
- 维护全局锁表（锁请求队列）
- 实现 2PL 协议保证事务并发正确性

**锁兼容矩阵**
```
请求锁 \ 持有锁    S    X    IS   IX
      S          ✓    ✗    ✓    ✗
      X          ✗    ✗    ✗    ✗
      IS         ✓    ✗    ✓    ✓
      IX         ✗    ✗    ✓    ✓
```

##### 两阶段封锁协议（2PL）

**增长阶段（Growing Phase）**
- 事务可以获取锁
- 不能释放锁

**收缩阶段（Shrinking Phase）**
- 事务可以释放锁
- 不能获取新锁

**严格 2PL**
- 所有排他锁在事务提交/回滚时才释放
- 避免级联回滚

##### 死锁处理

**死锁检测**
- 构建等待图（Wait-for Graph）
- 检测图中是否存在环
- 选择代价最小的事务回滚

**死锁预防**
- 等待-死亡（Wait-Die）：老事务等待，新事务回滚
- 伤害-等待（Wound-Wait）：老事务抢占，新事务等待


### (四) 故障恢复（Failure Recovery）

#### 1. 核心知识点
- REDO/UNDO 日志恢复算法
- ARIES 算法（LSN、日志结构、日志缓冲区）
- WAL（Write-Ahead Logging）协议
- 检查点机制

#### 2. 代码目录对应
- `src/recovery`：包含日志管理器和故障恢复管理器

#### 3. 核心设计

##### 日志记录

**LogRecord 基类**
- 不同操作对应不同子类：
  - `BeginLogRecord`：事务开始
  - `InsertLogRecord`：插入操作
  - `UpdateLogRecord`：更新操作
  - `DeleteLogRecord`：删除操作
  - `CommitLogRecord`：事务提交
  - `AbortLogRecord`：事务回滚

**日志记录核心信息**
- 操作类型
- LSN（Log Sequence Number）
- 事务 ID
- 前驱日志 LSN
- 操作相关数据（表名、记录 Rid、修改前后的值等）

##### 日志管理器（LogManager）

**核心功能**
- 维护日志缓冲区（LogBuffer）
- 提供日志添加/刷盘接口
- 通过全局 LSN 唯一标识日志
- 保证 WAL（预写日志）协议

**关键数据结构**
```cpp
class LogManager {
    std::string log_file_name_;      // 日志文件名
    LogBuffer log_buffer_;           // 日志缓冲区
    lsn_t global_lsn_;              // 全局 LSN
    lsn_t persist_lsn_;             // 已刷盘的最后一条日志 LSN
};
```

##### WAL 协议核心保证

**预写日志原则**
- 数据页刷盘前，其所有修改的日志必须已持久化
- 通过 `persist_lsn_`（已刷盘最后一条日志 LSN）和 `page_lsn_`（数据页最后写操作 LSN）保证
- 检查条件：`page_lsn_ <= persist_lsn_` 才能刷盘

**日志刷盘时机**
- 日志缓冲区满
- 事务提交时
- 数据页刷盘前
- 检查点创建时

##### 故障恢复管理器

**ARIES 算法三阶段**

1. **Analyze 阶段（分析阶段）**
   - 扫描日志，确定哪些事务需要 REDO
   - 确定哪些事务需要 UNDO
   - 构建活跃事务表（ATT）和脏页表（DPT）

2. **Redo 阶段（重做阶段）**
   - 从最早的脏页开始，重做所有已提交事务的操作
   - 保证持久性（Durability）
   - 幂等性：重复执行不影响结果

3. **Undo 阶段（撤销阶段）**
   - 回滚所有未提交的事务
   - 按照日志的逆序进行
   - 保证原子性（Atomicity）

**核心接口**
```cpp
class RecoveryManager {
    void analyze();     // 分析阶段
    void redo();        // 重做阶段
    void undo();        // 撤销阶段
};
```

##### 检查点机制

**静态检查点**
- 暂停所有事务
- 将所有脏页刷盘
- 写入检查点日志
- 恢复时从检查点开始

**动态检查点（Fuzzy Checkpoint）**
- 不暂停事务执行
- 记录活跃事务列表和脏页列表
- 提高系统可用性


### (五) 查询处理与执行（Query Processing and Execution）

#### 1. 核心知识点
- 词法/语法分析
- 查询优化技术
- 基本算子实现（扫描/连接）
- 查询执行模型（火山/物化/向量）

#### 2. 代码目录对应
- `src/analyze`：语义分析
- `src/optimizer`：查询优化
- `src/execution`：算子执行
- `src/system`：元数据交互

#### 3. 核心设计

##### 执行模型：火山执行模型（迭代器模型）

**核心思想**
- 每个操作对应一个算子（executor）
- 通过 `Next()` 接口逐行获取元组
- 算子之间通过迭代器接口组合
- 按需执行，降低内存占用

**算子基类**
```cpp
class AbstractExecutor {
public:
    virtual void Init() = 0;           // 初始化
    virtual bool Next(Record *rec) = 0; // 获取下一条记录
    virtual const std::vector<ColMeta> &cols() const = 0; // 输出列信息
};
```

##### 核心算子实现

**扫描算子**

1. **SeqScanExecutor（全表扫描）**
   - 顺序扫描表中所有记录
   - 支持谓词下推（过滤条件）
   - 适用场景：小表、无索引

2. **IndexScanExecutor（索引扫描）**
   - 利用索引快速定位记录
   - 支持等值查询和范围查询
   - 适用场景：有索引、选择性高的查询

**连接算子**

1. **NestedLoopJoinExecutor（嵌套循环连接）**
   - 外层循环遍历左表
   - 内层循环遍历右表
   - 时间复杂度：O(n × m)
   - 适用场景：小表连接

2. **IndexNestedLoopJoinExecutor（索引嵌套循环连接）**
   - 外层遍历左表
   - 内层使用索引查找右表
   - 时间复杂度：O(n × log m)
   - 适用场景：右表有索引

3. **HashJoinExecutor（哈希连接）**
   - 构建阶段：对小表建立哈希表
   - 探测阶段：遍历大表，在哈希表中查找
   - 时间复杂度：O(n + m)
   - 适用场景：等值连接、内存充足

**修改算子**

1. **InsertExecutor（插入）**
   - 插入记录到表
   - 更新相关索引
   - 记录日志

2. **UpdateExecutor（更新）**
   - 更新记录内容
   - 更新相关索引
   - 记录日志

3. **DeleteExecutor（删除）**
   - 删除记录
   - 更新相关索引
   - 记录日志

**聚合算子**

1. **AggregateExecutor（聚合）**
   - 支持 COUNT、SUM、AVG、MAX、MIN
   - 支持 GROUP BY 分组
   - 支持 HAVING 过滤

**排序算子**

1. **SortExecutor（排序）**
   - 支持 ORDER BY
   - 内存排序或外部排序
   - 支持多列排序

##### 查询处理流程

**完整流程**
```
SQL 语句
    ↓
Parser（语法解析）
    ↓
AST（抽象语法树）
    ↓
Analyze（语义分析）
    ↓
Query Tree（查询树）
    ↓
Optimizer（查询优化）
    ↓
Execution Plan（执行计划）
    ↓
Portal（执行引擎）
    ↓
Executor Tree（算子树）
    ↓
执行结果
```

**Portal 模块执行流程**

1. **Start 阶段**
   - 初始化资源
   - 将执行计划转换为算子树
   - 调用根算子的 `Init()` 方法

2. **Run 阶段**
   - 循环调用根算子的 `Next()` 方法
   - 获取并返回结果元组
   - 与事务管理器、锁管理器交互

3. **Drop 阶段**
   - 释放资源
   - 清理算子树
   - 释放锁

##### DDL 和事务语句执行

**DDL 语句**
- 在 Portal 的 Run 阶段执行
- 与 `SmManager`（元数据管理）交互
- 操作包括：
  - CREATE/DROP DATABASE
  - CREATE/DROP TABLE
  - CREATE/DROP INDEX

**事务控制语句**
- 与 `TransactionManager` 交互
- 操作包括：
  - BEGIN：开始事务
  - COMMIT：提交事务
  - ABORT/ROLLBACK：回滚事务


## 三、辅助模块设计

### (一) 语法解析（src/parser）

#### 核心功能
- 完成词法/语法分析
- 生成抽象语法树（AST）
- 所有 AST 节点继承 `TreeNode` 类
- 定义在 `ast.h` 中

#### AST 节点示例

**SELECT 语句的 AST 结构**
```
SelectStmt（根节点）
├── 投影列（SelectClause）
│   ├── ColRef（列引用）
│   └── AggExpr（聚合表达式）
├── FROM 从句（FromClause）
│   ├── TableRef（表引用）
│   └── JoinExpr（连接表达式）
├── WHERE 从句（WhereClause）
│   ├── BinaryExpr（二元表达式）
│   └── A_Expr（算术表达式）
├── GROUP BY 从句
└── ORDER BY 从句
```

#### 核心 AST 节点类型

**语句节点**
- `SelectStmt`：SELECT 语句
- `InsertStmt`：INSERT 语句
- `UpdateStmt`：UPDATE 语句
- `DeleteStmt`：DELETE 语句
- `CreateTableStmt`：CREATE TABLE 语句
- `DropTableStmt`：DROP TABLE 语句

**表达式节点**
- `ColRef`：列引用
- `A_Expr`：算术表达式
- `BinaryExpr`：二元表达式（比较、逻辑运算）
- `AggExpr`：聚合表达式（COUNT、SUM 等）
- `JoinExpr`：连接表达式

**词法分析工具**
- 使用 **Flex** 进行词法分析
- 定义在 `.l` 文件中
- 识别关键字、标识符、常量、运算符等

**语法分析工具**
- 使用 **Bison** 进行语法分析
- 定义在 `.y` 文件中
- 定义 SQL 语法规则

#### Flex & Bison 文件修改流程

1. 修改 `.l` 或 `.y` 文件
2. 重新编译生成解析器代码
3. 编译整个项目
4. 测试新的语法支持

### (二) 语义分析（src/analyze）

#### 核心功能
- 对 AST 进行语义检查
- 验证表/字段存在性
- 类型检查和类型推导
- 生成 Query 类（查询树）

#### 主要检查项
- 表是否存在
- 列是否存在
- 列名是否有歧义
- 数据类型是否匹配
- 聚合函数使用是否正确
- GROUP BY 语义是否正确

### (三) 查询优化（src/optimizer）

#### 核心功能
- 将 Query 树转换为执行计划
- 进行查询优化
- 选择最优的执行策略

#### 优化技术

**逻辑优化**
- 谓词下推（Predicate Pushdown）
- 投影下推（Projection Pushdown）
- 常量折叠（Constant Folding）
- 子查询优化

**物理优化**
- 连接顺序优化
- 访问路径选择（全表扫描 vs 索引扫描）
- 连接算法选择（嵌套循环 vs 哈希连接）

#### 核心方法
```cpp
class Optimizer {
public:
    std::shared_ptr<Plan> plan_query(Query *query);
    // 生成执行计划
};
```

### (四) 错误与异常处理

#### 异常体系
- 所有异常定义在 `errors.h` 中
- 继承父类 `RMDBError`
- 通过 `string` 参数传递异常信息

#### 常见异常类型
```cpp
class RMDBError : public std::exception {
    std::string msg_;
};

class FileNotFoundError : public RMDBError {};
class TableNotFoundError : public RMDBError {};
class ColumnNotFoundError : public RMDBError {};
class IndexNotFoundError : public RMDBError {};
class TransactionAbortError : public RMDBError {};
class InternalError : public RMDBError {};
```

#### 异常处理原则
- 统一异常处理规范
- 提供清晰的错误信息
- 在适当的层级捕获和处理异常
- 保证资源正确释放


## 四、核心设计特点

### 1. 分层解耦

**设计原则**
- 底层存储模块为上层所有模块提供通用数据读写接口
- 各模块之间通过定义清晰的接口交互
- 降低模块间耦合，提高可维护性

**分层结构**
```
┌─────────────────────────────────────┐
│   应用层（SQL 接口、客户端）         │
├─────────────────────────────────────┤
│   查询处理层（Parser、Optimizer）    │
├─────────────────────────────────────┤
│   执行层（Executor、Portal）         │
├─────────────────────────────────────┤
│   事务层（Transaction、Lock）        │
├─────────────────────────────────────┤
│   访问层（Index、Record）            │
├─────────────────────────────────────┤
│   存储层（Buffer Pool、Disk）        │
└─────────────────────────────────────┘
```

### 2. 基于页面的管理

**核心设计**
- 全系统以 **4KB 数据页** 为核心单位
- 实现内存/磁盘、记录/索引、缓冲池的统一管理
- 简化系统设计，提高效率

**页面类型**
- 记录页（Record Page）：存储表记录
- 索引页（Index Page）：存储 B+树节点
- 元数据页（Meta Page）：存储文件头信息

### 3. 遵循经典数据库协议

**核心协议实现**

1. **WAL（Write-Ahead Logging）预写日志**
   - 数据页刷盘前，日志必须先持久化
   - 保证故障恢复的正确性

2. **2PL（Two-Phase Locking）两阶段封锁**
   - 增长阶段：只获取锁，不释放锁
   - 收缩阶段：只释放锁，不获取锁
   - 保证事务的可串行化

3. **LRU（Least Recently Used）页面置换**
   - 替换最近最少使用的页面
   - 提高缓冲池命中率

4. **ARIES 故障恢复**
   - Analyze、Redo、Undo 三阶段
   - 保证事务的原子性和持久性

### 4. 火山执行模型

**核心特点**
- 查询执行采用迭代器模型
- 算子按需执行，降低内存占用
- 算子之间通过统一的 `Next()` 接口交互

**优势**
- 简化算子实现
- 支持流水线执行
- 易于扩展新算子

**执行示例**
```cpp
// 执行 SELECT * FROM t1 WHERE id > 10
auto scan = new SeqScanExecutor(t1, id > 10);
scan->Init();
Record rec;
while (scan->Next(&rec)) {
    // 处理记录
}
```

### 5. 元数据中心化管理

**设计原则**
- 通过 `src/system` 模块统一管理元数据
- 保证元数据的一致性和可维护性
- 提供统一的元数据访问接口

**元数据层级**
```
DbMeta（数据库）
└── TabMeta（表）
    ├── ColMeta（列）
    └── IndexMeta（索引）
```

**元数据持久化**
- 存储在 `.meta` 文件中
- DDL 执行时更新
- 数据库打开时加载到内存

### 6. 模块化与可扩展性

**模块化设计**
- 每个模块职责单一、边界清晰
- 模块间通过接口交互
- 便于独立开发和测试

**可扩展方向**
- 新增算子（如 Semi Join、Anti Join）
- 新增索引类型（如 Hash Index、Bitmap Index）
- 新增优化规则
- 新增隔离级别
- 新增日志类型


## 五、开发指南

### 1. 需要自主实现的功能

根据竞赛要求，以下功能需要参赛队伍自主实现：

#### 题目五：SQL 执行引擎
- 聚合函数（COUNT、SUM、AVG、MAX、MIN）
- GROUP BY 分组
- ORDER BY 排序
- 实现 `AggregateExecutor` 和 `SortExecutor`

#### 题目六：半连接（Semi Join）
- 实现 `SemiJoinExecutor`
- 支持 EXISTS 子查询
- 优化执行策略

#### 题目七：事务控制语句
- BEGIN TRANSACTION
- COMMIT
- ABORT/ROLLBACK
- 与 `TransactionManager` 集成

#### 题目八：多版本并发控制（MVCC）
- 实现版本链管理
- 实现可见性判断
- 实现快照隔离

#### 题目九：基于静态检查点的故障恢复
- 实现 ARIES 算法的三个阶段
- 实现检查点机制
- 实现日志回放和撤销

### 2. 开发流程建议

#### 阶段一：熟悉代码框架
1. 阅读项目文档，理解整体架构
2. 编译运行项目，测试基本功能
3. 阅读核心模块代码，理解接口设计
4. 运行单元测试，理解测试方法

#### 阶段二：实现基础功能
1. 从简单算子开始（如 SeqScan）
2. 实现聚合和排序算子
3. 测试基本 SQL 查询功能
4. 调试和优化性能

#### 阶段三：实现高级功能
1. 实现 MVCC 并发控制
2. 实现故障恢复机制
3. 实现半连接算子
4. 进行集成测试

#### 阶段四：性能优化
1. 分析性能瓶颈
2. 优化关键路径
3. 调整缓冲池大小
4. 优化索引使用

### 3. 调试技巧

#### 日志输出
```cpp
// 使用日志输出调试信息
LOG(INFO) << "Executing query: " << sql;
LOG(DEBUG) << "Page " << page_id << " is dirty";
LOG(ERROR) << "Transaction " << txn_id << " aborted";
```

#### 断点调试
- 使用 GDB 或 LLDB 进行断点调试
- 在关键函数设置断点
- 检查变量值和调用栈

#### 单元测试
```cpp
// 编写单元测试
TEST(BufferPoolManagerTest, FetchPage) {
    auto bpm = new BufferPoolManager(10);
    auto page = bpm->fetch_page(PageId{0, 0});
    ASSERT_NE(page, nullptr);
}
```

### 4. 性能优化建议

#### 缓冲池优化
- 增大缓冲池大小，减少磁盘 I/O
- 优化页面置换算法
- 预取相关页面

#### 索引优化
- 为常用查询列创建索引
- 使用复合索引
- 定期重建索引

#### 查询优化
- 谓词下推，减少数据传输
- 选择合适的连接算法
- 优化连接顺序

#### 并发优化
- 减小锁粒度
- 使用 MVCC 减少锁冲突
- 优化事务执行顺序

### 5. 常见问题与解决方案

#### 问题 1：编译错误
**原因**：缺少依赖库或编译器版本不兼容
**解决**：
- 检查 CMakeLists.txt 配置
- 安装所需依赖（flex、bison、readline）
- 使用推荐的编译器版本（gcc 7.5+）

#### 问题 2：段错误（Segmentation Fault）
**原因**：空指针访问、数组越界、内存泄漏
**解决**：
- 使用 GDB 定位错误位置
- 检查指针是否为空
- 使用 Valgrind 检测内存错误

#### 问题 3：死锁
**原因**：事务间循环等待锁
**解决**：
- 实现死锁检测算法
- 统一加锁顺序
- 设置锁超时机制

#### 问题 4：性能低下
**原因**：频繁磁盘 I/O、锁竞争、查询计划不优
**解决**：
- 增大缓冲池
- 创建合适的索引
- 优化查询计划
- 使用 MVCC 减少锁竞争

## 六、总结

RMDB 是一个功能完整、设计规范的教学型数据库管理系统，涵盖了数据库系统的核心模块和经典算法。通过本项目的学习和开发，可以深入理解：

- 数据库系统的整体架构和模块划分
- 存储管理、索引、并发控制、故障恢复等核心技术
- 查询处理和执行的完整流程
- 经典数据库协议和算法的实现

本文档为 RMDB 项目的核心开发指南，明确了各模块的设计规范、数据结构和接口要求，同时预留了部分需要自主实现的功能，具有较强的开发指导意义。

---

**文档版本**：v1.0  
**最后更新**：2026-03-07  
**适用竞赛**：2025年全国大学生计算机系统能力大赛 - 数据库管理系统设计赛
