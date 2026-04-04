# RMDB数据库架构与执行流程详解

## 目录
1. [项目整体架构](#一项目整体架构)
2. [SQL执行完整流程](#二sql执行完整流程)
3. [各层详细说明](#三各层详细说明)
4. [关键数据结构](#四关键数据结构)
5. [代码导航指南](#五代码导航指南)

---

## 一、项目整体架构

### 1.1 分层架构图

```
┌─────────────────────────────────────────────┐
│          应用层 (SQL语句)                    │
│     CREATE TABLE / INSERT / SELECT / UPDATE  │
└─────────────────┬───────────────────────────┘
                  │
┌─────────────────▼───────────────────────────┐
│          解析层 (Parser)                     │
│     词法分析 → 语法分析 → 生成AST            │
│     文件: src/parser/                        │
└─────────────────┬───────────────────────────┘
                  │
┌─────────────────▼───────────────────────────┐
│          优化层 (Optimizer/Planner)          │
│     生成执行计划 (Plan)                      │
│     文件: src/optimizer/planner.cpp          │
└─────────────────┬───────────────────────────┘
                  │
┌─────────────────▼───────────────────────────┐
│          门户层 (Portal)                     │
│     Plan → Executor 转换                     │
│     文件: src/portal.h                       │
└─────────────────┬───────────────────────────┘
                  │
┌─────────────────▼───────────────────────────┐
│          执行层 (Executor)  ← 主要修改这里   │
│     SeqScan / Insert / Update / Delete       │
│     文件: src/execution/executor_*.h         │
└─────────────────┬───────────────────────────┘
                  │
┌─────────────────▼───────────────────────────┐
│          系统层 (System Manager)             │
│     表管理 / 索引管理 / 元数据管理           │
│     文件: src/system/sm_manager.cpp          │
└─────────────────┬───────────────────────────┘
                  │
┌─────────────────▼───────────────────────────┐
│          记录层 (Record Manager)             │
│     记录的增删改查 / 表扫描                  │
│     文件: src/record/rm_*.cpp                │
└─────────────────┬───────────────────────────┘
                  │
┌─────────────────▼───────────────────────────┐
│          存储层 (Storage)  ← 需要先修复这里  │
│     磁盘管理 / 缓冲池管理                    │
│     文件: src/storage/disk_manager.cpp       │
└─────────────────────────────────────────────┘
```

### 1.2 目录结构说明

```
rmdb/src/
├── storage/              # 存储层 - 最底层
│   ├── disk_manager.cpp       # 磁盘文件读写
│   └── buffer_pool_manager.cpp # 内存缓冲池
│
├── record/               # 记录层 - 表记录管理
│   ├── rm_file_handle.cpp     # 表文件操作
│   └── rm_scan.cpp            # 表扫描迭代器
│
├── system/               # 系统层 - 元数据管理
│   └── sm_manager.cpp         # 表/索引创建删除
│
├── execution/            # 执行层 - SQL执行
│   ├── executor_seq_scan.h    # SELECT扫描
│   ├── executor_insert.h      # INSERT插入
│   ├── executor_update.h      # UPDATE更新
│   ├── executor_delete.h      # DELETE删除
│   └── execution_manager.cpp  # 执行管理器
│
├── transaction/          # 事务层 - 事务管理
│   └── transaction_manager.cpp
│
├── parser/               # 解析层 - SQL解析
│   ├── yacc.y                 # 语法规则
│   └── lex.l                  # 词法规则
│
├── optimizer/            # 优化层 - 查询优化
│   └── planner.cpp            # 生成执行计划
│
├── portal.h              # 门户层 - 连接优化器和执行器
└── common/               # 公共定义
    └── common.h               # 数据结构定义
```

---

## 二、SQL执行完整流程

### 2.1 SELECT语句执行流程

**用户输入**: `SELECT * FROM grade WHERE score > 90;`


**完整流程图**:
```
用户输入SQL
    ↓
[1] Parser解析 → 生成AST
    ↓
[2] Planner优化 → 生成Plan
    ↓
[3] Portal转换 → 创建Executor
    ↓
[4] Executor执行 → 调用底层
    ↓
[5] 返回结果
```

**详细步骤**:

#### 步骤1: 词法和语法分析
```
输入: SELECT * FROM grade WHERE score > 90;
     ↓
词法分析: [SELECT] [*] [FROM] [grade] [WHERE] [score] [>] [90]
     ↓
语法分析: 生成AST
     ↓
输出: SelectStmt {
    tables: ["grade"],
    cols: ["*"],
    conds: [Condition{lhs="score", op=">", rhs=90}]
}
```

#### 步骤2: 生成执行计划
```
输入: SelectStmt
     ↓
Planner分析:
  - 扫描表: grade
  - WHERE条件: score > 90
  - 检查索引: 是否有score列的索引?
     ↓
生成Plan: SeqScanPlan (顺序扫描)
```

#### 步骤3: Plan转Executor
```
Portal创建:
  SeqScanExecutor {
    table: "grade",
    conditions: [score > 90]
  }
```

#### 步骤4: 执行查询
```
ExecutionManager:
  for (executor->beginTuple(); 
       !executor->is_end(); 
       executor->nextTuple()) {
    record = executor->Next();
    打印记录;
  }
```

### 2.2 INSERT语句执行流程

**用户输入**: `INSERT INTO grade VALUES ('Calculus', 1, 88.5);`

**流程**:
```
Parser → InsertPlan → InsertExecutor
    ↓
InsertExecutor::Next():
  1. 构造记录
  2. 插入文件
  3. 更新索引
```

### 2.3 UPDATE语句执行流程

**用户输入**: `UPDATE grade SET score = 90 WHERE name = 'Calculus';`

**流程**:
```
Parser → UpdatePlan → Portal处理
    ↓
Portal:
  1. 先用SeqScan找满足条件的记录
  2. 收集所有rid
  3. 创建UpdateExecutor
    ↓
UpdateExecutor::Next():
  for (每个rid) {
    读取 → 修改 → 写回 → 更新索引
  }
```

---

## 三、各层详细说明

### 3.1 存储层

**DiskManager**: 文件和页面读写
**BufferPoolManager**: 内存缓存

### 3.2 记录层

**RmFileHandle**: 记录增删改查
**RmScan**: 表扫描迭代器

### 3.3 执行层

**Executor继承体系**:
- SeqScanExecutor: 顺序扫描
- InsertExecutor: 插入
- UpdateExecutor: 更新
- DeleteExecutor: 删除

---

## 四、关键数据结构

### Rid (Record ID)
```cpp
struct Rid {
    int page_no;   // 页号
    int slot_no;   // 槽位号
};
```

### Condition (WHERE条件)
```cpp
struct Condition {
    TabCol lhs_col;      // 左侧列
    CompOp op;           // 操作符
    bool is_rhs_val;     // 右侧是值还是列
    Value rhs_val;       // 右侧值
};
```

### ColMeta (列元数据)
```cpp
struct ColMeta {
    std::string name;    // 列名
    ColType type;        // 类型
    int len;             // 长度
    int offset;          // 偏移
};
```

---

## 五、代码导航指南

### 关键文件速查

| 功能 | 文件 |
|------|------|
| SELECT | executor_seq_scan.h |
| INSERT | executor_insert.h |
| UPDATE | executor_update.h |
| 表管理 | sm_manager.cpp |
| 磁盘I/O | disk_manager.cpp |
| 事务 | transaction_manager.cpp |

---

## 六、总结

**核心流程**: Parser → Planner → Portal → Executor → Storage

**题目二需要修改**:
1. DiskManager (6个函数)
2. TransactionManager (3个函数)
3. SeqScanExecutor (WHERE过滤)
4. UpdateExecutor (记录更新)

详细实现请参考:
- `RMDB核心概念与函数详解.md`
- `题目二实施指南.md`
