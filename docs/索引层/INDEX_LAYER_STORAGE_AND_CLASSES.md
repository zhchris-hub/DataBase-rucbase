# 索引层说明文档：存储结构、核心类与查找流程

## 1. 先建立一个总视角

在这个项目里，可以把索引层理解成一句话：

**一个索引就是一个单独的 `.idx` 文件，这个文件里的每一页都是 B+ 树的一个节点。**

也就是说：

- 一个索引 = 一个磁盘文件
- 文件里的每一页 = B+ 树中的一个节点页
- 节点页分为两类：
  - 叶子节点
  - 内部节点

因此，理解索引层，本质上就是理解三件事：

- 这个索引文件整体是怎么组织的
- 一个节点页内部到底存了什么
- 这些类分别负责管理文件、节点还是扫描过程

---

## 2. 索引文件在磁盘上的整体布局

从 `IxManager::create_index()` 可以看出，一个索引文件刚创建时的页面布局是固定的：

```text
Page 0 : IxFileHdr       索引文件头
Page 1 : Leaf Header     叶子链表的头结点/哨兵页
Page 2 : Root Node       初始根节点
Page 3+ : 后续分裂产生的新节点页
```

可以把整个索引文件画成这样：

```text
一个 .idx 文件
├── Page 0 : 文件头（整个索引的总说明书）
├── Page 1 : 叶子链表头（方便范围扫描）
├── Page 2 : 根节点（最开始也是叶子）
└── Page 3+ : 普通节点页（插入分裂后不断产生）
```

这里有两个层次一定要区分清楚：

- `IxFileHdr` 管的是**整个索引文件**
- `IxPageHdr` 管的是**单个节点页**

---

## 3. 整个索引文件的总说明书：`IxFileHdr`

定义位于 `ix_defs.h`：

```cpp
class IxFileHdr {
public: 
    page_id_t first_free_page_no_;
    int num_pages_;
    page_id_t root_page_;
    int col_num_;
    std::vector<ColType> col_types_;
    std::vector<int> col_lens_;
    int col_tot_len_;
    int btree_order_;
    int keys_size_;
    page_id_t first_leaf_;
    page_id_t last_leaf_;
    int tot_len_;
};
```

它记录的是这个索引文件的整体信息。

### 3.1 最重要的字段含义

- `root_page_`
  - 根节点在哪一页
  - 整棵树的查找都从这里开始

- `first_leaf_`
  - 第一个叶子节点页号
  - 用于顺序扫描的起点

- `last_leaf_`
  - 最后一个叶子节点页号
  - 用于得到扫描终点

- `num_pages_`
  - 当前整个索引文件一共有多少页

- `col_num_`
  - 该索引包含几列
  - 单列索引就是 1，联合索引可能是 2、3...

- `col_types_`
  - 每个索引列的类型
  - 例如 `TYPE_INT`、`TYPE_FLOAT`、`TYPE_STRING`

- `col_lens_`
  - 每个索引列的字节长度

- `col_tot_len_`
  - 一个完整 key 总共占用多少字节
  - 如果是联合索引，就是所有列长度之和

- `btree_order_`
  - 一个节点正常最多允许存放多少个键值对

- `keys_size_`
  - 节点页中 `keys` 那段区域的总字节数

### 3.2 你可以怎么记它

可以把 `IxFileHdr` 类比成 Record 层中的 `RmFileHdr`。

- `RmFileHdr` 负责描述“整个表文件”
- `IxFileHdr` 负责描述“整个索引文件”

所以它不是某个节点页的一部分，而是**第 0 页单独存放的全局配置**。

---

## 4. 单个节点页的页头：`IxPageHdr`

定义位于 `ix_defs.h`：

```cpp
class IxPageHdr {
public:
    page_id_t next_free_page_no;
    page_id_t parent;
    int num_key;
    bool is_leaf;
    page_id_t prev_leaf;
    page_id_t next_leaf;
};
```

这个类描述的是**一个节点页自己内部的管理信息**。

### 4.1 字段含义

- `parent`
  - 当前节点的父节点页号
  - 如果是根节点，通常父页号是 `INVALID_PAGE_ID`

- `num_key`
  - 当前节点实际存了多少个键值对
  - 可以理解成当前节点的“大小”

- `is_leaf`
  - 当前节点是否是叶子节点

- `prev_leaf`
  - 前驱叶子页号，仅在叶子节点中有意义

- `next_leaf`
  - 后继叶子页号，仅在叶子节点中有意义

- `next_free_page_no`
  - 本项目中基本未使用

### 4.2 它和 `IxFileHdr` 的区别

- `IxFileHdr` 是“整个索引文件”的头
- `IxPageHdr` 是“一个节点页”的头

所以：

- 第 0 页放的是 `IxFileHdr`
- 普通节点页的开头放的是 `IxPageHdr`

---

## 5. 一个索引页到底存了什么

这是整个索引层最关键的地方。

在 `IxNodeHandle` 的构造函数中：

```cpp
IxNodeHandle(const IxFileHdr *file_hdr_, Page *page_) : file_hdr(file_hdr_), page(page_) {
    page_hdr = reinterpret_cast<IxPageHdr *>(page->get_data());
    keys = page->get_data() + sizeof(IxPageHdr);
    rids = reinterpret_cast<Rid *>(keys + file_hdr->keys_size_);
}
```

这段代码已经把一个节点页的物理布局说清楚了：

```text
┌──────────────────────┬──────────────────────────┬──────────────────────────┐
│      IxPageHdr       │         keys 区域         │         rids 区域         │
└──────────────────────┴──────────────────────────┴──────────────────────────┘
^ page_hdr             ^ keys                     ^ rids
```

也就是说，一个节点页内部固定分成三段：

### 第一段：`IxPageHdr`

存页头信息：

- 父节点是谁
- 这是叶子还是内部节点
- 当前有多少个 key
- 前后叶子是谁

### 第二段：`keys`

连续存放若干个 key。

- 每个 key 的长度是 `file_hdr->col_tot_len_`
- 如果是单列 int 索引，那么一个 key 可能就是 4 字节
- 如果是联合索引，那么一个 key 是多列拼接后的定长二进制串

### 第三段：`rids`

连续存放若干个 `Rid`。

注意：这里的 `Rid` 在不同节点里，逻辑意义不同。

---

## 6. `key` 和 `rid` 到底是什么

这是最容易混的部分。

---

## 6.1 在叶子节点中

叶子节点中：

- `key` = 被索引列的值
- `rid` = 这条记录在表文件里的位置

### 例子

假设表中真实记录如下：

```text
Page 1 Slot 0 -> {id = 10, name = ...}
Page 1 Slot 1 -> {id = 20, name = ...}
Page 2 Slot 3 -> {id = 30, name = ...}
```

如果对 `id` 建索引，那么某个叶子节点可能存：

```text
keys: [10] [20] [30]
rids: [1,0] [1,1] [2,3]
```

表示：

- `key=10` 这条记录在表文件的 `(page=1, slot=0)`
- `key=20` 这条记录在表文件的 `(page=1, slot=1)`
- `key=30` 这条记录在表文件的 `(page=2, slot=3)`

所以叶子节点里存的是：

```text
(索引值 -> 表记录位置)
```

这正是索引的本质。

---

## 6.2 在内部节点中

内部节点里不能再把 `Rid` 理解成“表记录位置”了。

在内部节点中：

- `key` = 某个孩子子树中的最小 key
- `rid.page_no` = 对应孩子节点所在页号

换句话说，内部节点里保存的是：

```text
(孩子子树的最小 key, 孩子页号)
```

这和以下代码是吻合的：

```cpp
page_id_t value_at(int i) { return get_rid(i)->page_no; }
```

说明：

- 在内部节点中，`rids[i].page_no` 被拿来当作“第 i 个孩子节点的页号”

再看：

```cpp
int find_child(IxNodeHandle *child) {
    for (rid_idx = 0; rid_idx < page_hdr->num_key; rid_idx++) {
        if (get_rid(rid_idx)->page_no == child->get_page_no()) {
            break;
        }
    }
    return rid_idx;
}
```

它说明在父节点里，是通过 `rid.page_no` 查找孩子页号的。

再看：

```cpp
void maintain_parent(IxNodeHandle *node) {
    ...
    char *parent_key = parent->get_key(rank);
    char *child_first_key = curr->get_key(0);
    memcpy(parent_key, child_first_key, file_hdr_->col_tot_len_);
}
```

这说明：

- 父节点中的第 `rank` 个 key
- 对应的就是第 `rank` 个孩子子树中的第一个 key，也就是最小 key

所以最适合这份代码的理解方式是：

```text
内部节点中的每一项都是一个 pair：
(key[i], rid[i].page_no)
=
(第 i 个孩子子树的最小 key, 第 i 个孩子页号)
```

---

## 7. 内部节点为什么容易让人迷糊

因为很多教材会把内部节点画成：

```text
k 个 key + k+1 个 child pointer
```

而这份代码更适合从下面这个角度理解：

```text
[(child_min_key_0, child_page_0),
 (child_min_key_1, child_page_1),
 (child_min_key_2, child_page_2), ...]
```

也就是：

**父节点记录每棵子树的“最小 key”和“子树页号”。**

这样配合理解 `maintain_parent()` 和 `internal_lookup()` 会更顺。

---

## 8. 用一个具体例子讲内部节点

假设有三个叶子节点：

```text
Leaf P7  : [1, 2, 3]
Leaf P9  : [5, 6, 7]
Leaf P12 : [8, 9, 10]
```

它们各自的最小 key 分别是：

- P7 的最小 key 是 1
- P9 的最小 key 是 5
- P12 的最小 key 是 8

那么它们的父节点（内部节点）就可以理解为：

```text
keys: [1] [5] [8]
rids: [P7] [P9] [P12]
```

更准确地说：

```text
[(1, P7), (5, P9), (8, P12)]
```

它的含义是：

- 去 P7 那棵子树，能找到以 1 开始的那一段 key
- 去 P9 那棵子树，能找到以 5 开始的那一段 key
- 去 P12 那棵子树，能找到以 8 开始的那一段 key

---

## 9. 内部节点查找时到底怎么走

还是以上面的内部节点为例：

```text
[(1, P7), (5, P9), (8, P12)]
```

### 查找 `key = 6`

应该去哪一个孩子？

思路是：

- 找到最后一个 `<= 6` 的 key
- 这里最后一个 `<= 6` 的 key 是 `5`
- 所以走 `P9`

### 查找 `key = 9`

- 最后一个 `<= 9` 的 key 是 `8`
- 所以走 `P12`

### 查找 `key = 2`

- 最后一个 `<= 2` 的 key 是 `1`
- 所以走 `P7`

这就是内部节点的查找逻辑。

### 为什么代码里会用 `upper_bound`

因为：

- `upper_bound(target)` 找的是第一个 `> target` 的位置
- 它前一个位置，就是最后一个 `<= target` 的位置

这正好就是我们要走的孩子。

所以你可以把内部节点查找记成一句话：

```text
在内部节点中，找到最后一个 <= target 的 key，走它对应的孩子页号。
```

---

## 10. 叶子节点和内部节点的统一视角

物理上，二者完全一样：

```text
[IxPageHdr][keys 数组][rids 数组]
```

区别只在逻辑意义：

### 叶子节点

```text
(key, rid) = (索引值, 表记录位置)
```

### 内部节点

```text
(key, rid.page_no) = (孩子子树最小 key, 孩子页号)
```

这是整个索引层最重要的统一理解方式。

---

## 11. 核心类分别是什么

下面按职责讲每个类到底负责什么。

---

## 11.1 `IxFileHdr`

职责：**整个索引文件的总说明书**。

负责记录：

- 根页号
- 总页数
- key 的总长度
- 索引列类型
- 叶子链表的首尾
- B+树阶数

你可以把它类比成 Record 层的 `RmFileHdr`。

---

## 11.2 `IxPageHdr`

职责：**一个节点页的页头信息**。

负责记录：

- 父节点是谁
- 是否叶子
- 当前节点有多少 key
- 前驱/后继叶子是谁

你可以把它类比成 Record 层的 `RmPageHdr`。

---

## 11.3 `IxNodeHandle`

职责：**对单个索引节点页的封装与操作接口**。

它的成员如下：

```cpp
const IxFileHdr *file_hdr;
Page *page;
IxPageHdr *page_hdr;
char *keys;
Rid *rids;
```

### 每个成员是什么

- `file_hdr`
  - 指向整个索引文件头
  - 用来知道 key 多长、节点最大容量是多少等全局信息

- `page`
  - 缓冲池中的原始页对象

- `page_hdr`
  - 当前页头

- `keys`
  - 当前页中 key 区域的起始地址

- `rids`
  - 当前页中 rid 区域的起始地址

### 它提供的函数可以分成四类

#### 1. 元数据读取

- `get_size()`
- `set_size()`
- `get_max_size()`
- `get_min_size()`
- `is_leaf_page()`
- `is_root_page()`
- `get_parent_page_no()`
- `get_next_leaf()`
- `get_prev_leaf()`

#### 2. 访问某个槽位

- `get_key(i)`
- `get_rid(i)`
- `set_key(i, key)`
- `set_rid(i, rid)`
- `value_at(i)`

#### 3. 节点内查找

- `lower_bound()`
- `upper_bound()`
- `leaf_lookup()`
- `internal_lookup()`

#### 4. 节点内修改

- `insert_pairs()`
- `insert()`
- `erase_pair()`
- `remove()`

### 一句话总结

`IxNodeHandle` 不是整棵树，它只是：

**“把一个 Page 解释成一个 B+ 树节点，并提供节点级操作。”**

---

## 11.4 `IxIndexHandle`

职责：**管理整棵 B+ 树**。

它的成员如下：

```cpp
DiskManager *disk_manager_;
BufferPoolManager *buffer_pool_manager_;
int fd_;
IxFileHdr* file_hdr_;
std::mutex root_latch_;
```

### 每个成员是什么

- `disk_manager_`
  - 用于磁盘读写

- `buffer_pool_manager_`
  - 用于页的缓存、fetch、new、unpin

- `fd_`
  - 当前索引文件的文件描述符

- `file_hdr_`
  - 当前索引文件的文件头

- `root_latch_`
  - 并发控制用的根锁

### 它的方法按职责分组

#### 1. 查找相关

- `find_leaf_page()`
  - 从根节点一路走到目标叶子节点

- `get_value()`
  - 查找某个 key 对应的记录位置

- `lower_bound()`
- `upper_bound()`
  - 为扫描器或范围查询服务

#### 2. 插入相关

- `insert_entry()`
  - 插入一个新的索引项

- `split()`
  - 节点满了以后分裂

- `insert_into_parent()`
  - 分裂后把新节点信息插入父节点

#### 3. 删除相关

- `delete_entry()`
  - 删除索引项

- `coalesce_or_redistribute()`
  - 删除后判断是借还是合并

- `redistribute()`
  - 从兄弟借一个键值对

- `coalesce()`
  - 把两个节点合并

- `adjust_root()`
  - 处理根节点删除后的特殊情况

#### 4. 辅助函数

- `fetch_node()`
  - 取一个指定页号的节点

- `create_node()`
  - 创建一个新节点页

- `maintain_parent()`
  - 向上维护父节点中的最小 key

- `maintain_child()`
  - 更新孩子节点的父指针

- `erase_leaf()`
  - 删除叶子前维护叶子链表

### 一句话总结

`IxIndexHandle` 管的不是一个页，而是：

**整棵 B+ 树的查找、插入、删除与结构维护。**

---

## 11.5 `IxManager`

职责：**索引文件管理员**。

它负责：

- `create_index()`
- `open_index()`
- `close_index()`
- `destroy_index()`

所以它主要管的是**文件级生命周期**，不是树操作本身。

你可以把它类比成 Record 层中的 `RmManager`。

---

## 11.6 `IxScan`

职责：**沿着叶子链表扫描索引项**。

它相当于索引层的扫描器。

成员如下：

```cpp
const IxIndexHandle *ih_;
Iid iid_;
Iid end_;
BufferPoolManager *bpm_;
```

含义：

- `iid_`
  - 当前扫描到哪个索引项

- `end_`
  - 扫描终点

- `ih_`
  - 所属索引句柄

- `bpm_`
  - 扫描过程中取页和 unpin 页

它和 `RmScan` 的区别是：

- `RmScan` 逐页逐槽扫表文件
- `IxScan` 顺着叶子链表扫索引文件

---

## 11.7 `Iid`

定义如下：

```cpp
class Iid {
public:
    int page_no;
    int slot_no;
};
```

它和 `Rid` 很像，但不是一个东西。

### `Rid` 表示什么

```text
Rid = 表记录的位置 = (page_no, slot_no)
```

### `Iid` 表示什么

```text
Iid = 索引项的位置 = (叶子页号, 该叶子中的槽号)
```

所以：

- `Rid` 指向表记录
- `Iid` 指向索引项

---

## 12. 从查询角度看，整个索引层怎么工作

假设执行：

```sql
select * from student where id = 6;
```

整个过程可以拆成三步。

### 第一步：在 B+ 树中找目标叶子

调用：

```cpp
IxIndexHandle::find_leaf_page(key)
```

流程是：

- 从根节点开始
- 如果当前是内部节点，就决定该往哪个孩子走
- 一直往下走
- 最终到达某个叶子节点

### 第二步：在叶子节点中找 `key`

调用：

```cpp
IxNodeHandle::leaf_lookup(key, &value)
```

如果找到了 `key`，就会得到一个 `Rid`：

```text
Rid = {page_no, slot_no}
```

这个 `Rid` 指向表文件中的那条真实记录。

### 第三步：拿着 `Rid` 去 Record 层取记录

然后就回到你熟悉的 Record 层了：

```cpp
rm_file_handle.get_record(rid, ...)
```

于是从表文件中拿到完整记录。

所以整个索引查找本质上是：

```text
key
→ 在 B+树里查到 Rid
→ 再去表文件里用 Rid 取出真实记录
```

---

## 13. 为什么这个实现会让初学者觉得难

因为这里有三层东西叠在一起：

- 磁盘文件布局
- 页面内存布局
- B+ 树逻辑结构

如果把三层混着看，就会非常容易乱。

正确阅读顺序建议如下：

### 第一层：先只看“物理存储”

先搞懂：

- `IxFileHdr`
- `IxPageHdr`
- `IxNodeHandle` 的 `page_hdr / keys / rids`

### 第二层：再看“逻辑语义”

搞懂：

- 叶子节点：`(key -> Rid)`
- 内部节点：`(child_min_key -> child_page_no)`

### 第三层：最后看“树操作”

再去看：

- `find_leaf_page()`
- `insert_entry()`
- `split()`
- `insert_into_parent()`
- `delete_entry()`
- `coalesce_or_redistribute()`

这样会顺很多。

---

## 14. 最后用一句话总总结

你可以把这个索引层永远记成下面这几句：

- 一个索引 = 一个独立文件
- 文件中的每一页 = 一个 B+ 树节点
- 每个节点页物理结构 = `[IxPageHdr][keys][rids]`
- 叶子节点中：`rid` 指向表记录
- 内部节点中：`rid.page_no` 指向孩子页
- 内部节点中的 `key` 表示“该孩子子树的最小 key”
- 查找时就是在内部节点中找到合适的孩子，一层一层走到叶子，再取出 `Rid`

这就是索引层最核心的存储与对象关系。
