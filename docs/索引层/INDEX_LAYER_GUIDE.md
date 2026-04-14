# B+树索引层 从零入门指南

## 一、别慌！你已经会了 80%

Record 层和 Index 层的**代码骨架完全一样**：

| 概念 | Record 层（你已会） | Index 层（要学的） |
|------|-------|-------|
| 文件头 | `RmFileHdr` | `IxFileHdr` |
| 页头 | `RmPageHdr` | `IxPageHdr` |
| 页面封装 | `RmPageHandle` | `IxNodeHandle` |
| 文件操作 | `RmFileHandle` | `IxIndexHandle` |
| 扫描器 | `RmScan` | `IxScan` |
| 文件管理 | `RmManager` | `IxManager` |
| 取页面 | `fetch_page_handle()` | `fetch_node()` ✅已提供 |
| 建页面 | `create_new_page_handle()` | `create_node()` ✅已提供 |
| Pin/Unpin | 完全相同的规则 | 完全相同的规则 |

**新增的东西只有一个：B+树算法**。下面逐步讲解。

---

## 二、B+树是什么？一句话版本

B+树就是一个**多层排序索引**：
- 你有一本600页的字典，想找"apple"
- 不用从第1页翻到第600页（全表扫描 = `RmScan`）
- 而是先看目录（内部节点），直接翻到"a"开头的那一章（叶子节点）
- 目录可以有多层（多层内部节点）

---

## 三、B+树的核心规则（5条，记住就够了）

```
规则1: 所有真实数据（key→rid）都存在叶子节点
规则2: 内部节点只存"路标"（key→child_page_no），用来导航
规则3: 叶子节点之间用双向链表串起来（prev_leaf ↔ next_leaf）
规则4: 每个节点最多存 btree_order 个键值对（满了就分裂）
规则5: 每个节点最少存 btree_order/2 个键值对（太少就合并或借）
```

---

## 四、节点长什么样？（和 RmPageHandle 对比）

### Record 层的页面布局（你已熟悉）：
```
┌──────────┬─────────┬──────────────────────┐
│ RmPageHdr│ Bitmap  │ Slots (records)      │
└──────────┴─────────┴──────────────────────┘
```

### Index 层的节点布局：
```
┌──────────┬──────────────────┬──────────────────┐
│IxPageHdr │ Keys             │ Rids             │
│          │ [key0][key1]...  │ [rid0][rid1]...  │
└──────────┴──────────────────┴──────────────────┘
 ^page_hdr  ^keys              ^rids
```

**没有 Bitmap！** 因为 B+树节点是紧凑存储的（keys[0..num_key-1]连续排列），不需要位图标记空位。

### IxPageHdr 各字段含义：
```cpp
class IxPageHdr {
    page_id_t next_free_page_no;  // 未使用
    page_id_t parent;             // 父节点页号（根节点为 INVALID_PAGE_ID）
    int num_key;                  // 当前节点已有的 key 数量
    bool is_leaf;                 // 是否叶子节点
    page_id_t prev_leaf;          // 前一个叶子（仅叶子有效）
    page_id_t next_leaf;          // 后一个叶子（仅叶子有效）
};
```

### IxNodeHandle 构造函数（对比 RmPageHandle）：
```cpp
// Record 层:
RmPageHandle(fhdr, page) {
    page_hdr = page->get_data() + OFFSET;
    bitmap   = page_hdr 之后;
    slots    = bitmap 之后;
}

// Index 层（完全一样的思路！）:
IxNodeHandle(file_hdr, page) {
    page_hdr = page->get_data();           // 第一段
    keys     = page_hdr 之后;               // 第二段
    rids     = keys + keys_size;            // 第三段
}
```

---

## 五、叶子节点 vs 内部节点

这是 B+树最关键的区别：

### 叶子节点（is_leaf = true）

存的是 **真实索引数据**：
```
keys:  [10]  [20]  [30]  [40]
rids:  [→R1] [→R2] [→R3] [→R4]
        ↑     ↑     ↑     ↑
     指向表中实际记录的位置 (page_no, slot_no)
```

- `keys[i]` = 被索引的列的值（比如学号 10, 20, 30, 40）
- `rids[i]` = 该记录在表文件中的位置 `Rid{page_no, slot_no}`
- `prev_leaf / next_leaf` = 叶子之间的双向链表

### 内部节点（is_leaf = false）

存的是 **路标 + 孩子指针**：
```
keys:  [20]       [40]
rids:  [→child0]  [→child1]  [→child2]
        ↑ page_no  ↑ page_no  ↑ page_no
```

- `keys[i]` = 路标值
- `rids[i].page_no` = 第 i 个孩子节点的页号
- **注意**: 内部节点的 rid 数量 = key 数量 + 0（本项目中 num_key 包含了这个关系）

**实际上本项目的内部节点**：
```
        keys:  [k0]  [k1]  ... [k_{n-1}]     (num_key 个)
        rids:  [r0]  [r1]  ... [r_{n-1}]     (num_key 个)
```
其中 `rids[i].page_no` 指向的子树包含所有 `key < keys[i+1]` 的记录。

查找 key=25 的过程：
```
        keys:  [20]  [40]
        rids:  [→P3] [→P5] 
        
    25 >= 20 且 25 < 40 → 走 rids[0] → 去 Page3 继续找
```

这就是 `internal_lookup()` 要做的事。

---

## 六、整棵 B+树长什么样？

假设 btree_order = 3（每个节点最多3个key），依次插入 [10, 20, 5, 15, 30, 25]:

```
                    ┌──────────┐
                    │ [15] [25]│  ← 内部节点 (root)
                    │ ↙   ↓  ↘│
                    └──────────┘
                   /     |      \
        ┌────────┐  ┌────────┐  ┌────────┐
        │[5][10] │↔│[15][20]│↔│[25][30]│  ← 叶子节点（双向链表串联）
        │→R1 →R2 │  │→R3 →R4 │  │→R5 →R6 │
        └────────┘  └────────┘  └────────┘
```

---

## 七、文件页面布局

```
Page 0:  IxFileHdr（文件头：root_page_, btree_order_, col_tot_len_ 等）
Page 1:  Leaf Header（哨兵节点，prev/next 指向第一个和最后一个叶子）
Page 2:  Root Node（初始时既是根也是叶子）
Page 3+: 后续分裂产生的新节点
```

---

## 八、IxFileHdr 关键字段（对比 RmFileHdr）

| IxFileHdr 字段 | 含义 | 对应 Record 层 |
|------|------|------|
| `root_page_` | B+树根节点页号 | 无（Record 没有树结构） |
| `btree_order_` | 每个节点最多的 key 数 | `num_records_per_page` |
| `col_tot_len_` | 索引列总长度 | `record_size` |
| `col_types_` | 索引列类型(int/float/string) | 无 |
| `first_leaf_` | 第一个叶子页号 | 无 |
| `last_leaf_` | 最后一个叶子页号 | 无 |
| `num_pages_` | 文件总页数 | `num_pages` |
| `keys_size_` | keys区域总大小 = (order+1)*col_len | `bitmap_size` |

---

## 九、要实现的 18 个函数（按依赖顺序分组）

### 第一组：节点内部操作（最基础，先写这些）

| 函数 | 难度 | 说明 |
|------|:---:|------|
| `lower_bound(target)` | ⭐ | 在节点中找第一个 >= target 的位置 |
| `upper_bound(target)` | ⭐ | 在节点中找第一个 > target 的位置 |
| `insert_pairs(pos, key, rid, n)` | ⭐⭐ | 在节点的 pos 位置插入 n 个键值对 |
| `erase_pair(pos)` | ⭐⭐ | 删除节点中 pos 位置的键值对 |
| `leaf_lookup(key, value)` | ⭐ | 在叶子中查找 key 对应的 rid |
| `internal_lookup(key)` | ⭐ | 在内部节点中查找应该走哪个孩子 |
| `insert(key, value)` | ⭐⭐ | 在节点中插入一个键值对 |
| `remove(key)` | ⭐ | 在节点中删除一个键值对 |

### 第二组：B+树查找

| 函数 | 难度 | 说明 |
|------|:---:|------|
| `find_leaf_page(key)` | ⭐⭐ | 从根节点出发，找到 key 所在的叶子 |
| `get_value(key, result)` | ⭐ | 查找 key 对应的 rid |
| `IxIndexHandle::lower_bound(key)` | ⭐ | 找到 key 的下界位置（Iid） |
| `IxIndexHandle::upper_bound(key)` | ⭐ | 找到 key 的上界位置（Iid） |

### 第三组：B+树插入

| 函数 | 难度 | 说明 |
|------|:---:|------|
| `insert_entry(key, value)` | ⭐⭐⭐ | 插入入口：找叶子→插入→可能分裂 |
| `split(node)` | ⭐⭐⭐ | 将一个满节点分裂为两个 |
| `insert_into_parent(old, key, new)` | ⭐⭐⭐ | 分裂后向父节点插入，可能递归 |

### 第四组：B+树删除（最难）

| 函数 | 难度 | 说明 |
|------|:---:|------|
| `delete_entry(key)` | ⭐⭐⭐ | 删除入口：找叶子→删除→可能合并 |
| `coalesce_or_redistribute(node)` | ⭐⭐⭐⭐ | 判断合并还是重分配 |
| `coalesce(neighbor, node, parent)` | ⭐⭐⭐⭐ | 合并两个节点 |
| `redistribute(neighbor, node, parent)` | ⭐⭐⭐ | 从兄弟借一个键值对 |
| `adjust_root(old_root)` | ⭐⭐ | 处理根节点特殊情况 |

---

## 十、关键辅助函数（已经实现，直接用）

| 函数 | 作用 |
|------|------|
| `fetch_node(page_no)` | 从缓冲池取节点（= fetch_page_handle） |
| `create_node()` | 创建新节点（= create_new_page_handle） |
| `maintain_child(node, idx)` | 更新第 idx 个孩子的父指针 |
| `maintain_parent(node)` | 向上更新父节点的 key |
| `erase_leaf(leaf)` | 删除叶子前更新链表指针 |
| `release_node_handle(node)` | 更新 num_pages |
| `ix_compare(a, b, types, lens)` | 比较两个 key 的大小 |
| `get_key(i)` / `get_rid(i)` | 获取第 i 个 key/rid |
| `set_key(i)` / `set_rid(i)` | 设置第 i 个 key/rid |
| `find_child(child)` | 在父节点中找到 child 的位置 |

---

## 十一、ix_compare 怎么用？

这是 Index 层的 "比较函数"，替代了 Record 层中不需要的比较操作：

```cpp
// 比较两个 key，返回值含义和 strcmp 一样：
//   < 0 : a < b
//   = 0 : a == b
//   > 0 : a > b
int result = ix_compare(key_a, key_b, file_hdr->col_types_, file_hdr->col_lens_);
```

支持 int、float、string 三种类型，支持多列联合索引。

---

## 十二、推荐实现顺序

```
Phase 1 (节点内操作，最简单):
  1. lower_bound()      ← 就是个循环遍历/二分查找
  2. upper_bound()      ← 和 lower_bound 几乎一样
  3. leaf_lookup()       ← 调用 lower_bound + 判断
  4. internal_lookup()   ← 调用 upper_bound + 取 rid
  5. insert_pairs()      ← 数组插入（memmove + memcpy）
  6. erase_pair()        ← 数组删除（memmove）
  7. insert()            ← 调用 lower_bound + insert_pair
  8. remove()            ← 调用 lower_bound + erase_pair

Phase 2 (B+树查找):
  9. find_leaf_page()    ← 从根往下走，用 internal_lookup
  10. get_value()        ← find_leaf + leaf_lookup
  11. IxIndexHandle::lower_bound()
  12. IxIndexHandle::upper_bound()

Phase 3 (B+树插入):
  13. insert_entry()     ← 核心插入流程
  14. split()            ← 节点分裂
  15. insert_into_parent() ← 递归向上插入

Phase 4 (B+树删除):
  16. delete_entry()     ← 核心删除流程
  17. adjust_root()      ← 根节点特殊处理
  18. redistribute()     ← 借键值对
  19. coalesce()         ← 合并节点
  20. coalesce_or_redistribute() ← 判断借还是合并
```
