# B+树索引层实现文档

> 更新时间：2025-04-14

---

## 一、整体架构

```
IxManager（索引文件管理）
    ├── create_index / destroy_index    创建/销毁索引文件
    ├── open_index / close_index        打开/关闭索引（返回 IxIndexHandle）
    └── exists / get_index_name         判断索引是否存在、生成索引文件名

IxIndexHandle（B+树操作）
    ├── insert_entry    插入键值对（含自动分裂）
    ├── delete_entry    删除键值对（含自动合并/重分布）
    ├── get_value       点查询（通过 key 找 Rid）
    ├── lower_bound     找第一个 >= key 的位置
    ├── upper_bound     找第一个 > key 的位置
    ├── leaf_begin      第一个叶子节点起始位置
    ├── leaf_end        最后一个叶子节点末尾位置
    └── 内部辅助函数
        ├── find_leaf_page          从根到叶的路由查找
        ├── split                   节点分裂
        ├── insert_into_parent      分裂后向父节点插入
        ├── coalesce_or_redistribute 删除后合并或重分布
        ├── coalesce / redistribute  合并 / 重分布具体逻辑
        ├── adjust_root             根节点调整
        ├── maintain_parent/child    维护父子节点键值一致性
        ├── fetch_node / create_node 获取/创建节点
        └── get_rid                 通过 Iid 获取 Rid

IxNodeHandle（B+树节点）
    ├── lower_bound / upper_bound   节点内二分查找
    ├── insert / remove             节点内插入/删除
    ├── insert_pairs / erase_pair   批量/单个键值对操作
    ├── internal_lookup             内部节点路由（找子节点）
    ├── leaf_lookup                 叶子节点精确查找
    └── find_child                  查找子节点在父节点中的位置

IxScan（索引扫描迭代器）
    ├── next()      前进到下一个位置（支持跨叶子节点）
    ├── is_end()    判断是否到达扫描终点
    ├── rid()       获取当前位置的 Rid
    └── iid()       获取当前位置的 Iid
```

---

## 二、已完成功能

| 模块 | 功能 | 状态 |
|------|------|------|
| **IxNodeHandle** | 节点内 lower_bound / upper_bound | ✅ |
| **IxNodeHandle** | 插入/删除键值对（insert_pairs, erase_pair） | ✅ |
| **IxNodeHandle** | 内部节点路由（internal_lookup） | ✅ |
| **IxNodeHandle** | 叶子节点精确查找（leaf_lookup） | ✅ |
| **IxIndexHandle** | 插入 + 自动分裂（insert_entry + split） | ✅ |
| **IxIndexHandle** | 删除 + 合并/重分布（delete_entry + coalesce/redistribute） | ✅ |
| **IxIndexHandle** | 点查询（get_value） | ✅ |
| **IxIndexHandle** | 范围查询（lower_bound + upper_bound） | ✅ |
| **IxIndexHandle** | 全表扫描（leaf_begin + leaf_end） | ✅ |
| **IxIndexHandle** | 根节点调整（adjust_root） | ✅ |
| **IxIndexHandle** | 父子节点一致性维护（maintain_parent / maintain_child） | ✅ |
| **IxScan** | 叶子节点迭代（next / is_end / rid） | ✅ |
| **IxManager** | 创建/销毁/打开/关闭索引文件 | ✅ |

---

## 三、单元测试

所有测试位于 `rmdb/src/unit_test.cpp`，运行方式：

```bash
cd rmdb/build
make -j4
./bin/unit_test --gtest_filter=IndexTest.*
```

| 测试名 | 测试内容 | 数据规模 | 状态 |
|--------|---------|---------|------|
| `IndexTest.BasicInsertAndSearch` | 顺序插入 → 逐个查找 → 范围扫描 [10,20) → 全表扫描 → 删除偶数 key → 删除后验证 → 删除后扫描 | 100 key | ✅ |
| `IndexTest.ReverseInsert` | 逆序插入 → 全表扫描验证有序性 | 200 key | ✅ |
| `IndexTest.RandomInsertDeleteSearch` | 随机插入/删除混合操作 → 逐个验证存在性 → 全表扫描验证有序和数量 | 500 轮 | ✅ |

---

## 四、已修复的问题

| 编号 | 严重性 | 问题 | 修复方案 |
|------|--------|------|---------|
| #1 | 🔴 高 | `get_rid` 在 unpin 之后才访问数据 | 先读数据再 unpin |
| #2 | 🔴 高 | `coalesce` 中 `std::swap(neighbor_node, node)` 只交换了局部指针，导致双重 unpin | 改为 `std::swap(*neighbor_node, *node)` 交换指向的对象 |
| #3 | 🔴 高 | 构造函数中 `read_page` 写入目标错误 + `buf` 内存泄漏 | 移除错误的 `read_page` 调用，添加 `delete[] buf` |
| #4 | 🟡 中 | 空树时 `lower_bound`/`upper_bound` 崩溃（`find_leaf_page` 返回 nullptr） | 添加 nullptr 检查，返回 `leaf_end()` |
| #5 | 🟡 中 | `IxScan::next()` 中 fetch 的页面未 unpin | 添加 `unpin_page` 调用 |
| #6 | 🟡 中 | `insert_entry` 中 unpin 后仍访问 `root->get_page_no()` | 先保存到局部变量再 unpin |

---

## 五、已知遗留问题

| 编号 | 严重性 | 问题 | 决策 |
|------|--------|------|------|
| #7 | 🟢 低 | `fetch_node`/`create_node` 每次 `new IxNodeHandle` 无对应 `delete`，存在系统性内存泄漏 | 暂不修复（影响面太大，需全局重构） |

---

## 六、后续可拓展方向

### 1. 并发控制

**现状**：所有操作单线程无锁。代码中已预留 `root_latch_`（互斥锁）和 `Transaction` 参数，但未使用。

**可拓展**：
- Latch Crabbing（蟹行加锁）：从根到叶逐层加锁，确认安全后释放上层锁
- 读写锁分离：查找用读锁，插入/删除用写锁
- `IxScan` 遍历时加页级读锁（代码中已有 TODO 标注）

### 2. 多列复合索引

**现状**：数据结构已支持（`col_types_` 和 `col_lens_` 为 vector），`ix_compare` 支持多列比较，但仅测试了单列 INT。

**可拓展**：添加 `(INT, STRING)` 等复合索引的单元测试和验证。

### 3. 更多数据类型

**现状**：`ix_compare` 支持 `TYPE_INT`、`TYPE_FLOAT`、`TYPE_STRING`，仅测试了 INT。

**可拓展**：添加 FLOAT 和 STRING 类型索引的单元测试。

### 4. 崩溃恢复 / WAL 集成

**现状**：索引操作无日志记录，崩溃后索引可能不一致。

**可拓展**：
- 在 `insert_entry` / `delete_entry` 中写 WAL 日志
- 实现 redo/undo 逻辑恢复索引一致性

### 5. 重复 key 处理（非唯一索引）

**现状**：假设 key 唯一，`leaf_lookup` 找到第一个即返回。

**可拓展**：
- 允许相同 key 不同 Rid
- `get_value` 返回多个 Rid
- `delete_entry` 按 key + Rid 精确删除

### 6. 内存管理优化

**现状**：`fetch_node` / `create_node` 返回裸指针，无自动释放。

**可拓展**：改为 `std::unique_ptr<IxNodeHandle>`，自动管理生命周期，彻底解决 Problem #7。

### 7. 与上层 SQL 引擎集成

索引层最终需被执行器（Executor）调用：

| SQL 操作 | 调用的索引接口 |
|----------|--------------|
| `INSERT INTO t VALUES (...)` | `insert_entry` |
| `DELETE FROM t WHERE col = val` | `delete_entry` |
| `SELECT * FROM t WHERE col = val` | `get_value` |
| `SELECT * FROM t WHERE col BETWEEN a AND b` | `lower_bound` + `upper_bound` + `IxScan` |

---

## 七、文件清单

| 文件路径 | 说明 |
|---------|------|
| `rmdb/src/index/ix_defs.h` | 索引相关常量、IxFileHdr、IxPageHdr、Iid 定义 |
| `rmdb/src/index/ix_index_handle.h` | IxNodeHandle、IxIndexHandle 类声明 |
| `rmdb/src/index/ix_index_handle.cpp` | B+树核心操作实现 |
| `rmdb/src/index/ix_scan.h` | IxScan 迭代器声明 |
| `rmdb/src/index/ix_scan.cpp` | IxScan 迭代器实现 |
| `rmdb/src/index/ix_manager.h` | IxManager 索引文件管理 |
| `rmdb/src/index/ix.h` | 索引层统一头文件 |
| `rmdb/src/index/CMakeLists.txt` | 索引库构建配置 |
| `rmdb/src/unit_test.cpp` | 包含 IndexTest 测试用例 |
