# 索引层函数总览文档

## 1. 文档目标

这份文档的目标不是直接给出所有函数的实现代码，而是先建立一个完整的“函数地图”，帮助后续按照正确顺序学习和实现索引层。

阅读完这份文档之后，应该能回答下面几个问题：

- 索引层里有哪些核心类
- 每个类负责什么
- 每个函数属于查找、插入、删除还是辅助维护
- 每个函数的签名和返回类型是什么
- 每个函数返回的值到底表示什么
- 每个函数的输入输出是什么
- 每个函数会修改什么数据结构
- 哪些函数应该先学，哪些函数应该后学
- 哪些函数是基础函数，哪些函数依赖前面的函数

---

## 2. 索引层的核心类总览

索引层主要有下面几个类：

- `IxFileHdr`
  - 整个索引文件的全局元信息

- `IxPageHdr`
  - 单个节点页的页头信息

- `Iid`
  - 一个索引项在叶子页中的位置

- `IxNodeHandle`
  - 对单个 B+ 树节点页的封装

- `IxIndexHandle`
  - 对整棵 B+ 树的封装

- `IxManager`
  - 索引文件的创建、打开、关闭、删除

- `IxScan`
  - 索引扫描器，用于顺着叶子链表扫描范围

如果从“层级”来理解：

```text
IxManager      管文件生命周期
IxIndexHandle  管整棵树
IxNodeHandle   管单个节点
IxScan         管顺序扫描
```

---

## 3. 按功能给索引层函数分组

为了更容易学习，可以把函数分成 5 组。

### 第一组：节点内基础操作

这些函数只处理“一个节点内部”的事情，不涉及整棵树的结构变化。

- `IxNodeHandle::lower_bound`
- `IxNodeHandle::upper_bound`
- `IxNodeHandle::leaf_lookup`
- `IxNodeHandle::internal_lookup`
- `IxNodeHandle::insert_pairs`
- `IxNodeHandle::insert`
- `IxNodeHandle::erase_pair`
- `IxNodeHandle::remove`

这是最基础的一组，后面的整棵树查找、插入、删除都会依赖它们。

### 第二组：整棵树的查找

- `IxIndexHandle::find_leaf_page`
- `IxIndexHandle::get_value`
- `IxIndexHandle::lower_bound`
- `IxIndexHandle::upper_bound`
- `IxIndexHandle::leaf_begin`
- `IxIndexHandle::leaf_end`
- `IxIndexHandle::get_rid`

这组函数负责把“目标 key”转化为“叶子页位置”或者“真实 Rid”。

### 第三组：插入相关

- `IxIndexHandle::insert_entry`
- `IxIndexHandle::split`
- `IxIndexHandle::insert_into_parent`

这组函数负责把新的索引项插入 B+ 树，并在节点满了以后做分裂。

### 第四组：删除相关

- `IxIndexHandle::delete_entry`
- `IxIndexHandle::coalesce_or_redistribute`
- `IxIndexHandle::adjust_root`
- `IxIndexHandle::redistribute`
- `IxIndexHandle::coalesce`

这组函数负责删除索引项，并在节点过小以后做借用或合并。

### 第五组：文件与结构维护辅助函数

- `IxIndexHandle::fetch_node`
- `IxIndexHandle::create_node`
- `IxIndexHandle::maintain_parent`
- `IxIndexHandle::erase_leaf`
- `IxIndexHandle::release_node_handle`
- `IxIndexHandle::maintain_child`
- `IxManager::create_index`
- `IxManager::open_index`
- `IxManager::close_index`
- `IxManager::destroy_index`
- `IxScan::next`
- `IxScan::rid`

这组函数通常不是算法核心，但它们会被算法核心频繁调用。

### 函数签名、返回类型与返回值速查表

这一节专门解决一个非常实际的问题：

```text
这个函数到底返回什么？
返回的是页号、位置、布尔值，还是节点指针？
```

先记住几个常见返回类型：

- `int`
  - 通常表示槽位下标、节点大小，或者某个孩子在父节点中的位置

- `bool`
  - 通常表示“是否成功”“是否找到”“是否还需要继续向上处理”

- `page_id_t`
  - 表示页号，也就是某个节点所在的页面编号

- `Rid`
  - 表示表文件中的真实记录位置

- `Iid`
  - 表示索引项在叶子节点中的位置

- `IxNodeHandle *`
  - 表示一个节点句柄指针，返回的是“某个节点本身”

- `std::pair<IxNodeHandle *, bool>`
  - 第一个返回值是节点句柄，第二个返回值是状态位

- `std::unique_ptr<IxIndexHandle>`
  - 表示打开后的索引句柄对象所有权

- `void`
  - 表示这个函数不返回结果，只负责修改节点、树结构或文件状态

#### `IxNodeHandle` 相关函数

- `int lower_bound(const char *target) const`
  - 返回类型：`int`
  - 返回值含义：返回当前节点中第一个 `>= target` 的 key 下标；如果不存在这样的 key，则返回 `num_key`

- `int upper_bound(const char *target) const`
  - 返回类型：`int`
  - 返回值含义：返回当前节点中第一个 `> target` 的 key 下标；如果不存在这样的 key，则返回 `num_key`

- `void insert_pairs(int pos, const char *key, const Rid *rid, int n)`
  - 返回类型：`void`
  - 返回值含义：无返回值；作用是在节点内部插入 `n` 个连续 pair，并直接修改当前节点内容

- `page_id_t internal_lookup(const char *key)`
  - 返回类型：`page_id_t`
  - 返回值含义：返回内部节点中目标 `key` 应该继续向下访问的孩子页号

- `bool leaf_lookup(const char *key, Rid **value)`
  - 返回类型：`bool`
  - 返回值含义：`true` 表示在叶子节点中找到了该 key，`false` 表示未找到；若找到，则通过 `value` 输出对应的 `Rid *`

- `int insert(const char *key, const Rid &value)`
  - 返回类型：`int`
  - 返回值含义：返回插入完成后当前节点中的键值对数量

- `void insert_pair(int pos, const char *key, const Rid &rid)`
  - 返回类型：`void`
  - 返回值含义：无返回值；在指定位置插入 1 个键值对

- `void erase_pair(int pos)`
  - 返回类型：`void`
  - 返回值含义：无返回值；删除指定位置的 pair，并直接修改当前节点

- `int remove(const char *key)`
  - 返回类型：`int`
  - 返回值含义：返回删除完成后当前节点中的键值对数量

- `page_id_t remove_and_return_only_child()`
  - 返回类型：`page_id_t`
  - 返回值含义：在根内部节点只剩一个孩子时，删除最后一个 pair，并返回那个唯一孩子的页号

- `int find_child(IxNodeHandle *child)`
  - 返回类型：`int`
  - 返回值含义：返回参数 `child` 在当前父节点中的下标位置

#### `IxIndexHandle` 相关函数

- `IxIndexHandle(DiskManager *disk_manager, BufferPoolManager *buffer_pool_manager, int fd)`
  - 返回类型：无（构造函数）
  - 返回值含义：无；负责把一个索引文件装配成可操作的 B+ 树对象

- `bool get_value(const char *key, std::vector<Rid> *result, Transaction *transaction)`
  - 返回类型：`bool`
  - 返回值含义：`true` 表示找到了 key，`false` 表示未找到；若找到，会把对应 `Rid` 放入 `result`

- `std::pair<IxNodeHandle *, bool> find_leaf_page(const char *key, Operation operation, Transaction *transaction, bool find_first = false)`
  - 返回类型：`std::pair<IxNodeHandle *, bool>`
  - 返回值含义：
    - 第一个返回值：目标叶子节点的 `IxNodeHandle *`
    - 第二个返回值：是否持有根节点锁的状态标记

- `page_id_t insert_entry(const char *key, const Rid &value, Transaction *transaction)`
  - 返回类型：`page_id_t`
  - 返回值含义：返回插入完成后，目标键值对所在叶子节点的页号

- `IxNodeHandle *split(IxNodeHandle *node)`
  - 返回类型：`IxNodeHandle *`
  - 返回值含义：返回分裂后新生成的右兄弟节点句柄

- `void insert_into_parent(IxNodeHandle *old_node, const char *key, IxNodeHandle *new_node, Transaction *transaction)`
  - 返回类型：`void`
  - 返回值含义：无返回值；负责把分裂信息向父节点插入并可能递归向上维护

- `bool delete_entry(const char *key, Transaction *transaction)`
  - 返回类型：`bool`
  - 返回值含义：`true` 表示成功删除该 key，`false` 表示该 key 不存在或删除失败

- `bool coalesce_or_redistribute(IxNodeHandle *node, Transaction *transaction = nullptr, bool *root_is_latched = nullptr)`
  - 返回类型：`bool`
  - 返回值含义：返回删除调整后是否还需要继续向上层父节点传播处理

- `bool adjust_root(IxNodeHandle *old_root_node)`
  - 返回类型：`bool`
  - 返回值含义：返回根节点是否已经被成功调整；通常用于表示根删除后的特殊处理是否完成

- `void redistribute(IxNodeHandle *neighbor_node, IxNodeHandle *node, IxNodeHandle *parent, int index)`
  - 返回类型：`void`
  - 返回值含义：无返回值；负责从兄弟节点借一个 pair 给当前节点

- `bool coalesce(IxNodeHandle **neighbor_node, IxNodeHandle **node, IxNodeHandle **parent, int index, Transaction *transaction, bool *root_is_latched)`
  - 返回类型：`bool`
  - 返回值含义：返回合并完成后，父节点是否还需要继续向上处理

- `Iid lower_bound(const char *key)`
  - 返回类型：`Iid`
  - 返回值含义：返回整棵树中第一个 `>= key` 的索引项位置

- `Iid upper_bound(const char *key)`
  - 返回类型：`Iid`
  - 返回值含义：返回整棵树中第一个 `> key` 的索引项位置

- `Iid leaf_end() const`
  - 返回类型：`Iid`
  - 返回值含义：返回叶子扫描终点位置，也就是“最后一个有效索引项之后的位置”

- `Iid leaf_begin() const`
  - 返回类型：`Iid`
  - 返回值含义：返回第一个叶子节点的起始扫描位置

- `IxNodeHandle *fetch_node(int page_no) const`
  - 返回类型：`IxNodeHandle *`
  - 返回值含义：根据页号返回对应节点的句柄指针

- `IxNodeHandle *create_node()`
  - 返回类型：`IxNodeHandle *`
  - 返回值含义：返回新创建节点的句柄指针

- `void maintain_parent(IxNodeHandle *node)`
  - 返回类型：`void`
  - 返回值含义：无返回值；负责从当前节点开始向上修正父节点中的边界 key

- `void erase_leaf(IxNodeHandle *leaf)`
  - 返回类型：`void`
  - 返回值含义：无返回值；负责把叶子节点从叶子链表中摘除

- `void release_node_handle(IxNodeHandle &node)`
  - 返回类型：`void`
  - 返回值含义：无返回值；负责在删除节点后维护文件级状态

- `void maintain_child(IxNodeHandle *node, int child_idx)`
  - 返回类型：`void`
  - 返回值含义：无返回值；负责修正第 `child_idx` 个孩子节点的父指针

- `Rid get_rid(const Iid &iid) const`
  - 返回类型：`Rid`
  - 返回值含义：返回指定索引项位置对应的真实表记录位置

#### `IxManager` 相关函数

- `void create_index(const std::string &filename, const std::vector<ColMeta> &index_cols)`
  - 返回类型：`void`
  - 返回值含义：无返回值；负责创建索引文件并完成初始化

- `void destroy_index(const std::string &filename, const std::vector<ColMeta> &index_cols)`
  - 返回类型：`void`
  - 返回值含义：无返回值；负责删除索引文件

- `std::unique_ptr<IxIndexHandle> open_index(const std::string &filename, const std::vector<ColMeta> &index_cols)`
  - 返回类型：`std::unique_ptr<IxIndexHandle>`
  - 返回值含义：返回一个已经打开的索引句柄对象

- `void close_index(const IxIndexHandle *ih)`
  - 返回类型：`void`
  - 返回值含义：无返回值；负责把文件头和脏页刷回磁盘并关闭索引文件

#### `IxScan` 相关函数

- `IxScan(const IxIndexHandle *ih, const Iid &lower, const Iid &upper, BufferPoolManager *bpm)`
  - 返回类型：无（构造函数）
  - 返回值含义：无；负责初始化范围扫描器

- `void next()`
  - 返回类型：`void`
  - 返回值含义：无返回值；负责把当前扫描位置推进到下一个索引项

- `bool is_end() const`
  - 返回类型：`bool`
  - 返回值含义：`true` 表示当前扫描已经到达结束位置，`false` 表示还可以继续扫描

- `Rid rid() const`
  - 返回类型：`Rid`
  - 返回值含义：返回当前扫描位置对应的真实记录位置

- `const Iid &iid() const`
  - 返回类型：`const Iid &`
  - 返回值含义：返回当前扫描器内部维护的索引项位置引用

---

## 4. `IxNodeHandle` 中每个函数的作用

`IxNodeHandle` 只管一个节点内部的内容。

你可以把它理解为：

```text
给我一个 Page
我把它解释成一个 B+ 树节点
然后在这个节点里做查找、插入、删除、访问槽位
```

---

## 4.1 `lower_bound(const char *target)`

### 功能

在当前节点中查找**第一个大于等于 `target` 的 key 的位置**。

### 输入

- `target`：目标 key

### 输出

- 返回一个下标 `key_idx`
- 范围通常是 `[0, num_key]`

### 典型用途

- 叶子节点中判断某个 key 是否存在
- 找到插入位置
- 删除时找到目标 key 的位置

### 你应该怎么理解

这个函数本质上就是：

```text
在一个有序数组中找第一个 >= target 的位置
```

### 依赖关系

这是非常基础的函数，很多别的函数都会依赖它。

---

## 4.2 `upper_bound(const char *target)`

### 功能

在当前节点中查找**第一个大于 `target` 的 key 的位置**。

### 输入

- `target`：目标 key

### 输出

- 返回一个下标 `key_idx`

### 典型用途

- 内部节点决定应该走哪个孩子
- 范围查询上界定位

### 你应该怎么理解

它本质上是：

```text
在有序数组中找第一个 > target 的位置
```

### 和 `lower_bound` 的关系

- `lower_bound`：第一个 `>=`
- `upper_bound`：第一个 `>`

这两个函数是索引查找逻辑的基础。

---

## 4.3 `leaf_lookup(const char *key, Rid **value)`

### 功能

在**叶子节点**中查找目标 `key` 是否存在。

### 输入

- `key`：目标 key
- `value`：输出参数，用来返回该 key 对应的 Rid 指针

### 输出

- `true`：找到了
- `false`：没找到

### 它做的事情

- 在叶子节点中找到目标 key 所在位置
- 判断该位置的 key 是否真的等于目标 key
- 如果存在，则把对应的 `Rid` 返回给上层

### 依赖关系

通常依赖：

- `lower_bound`
- `get_rid`

### 你应该怎么理解

这是“叶子页里的精确查找”。

---

## 4.4 `internal_lookup(const char *key)`

### 功能

在**内部节点**中，根据目标 `key` 决定下一步应该走哪个孩子页。

### 输入

- `key`：目标 key

### 输出

- 返回孩子页号 `page_id_t`

### 它做的事情

- 在当前内部节点中判断目标 key 属于哪个子树范围
- 返回对应孩子页号

### 依赖关系

通常依赖：

- `upper_bound`
- `value_at`

### 你应该怎么理解

这是“内部节点做路由”的核心函数。

它不负责查到最终数据，它只负责：

```text
你下一步该走到哪个子节点
```

---

## 4.5 `insert_pairs(int pos, const char *key, const Rid *rid, int n)`

### 功能

在当前节点中，从 `pos` 位置开始插入 `n` 个连续的键值对。

### 输入

- `pos`：插入位置
- `key`：待插入 key 的起始地址
- `rid`：待插入 rid 的起始地址
- `n`：要插入多少组 pair

### 输出

- 无返回值，但会修改当前节点内容

### 它做的事情

- 把当前位置及后面的 key/rid 整体右移
- 在 `pos` 处插入新的 key/rid
- 更新 `num_key`

### 你应该怎么理解

这个函数本质上就是“有序数组中的插入”。

是节点内修改最关键的基础函数之一。

---

## 4.6 `insert(const char *key, const Rid &value)`

### 功能

在当前节点中插入一个键值对。

### 输入

- `key`：要插入的 key
- `value`：要插入的 Rid

### 输出

- 返回插入后的节点大小

### 它做的事情

- 找到插入位置
- 判断是否重复
- 若不重复，则插入这个 pair
- 返回插入后的元素个数

### 依赖关系

通常依赖：

- `lower_bound`
- `insert_pair` 或 `insert_pairs`

### 你应该怎么理解

这是“单个节点内部的单次插入封装”。

---

## 4.7 `erase_pair(int pos)`

### 功能

删除当前节点中第 `pos` 个键值对。

### 输入

- `pos`：待删除位置

### 输出

- 无返回值，但会修改当前节点内容

### 它做的事情

- 删除 `key[pos]`
- 删除 `rid[pos]`
- 将后面的内容整体左移
- 更新 `num_key`

### 你应该怎么理解

这是“节点内部数组删除”的基础操作。

---

## 4.8 `remove(const char *key)`

### 功能

在当前节点中删除指定 key 对应的键值对。

### 输入

- `key`：要删除的 key

### 输出

- 返回删除后的节点大小

### 它做的事情

- 找到目标 key 的位置
- 如果存在，则删除该 pair
- 返回删除后的大小

### 依赖关系

通常依赖：

- `lower_bound`
- `erase_pair`

### 你应该怎么理解

这是“单个节点内部的删除封装”。

---

## 5. `IxIndexHandle` 中每个函数的作用

`IxIndexHandle` 管的是整棵树，而不是单个页。

---

## 5.1 构造函数 `IxIndexHandle(...)`

### 功能

打开一个索引文件，并把文件头读到内存里。

### 它做的事情

- 读取第 0 页中的 `IxFileHdr`
- 反序列化得到 `file_hdr_`
- 初始化后续分配页号的状态

### 你应该怎么理解

这个构造函数相当于：

```text
把一个 .idx 文件“装配”成一个可操作的 B+树对象
```

---

## 5.2 `find_leaf_page(const char *key, Operation operation, Transaction *transaction, bool find_first = false)`

### 功能

从根节点出发，一层层往下走，找到目标 key 所在的叶子节点。

### 输入

- `key`：目标 key
- `operation`：当前是查找、插入还是删除
- `transaction`：事务上下文
- `find_first`：是否直接找最左叶子

### 输出

- 返回叶子节点句柄
- 以及一个布尔值，表示根节点是否被加锁

### 它做的事情

- 获取根节点
- 如果当前节点不是叶子，就不断调用 `internal_lookup`
- 一直向下直到叶子节点

### 依赖关系

通常依赖：

- `fetch_node`
- `IxNodeHandle::internal_lookup`

### 你应该怎么理解

这是“整棵树的导航入口”。

很多操作的第一步都是先找到叶子页。

---

## 5.3 `get_value(const char *key, std::vector<Rid> *result, Transaction *transaction)`

### 功能

查找目标 key 对应的 Rid。

### 输入

- `key`：目标 key
- `result`：输出结果容器
- `transaction`：事务上下文

### 输出

- 返回是否找到
- 找到的话，把对应 Rid 放入 `result`

### 它做的事情

- 调用 `find_leaf_page`
- 在叶子页中调用 `leaf_lookup`
- 把查到的 Rid 返回给上层

### 依赖关系

通常依赖：

- `find_leaf_page`
- `IxNodeHandle::leaf_lookup`

### 你应该怎么理解

这是索引层“精确查找”的主接口。

---

## 5.4 `split(IxNodeHandle *node)`

### 功能

把一个已满或过大的节点分裂成两个节点。

### 输入

- `node`：待分裂节点

### 输出

- 返回新分裂出来的右兄弟节点

### 它做的事情

- 新建一个节点
- 把原节点右半部分内容移动到新节点
- 更新两个节点的大小
- 如果是叶子节点，还要维护叶子链表
- 如果是内部节点，还要维护孩子的父指针

### 你应该怎么理解

这是插入流程中最核心的结构调整函数。

---

## 5.5 `insert_into_parent(IxNodeHandle *old_node, const char *key, IxNodeHandle *new_node, Transaction *transaction)`

### 功能

当一个节点分裂后，把“新节点的信息”插入到父节点中。

### 输入

- `old_node`：原节点
- `key`：要插入父节点的 key
- `new_node`：新分裂出的节点
- `transaction`：事务上下文

### 输出

- 无返回值，但可能递归修改树结构

### 它做的事情

- 如果 `old_node` 是根，则创建新根
- 否则找到父节点
- 把 `new_node` 对应的 pair 插入父节点
- 如果父节点也满了，则继续分裂并向上递归

### 依赖关系

通常依赖：

- `split`
- `create_node`
- `maintain_child`
- 节点内部的 `insert`

### 你应该怎么理解

这个函数是“分裂向上传播”的关键。

---

## 5.6 `insert_entry(const char *key, const Rid &value, Transaction *transaction)`

### 功能

向 B+ 树插入一个新的索引项。

### 输入

- `key`：新 key
- `value`：对应的 Rid
- `transaction`：事务上下文

### 输出

- 返回插入到的叶子页页号

### 它做的事情

- 找到应该插入的叶子页
- 在叶子页内插入这个 pair
- 如果叶子页过大，则做分裂
- 分裂后把新节点信息插入父节点
- 必要时一路向上分裂，甚至生成新根

### 依赖关系

通常依赖：

- `find_leaf_page`
- `IxNodeHandle::insert`
- `split`
- `insert_into_parent`

### 你应该怎么理解

这是“整棵树插入”的总入口。

---

## 5.7 `delete_entry(const char *key, Transaction *transaction)`

### 功能

从 B+ 树中删除一个索引项。

### 输入

- `key`：要删除的 key
- `transaction`：事务上下文

### 输出

- 返回是否删除成功

### 它做的事情

- 找到目标 key 所在叶子页
- 在叶子页中删除目标 pair
- 如果节点过小，则继续做借用或合并

### 依赖关系

通常依赖：

- `find_leaf_page`
- `IxNodeHandle::remove`
- `coalesce_or_redistribute`

### 你应该怎么理解

这是“整棵树删除”的总入口。

---

## 5.8 `coalesce_or_redistribute(IxNodeHandle *node, ...)`

### 功能

当某个节点删除后变得过小时，决定是“向兄弟借一个”还是“和兄弟合并”。

### 输入

- `node`：当前过小节点
- 事务和锁相关参数

### 输出

- 返回是否需要继续删除父节点中的相关项

### 它做的事情

- 判断当前节点是不是根
- 判断是否需要做结构调整
- 找兄弟节点
- 如果兄弟足够大，就做 `redistribute`
- 否则做 `coalesce`

### 你应该怎么理解

这是删除流程的总调度函数。

---

## 5.9 `adjust_root(IxNodeHandle *old_root_node)`

### 功能

处理根节点删除后的特殊情况。

### 典型场景

- 根节点是内部节点，删除后只剩一个孩子
- 根节点是叶子节点，删除后变空

### 它做的事情

- 如果根只剩一个孩子，就让那个孩子成为新根
- 如果根是空叶子，则更新根页号状态

### 你应该怎么理解

根节点允许比普通节点更特殊，所以需要专门处理。

---

## 5.10 `redistribute(IxNodeHandle *neighbor_node, IxNodeHandle *node, IxNodeHandle *parent, int index)`

### 功能

从兄弟节点借一个键值对给当前过小节点。

### 输入

- `neighbor_node`：兄弟节点
- `node`：当前节点
- `parent`：父节点
- `index`：当前节点在父节点中的位置

### 输出

- 无返回值，但会修改两个兄弟节点和父节点

### 它做的事情

- 判断兄弟在左边还是右边
- 从兄弟节点移动一个 pair 到当前节点
- 更新父节点中的 key
- 如果是内部节点，还要维护孩子父指针

### 你应该怎么理解

这是“借”的具体执行函数。

---

## 5.11 `coalesce(IxNodeHandle **neighbor_node, IxNodeHandle **node, IxNodeHandle **parent, int index, ...)`

### 功能

把两个兄弟节点合并成一个节点。

### 输入

- 左右兄弟节点
- 父节点
- 当前节点在父节点中的位置

### 输出

- 返回父节点是否还需要进一步处理

### 它做的事情

- 统一保证“左并右”
- 把右节点所有内容并入左节点
- 若是叶子节点，还要维护叶子链表
- 删除右节点
- 从父节点中删除右节点对应项
- 如果父节点又过小，则继续向上处理

### 你应该怎么理解

这是删除流程里最重的结构调整操作。

---

## 5.12 `lower_bound(const char *key)`

### 功能

在整棵树范围内找到“第一个大于等于目标 key 的索引项位置”。

### 输出

- 返回 `Iid`

### 你应该怎么理解

这是范围查询和扫描的起点定位函数。

和节点内部的 `lower_bound` 不同，它是“整棵树级别”的。

---

## 5.13 `upper_bound(const char *key)`

### 功能

在整棵树范围内找到“第一个大于目标 key 的索引项位置”。

### 输出

- 返回 `Iid`

### 你应该怎么理解

这是范围查询上界定位函数。

---

## 5.14 `leaf_begin() const`

### 功能

返回第一个叶子节点的第一个位置。

### 输出

- 返回 `Iid{first_leaf, 0}`

### 你应该怎么理解

这是全索引顺序扫描的起点。

---

## 5.15 `leaf_end() const`

### 功能

返回“最后一个叶子节点最后一个有效元素之后的位置”。

### 输出

- 返回终点 `Iid`

### 你应该怎么理解

它和 `leaf_begin()` 配合，可以表示一个完整的扫描区间。

---

## 5.16 `get_rid(const Iid &iid) const`

### 功能

根据索引项位置 `Iid` 取出对应的真实 `Rid`。

### 输入

- `iid`：索引项位置

### 输出

- 返回真实 `Rid`

### 你应该怎么理解

这是把“索引位置”映射回“表记录位置”的桥梁函数。

---

## 6. `IxIndexHandle` 中的辅助函数

---

## 6.1 `fetch_node(int page_no) const`

### 功能

根据页号从缓冲池中取出一个节点页，并封装成 `IxNodeHandle`。

### 你应该怎么理解

这个函数在索引层中的地位，几乎就像 Record 层中的 `fetch_page_handle()`。

---

## 6.2 `create_node()`

### 功能

创建一个新的节点页。

### 它做的事情

- 更新文件页数
- 通过缓冲池申请新页
- 把新页包装成 `IxNodeHandle`

### 你应该怎么理解

它是索引层里的“新建页”入口。

---

## 6.3 `maintain_parent(IxNodeHandle *node)`

### 功能

从当前节点开始，一路向上维护祖先节点中的最小 key。

### 你应该怎么理解

如果某个节点的第一个 key 变化了，那么父节点、祖父节点中的边界 key 可能都需要更新。

---

## 6.4 `erase_leaf(IxNodeHandle *leaf)`

### 功能

在删除一个叶子节点前，先把它从叶子双向链表中摘掉。

### 你应该怎么理解

这是删除叶子节点时对顺序扫描结构的维护。

---

## 6.5 `release_node_handle(IxNodeHandle &node)`

### 功能

节点删除后，维护文件级元信息。

### 目前主要作用

- 更新 `file_hdr_->num_pages_`

---

## 6.6 `maintain_child(IxNodeHandle *node, int child_idx)`

### 功能

把某个孩子节点的父指针更新为当前节点。

### 你应该怎么理解

在节点分裂、借用、合并后，孩子和父亲的关系可能发生变化，这个函数负责修正这个关系。

---

## 7. `IxManager` 中的函数作用

`IxManager` 不负责树算法本身，它负责索引文件生命周期。

---

## 7.1 `create_index(...)`

### 功能

创建一个新的索引文件，并初始化文件头、叶子头页和初始根页。

### 它做的事情

- 创建文件
- 计算 key 长度和 B+树阶数
- 写入 `IxFileHdr`
- 写入叶子头页
- 写入初始根页

### 你应该怎么理解

这是整个索引文件的“出生过程”。

---

## 7.2 `open_index(...)`

### 功能

打开一个已有索引文件，并返回 `IxIndexHandle`。

---

## 7.3 `close_index(...)`

### 功能

关闭索引文件，把内存中的文件头序列化回磁盘，并刷新缓冲池中的页。

---

## 7.4 `destroy_index(...)`

### 功能

删除索引文件。

---

## 8. `IxScan` 中的函数作用

`IxScan` 负责顺着叶子链表做顺序扫描。

---

## 8.1 构造函数 `IxScan(...)`

### 功能

初始化扫描器，指定起点 `lower` 和终点 `upper`。

### 你应该怎么理解

这是一个“范围扫描器”的初始化。

---

## 8.2 `next()`

### 功能

把当前扫描位置推进到下一个索引项。

### 它做的事情

- 先尝试在当前叶子页内往后移动一个槽位
- 如果当前叶子结束了，则跳到后继叶子

### 你应该怎么理解

它相当于索引层版的 `RmScan::next()`。

---

## 8.3 `rid() const`

### 功能

返回当前扫描位置对应的真实 `Rid`。

### 你应该怎么理解

扫描器本身扫的是索引项，但最终要返回的是表记录位置。

---

## 8.4 `is_end() const`

### 功能

判断当前扫描是否已经到达结束位置。

### 你应该怎么理解

当 `iid_ == end_` 时，扫描结束。

---

## 9. 明天学习时建议按什么顺序看

建议不要一上来就看整棵树的插入和删除，而是按依赖顺序学。

### 第一步：先看节点内部基础函数

先学：

- `IxNodeHandle::lower_bound`
- `IxNodeHandle::upper_bound`
- `IxNodeHandle::leaf_lookup`
- `IxNodeHandle::internal_lookup`
- `IxNodeHandle::insert_pairs`
- `IxNodeHandle::erase_pair`
- `IxNodeHandle::insert`
- `IxNodeHandle::remove`

目标：先把“一个节点内部怎么查、怎么插、怎么删”彻底搞懂。

### 第二步：再看整棵树查找

再学：

- `find_leaf_page`
- `get_value`
- `IxIndexHandle::lower_bound`
- `IxIndexHandle::upper_bound`

目标：搞懂一棵树怎么从根走到叶子。

### 第三步：再看插入

再学：

- `insert_entry`
- `split`
- `insert_into_parent`

目标：搞懂插入后为什么会分裂、为什么要往父节点递归传播。

### 第四步：最后看删除

最后学：

- `delete_entry`
- `adjust_root`
- `redistribute`
- `coalesce`
- `coalesce_or_redistribute`

目标：搞懂删除后为什么有时借，有时并，有时改根。

---

## 10. 哪些函数是“必知函数”

如果时间有限，最应该先搞懂的是下面这些：

### 基础必知

- `IxNodeHandle::lower_bound`
- `IxNodeHandle::upper_bound`
- `IxNodeHandle::leaf_lookup`
- `IxNodeHandle::internal_lookup`

### 查找必知

- `IxIndexHandle::find_leaf_page`
- `IxIndexHandle::get_value`

### 插入必知

- `IxIndexHandle::insert_entry`
- `IxIndexHandle::split`
- `IxIndexHandle::insert_into_parent`

### 删除必知

- `IxIndexHandle::delete_entry`
- `IxIndexHandle::coalesce_or_redistribute`
- `IxIndexHandle::redistribute`
- `IxIndexHandle::coalesce`
- `IxIndexHandle::adjust_root`

---

## 11. 最后用一句话总总结

你可以把索引层所有函数记成下面这个流程图：

```text
查找：
find_leaf_page -> leaf_lookup -> get_value

插入：
find_leaf_page -> insert -> split -> insert_into_parent -> 必要时递归向上

删除：
find_leaf_page -> remove -> coalesce_or_redistribute
                            -> redistribute 或 coalesce
                            -> 必要时 adjust_root

扫描：
lower_bound / upper_bound -> IxScan -> next / rid / is_end
```

如果先把这个总图记住，后面逐个实现函数时就不容易迷路。
