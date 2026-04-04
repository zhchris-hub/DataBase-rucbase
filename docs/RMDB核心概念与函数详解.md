# RMDB核心概念与函数详解 - 小白友好版

## 目录
1. [核心概念解释](#一核心概念解释)
2. [关键数据结构](#二关键数据结构)
3. [重要函数详解](#三重要函数详解)
4. [实战示例](#四实战示例)

---

## 一、核心概念解释

### 1.1 什么是Executor（执行器）？

**简单理解**: Executor就像是一个"工人"，负责执行具体的任务。

- **SeqScanExecutor**: 扫描工人，负责从表中找数据
- **InsertExecutor**: 插入工人，负责往表里加数据
- **UpdateExecutor**: 更新工人，负责修改表里的数据
- **DeleteExecutor**: 删除工人，负责删除表里的数据

**工作方式**: 
```
beginTuple()  → 准备开始工作
Next()        → 拿一条数据
nextTuple()   → 移动到下一条数据
is_end()      → 检查是否完成
```

### 1.2 什么是Rid（Record ID）？

**简单理解**: Rid就像是"门牌号"，告诉你一条记录在文件中的位置。

```cpp
struct Rid {
    int page_no;   // 在哪一页（类似楼层）
    int slot_no;   // 在页的哪个位置（类似房间号）
};
```

**例子**: Rid(3, 5) 表示第3页的第5个槽位

### 1.3 什么是RmFileHandle（表文件句柄）？

**简单理解**: 就像是一个"文件管理员"，提供操作表文件的接口。

**主要功能**:
- `get_record(rid)` - 根据门牌号读取记录
- `insert_record(data)` - 插入新记录
- `update_record(rid, data)` - 更新记录
- `delete_record(rid)` - 删除记录

### 1.4 什么是RmScan（表扫描器）？

**简单理解**: 就像是一个"指针"，指向表中的某条记录，可以移动。

```cpp
RmScan scan(fh);        // 创建扫描器
while (!scan.is_end()) { // 没到末尾
    Rid rid = scan.rid(); // 获取当前记录位置
    scan.next();          // 移动到下一条
}
```

### 1.5 什么是Condition（条件）？

**简单理解**: WHERE子句中的条件，比如 `score > 90`

```cpp
struct Condition {
    TabCol lhs_col;      // 左边的列（score）
    CompOp op;           // 操作符（>）
    bool is_rhs_val;     // 右边是值还是列
    Value rhs_val;       // 右边的值（90）
};
```

---

## 二、关键数据结构

### 2.1 ColMeta（列元数据）

**作用**: 描述表中一列的信息

```cpp
struct ColMeta {
    std::string name;    // 列名，如 "score"
    ColType type;        // 类型：TYPE_INT, TYPE_FLOAT, TYPE_STRING
    int len;             // 长度
    int offset;          // 在记录中的偏移位置
};
```

**例子**:
```
表: grade (name char(20), id int, score float)

ColMeta[0]: name="name",  type=TYPE_STRING, len=20, offset=0
ColMeta[1]: name="id",    type=TYPE_INT,    len=4,  offset=20
ColMeta[2]: name="score", type=TYPE_FLOAT,  len=4,  offset=24
```

### 2.2 RmRecord（记录）

**作用**: 表中的一行数据

```cpp
struct RmRecord {
    char* data;          // 实际数据
    int size;            // 数据大小
};
```

**内存布局**:
```
记录: ('Calculus', 2, 92.0)

data内存:
[0-19]:  'C' 'a' 'l' 'c' 'u' 'l' 'u' 's' '\0' ...  (name)
[20-23]: 2 (int)                                    (id)
[24-27]: 92.0 (float)                               (score)
```

### 2.3 Value（值）

**作用**: 表示一个具体的值

```cpp
struct Value {
    ColType type;        // 类型
    union {
        int int_val;     // 整数值
        float float_val; // 浮点值
    };
    std::string str_val; // 字符串值
    std::shared_ptr<RmRecord> raw; // 原始数据
};
```

---

## 三、重要函数详解

### 3.1 DiskManager 函数

#### open_file() - 打开文件

**作用**: 打开一个磁盘文件，返回文件描述符

```cpp
int DiskManager::open_file(const std::string &path) {
    // 1. 检查文件是否已经打开
    if (path2fd_.count(path)) {
        return path2fd_[path];  // 已打开，直接返回
    }
    
    // 2. 使用系统调用打开文件
    int fd = open(path.c_str(), O_RDWR);
    if (fd == -1) {
        throw FileNotOpenError(path);
    }
    
    // 3. 记录映射关系
    path2fd_[path] = fd;  // 路径 → 文件描述符
    fd2path_[fd] = path;  // 文件描述符 → 路径
    
    return fd;
}
```

**参数**:
- `path`: 文件路径，如 "database/grade.txt"

**返回值**: 文件描述符（一个整数，类似ID）

**为什么需要**: 数据库的表存储在磁盘文件中，需要打开才能读写

#### read_page() - 读取页面

**作用**: 从文件中读取一页数据到内存

```cpp
void DiskManager::read_page(int fd, page_id_t page_no, 
                            char *offset, int num_bytes) {
    // 1. 计算页面在文件中的位置
    off_t page_offset = page_no * PAGE_SIZE;
    
    // 2. 移动文件指针到该位置
    lseek(fd, page_offset, SEEK_SET);
    
    // 3. 读取数据
    ssize_t bytes_read = read(fd, offset, num_bytes);
    
    // 4. 检查是否读取成功
    if (bytes_read != num_bytes) {
        throw InternalError("read_page Error");
    }
}
```

**参数**:
- `fd`: 文件描述符
- `page_no`: 页号（第几页）
- `offset`: 读到哪里（内存地址）
- `num_bytes`: 读多少字节

**类比**: 就像从书（文件）的第page_no页读取内容

#### write_page() - 写入页面

**作用**: 将内存中的数据写入文件的某一页

```cpp
void DiskManager::write_page(int fd, page_id_t page_no,
                             const char *offset, int num_bytes) {
    // 1. 计算页面在文件中的位置
    off_t page_offset = page_no * PAGE_SIZE;
    
    // 2. 移动文件指针
    lseek(fd, page_offset, SEEK_SET);
    
    // 3. 写入数据
    ssize_t bytes_written = write(fd, offset, num_bytes);
    
    // 4. 检查是否写入成功
    if (bytes_written != num_bytes) {
        throw InternalError("write_page Error");
    }
}
```

### 3.2 TransactionManager 函数

#### begin() - 开始事务

**作用**: 创建一个新事务

```cpp
Transaction* TransactionManager::begin(Transaction* txn, 
                                       LogManager* log_manager) {
    if (txn == nullptr) {
        // 创建新事务
        txn_id_t new_txn_id = next_txn_id_++;  // 分配事务ID
        txn = new Transaction(new_txn_id);
        txn_map[new_txn_id] = txn;  // 记录到全局表
    }
    return txn;
}
```

**什么是事务**: 一组操作的集合，要么全部成功，要么全部失败

**例子**:
```sql
BEGIN;                    -- 开始事务
INSERT INTO grade ...;    -- 操作1
UPDATE grade ...;         -- 操作2
COMMIT;                   -- 提交事务
```

#### commit() - 提交事务

**作用**: 确认事务的所有操作

```cpp
void TransactionManager::commit(Transaction* txn, 
                                LogManager* log_manager) {
    if (txn != nullptr) {
        txn->set_state(TransactionState::COMMITTED);
        txn_map.erase(txn->get_transaction_id());
    }
}
```

#### abort() - 回滚事务

**作用**: 取消事务的所有操作

```cpp
void TransactionManager::abort(Transaction* txn,
                               LogManager *log_manager) {
    if (txn != nullptr) {
        txn->set_state(TransactionState::ABORTED);
        txn_map.erase(txn->get_transaction_id());
    }
}
```

### 3.3 Executor 函数

#### beginTuple() - 开始扫描

**作用**: 初始化扫描器，定位到第一条记录

```cpp
void SeqScanExecutor::beginTuple() {
    // 1. 创建扫描器
    scan_ = std::make_unique<RmScan>(fh_);
    
    // 2. 找到第一条满足条件的记录
    while (!scan_->is_end()) {
        rid_ = scan_->rid();
        if (eval_conds()) {  // 检查是否满足WHERE条件
            break;
        }
        scan_->next();
    }
}
```

**流程图**:
```
创建扫描器
    ↓
检查第1条记录 → 不满足条件 → 下一条
    ↓
检查第2条记录 → 满足条件 → 停止
```

#### nextTuple() - 移动到下一条

**作用**: 移动到下一条满足条件的记录

```cpp
void SeqScanExecutor::nextTuple() {
    if (scan_ && !scan_->is_end()) {
        scan_->next();  // 移动到下一条
        
        // 找到下一条满足条件的记录
        while (!scan_->is_end()) {
            rid_ = scan_->rid();
            if (eval_conds()) {
                break;
            }
            scan_->next();
        }
    }
}
```

#### Next() - 获取当前记录

**作用**: 返回当前记录的数据

```cpp
std::unique_ptr<RmRecord> SeqScanExecutor::Next() {
    if (!scan_ || scan_->is_end()) {
        return nullptr;  // 已经扫描完毕
    }
    return fh_->get_record(rid_, context_);
}
```

#### eval_conds() - 评估条件

**作用**: 检查当前记录是否满足WHERE条件

```cpp
bool SeqScanExecutor::eval_conds() {
    if (conds_.empty()) {
        return true;  // 没有条件，所有记录都满足
    }
    
    // 读取当前记录
    auto rec = fh_->get_record(rid_, context_);
    
    // 检查每个条件
    for (const auto& cond : conds_) {
        // 获取左侧列的值
        auto lhs_col = get_col(cols_, cond.lhs_col);
        char* lhs_data = rec->data + lhs_col->offset;
        
        // 获取右侧的值
        char* rhs_data;
        if (cond.is_rhs_val) {
            rhs_data = cond.rhs_val.raw->data;
        }
        
        // 比较
        int cmp = compare_values(lhs_data, rhs_data, 
                                lhs_col->type, lhs_col->len);
        
        // 判断是否满足
        bool satisfied = false;
        switch (cond.op) {
            case OP_EQ: satisfied = (cmp == 0); break;
            case OP_GT: satisfied = (cmp > 0); break;
            // ...
        }
        
        if (!satisfied) {
            return false;
        }
    }
    
    return true;
}
```

---

## 四、实战示例

### 4.1 SELECT执行过程详解

**SQL**: `SELECT * FROM grade WHERE score > 90;`

**步骤1: Portal创建Executor**
```cpp
// portal.h 中
auto scan = std::make_unique<SeqScanExecutor>(
    sm_manager_, 
    "grade",      // 表名
    conds,        // WHERE条件: score > 90
    context
);
```

**步骤2: 执行管理器调用Executor**
```cpp
// execution_manager.cpp 中
for (executor->beginTuple();     // 初始化
     !executor->is_end();        // 检查是否结束
     executor->nextTuple()) {    // 移动到下一条
    
    auto record = executor->Next();  // 获取当前记录
    // 打印记录...
}
```

**步骤3: SeqScanExecutor内部流程**
```
beginTuple():
  创建scan_
  检查记录1: ('Data Structure', 1, 90.5)
    → eval_conds(): 90.5 > 90? 是 → 停止
  
Next():
  返回记录1的数据
  
nextTuple():
  移动到记录2
  检查记录2: ('Data Structure', 2, 95.0)
    → eval_conds(): 95.0 > 90? 是 → 停止
  
Next():
  返回记录2的数据
  
nextTuple():
  移动到记录3
  检查记录3: ('Calculus', 2, 92.0)
    → eval_conds(): 92.0 > 90? 是 → 停止
    
... 继续直到扫描完所有记录
```

### 4.2 UPDATE执行过程详解

**SQL**: `UPDATE grade SET score = 90 WHERE name = 'Calculus';`

**步骤1: Portal先用SeqScan找到满足条件的记录**
```cpp
// portal.h 中
auto scan = std::make_unique<SeqScanExecutor>(...);
std::vector<Rid> rids;

for (scan->beginTuple(); !scan->is_end(); scan->nextTuple()) {
    rids.push_back(scan->rid());  // 收集所有满足条件的rid
}
// rids = [Rid(0,2), Rid(0,3)]  // 假设找到2条记录
```

**步骤2: 创建UpdateExecutor**
```cpp
auto update_exec = std::make_unique<UpdateExecutor>(
    sm_manager_,
    "grade",
    set_clauses,  // SET score = 90
    conds,        // WHERE name = 'Calculus'
    rids,         // 要更新的记录位置
    context
);
```

**步骤3: UpdateExecutor执行更新**
```cpp
update_exec->Next();  // 执行更新

// 内部流程:
for (const auto& rid : rids) {  // 遍历每个rid
    // 1. 读取记录
    auto rec = fh_->get_record(rid, context_);
    
    // 2. 修改score字段
    float new_score = 90.0;
    memcpy(rec->data + score_offset, &new_score, sizeof(float));
    
    // 3. 写回磁盘
    fh_->update_record(rid, rec->data, context_);
}
```

---

## 五、常见困惑解答

### Q1: 为什么有这么多层？

**答**: 分层是为了职责分离，每层只做自己的事：
- 存储层只管文件读写
- 记录层只管记录操作
- 执行层只管SQL执行
- 这样修改一层不会影响其他层

### Q2: Executor为什么要分beginTuple/Next/nextTuple？

**答**: 这是迭代器模式，好处是：
- 可以逐条处理，不用一次性加载所有数据
- 可以随时停止
- 可以和其他Executor组合（如JOIN）

### Q3: 为什么Portal要先收集rids再传给UpdateExecutor？

**答**: 这是为了避免"边扫描边修改"的问题：
- 如果边扫描边修改，可能会重复处理同一条记录
- 先收集所有rid，再统一更新，更安全

### Q4: 我只想实现SELECT，为什么还要修改DiskManager？

**答**: 因为SELECT需要读取表数据，而表数据存在磁盘文件中：
```
SELECT → Executor → RmFileHandle → DiskManager → 磁盘文件
```
如果DiskManager不能读文件，整个链条就断了

---

## 六、学习路径建议

### 第1天: 理解概念
- 阅读本文档
- 理解Executor、Rid、RmFileHandle等概念
- 画出SQL执行流程图

### 第2天: 阅读代码
- 看executor_insert.h（最简单的例子）
- 看portal.h中如何创建Executor
- 看execution_manager.cpp中如何调用Executor

### 第3天: 实现基础功能
- 实现DiskManager的6个函数
- 实现TransactionManager的3个函数
- 编译测试

### 第4天: 实现SELECT
- 实现SeqScanExecutor的beginTuple/nextTuple/Next
- 先不考虑WHERE条件
- 测试 SELECT * FROM table

### 第5天: 实现WHERE条件
- 实现eval_conds()函数
- 实现compare_values()函数
- 测试 SELECT * FROM table WHERE ...

### 第6天: 实现UPDATE
- 实现UpdateExecutor的Next()函数
- 测试 UPDATE table SET ... WHERE ...

---

## 七、调试技巧

### 技巧1: 添加打印语句

```cpp
void SeqScanExecutor::beginTuple() {
    std::cout << "=== beginTuple() called ===" << std::endl;
    scan_ = std::make_unique<RmScan>(fh_);
    std::cout << "Scan created" << std::endl;
    // ...
}
```

### 技巧2: 检查空指针

```cpp
if (scan_ == nullptr) {
    std::cout << "ERROR: scan_ is null!" << std::endl;
    return;
}
```

### 技巧3: 打印条件

```cpp
for (const auto& cond : conds_) {
    std::cout << "Condition: " << cond.lhs_col.col_name 
              << " op=" << cond.op << std::endl;
}
```

---

## 八、总结

记住这几个关键点：

1. **数据库是分层的**: 存储→记录→执行，从下往上
2. **Executor是工人**: 负责执行具体的SQL操作
3. **迭代器模式**: beginTuple → Next → nextTuple → Next → ...
4. **先修底层**: DiskManager和TransactionManager必须先实现
5. **理解流程**: 不要死记代码，理解SQL是怎么一步步执行的

**最重要的**: 不要被大量代码吓到，你只需要修改很少的几个函数！
