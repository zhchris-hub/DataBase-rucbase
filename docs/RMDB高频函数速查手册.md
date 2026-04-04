# RMDB 高频函数速查手册（必记版）

> 本文整理 RMDB 项目中**最常用、最核心**的函数，按“执行层 / 优化器 / 元数据 / 记录层 / 索引层”分类。每个函数都包含：**函数类型、参数类型、所在文件、功能说明、典型使用场景**，方便复习与答辩。

---

## ✅ 一、执行层（Execution）高频函数

### 1) `AbstractExecutor::beginTuple()`
- 📍 位置：`rmdb/src/execution/executor_abstract.h`
- 🔧 函数类型：`virtual void beginTuple()`
- 🧾 参数：无
- 🧠 功能：初始化执行器迭代状态，定位到第一条可输出记录
- 🎯 场景：执行器树开始执行时调用

---

### 2) `AbstractExecutor::nextTuple()`
- 📍 位置：`rmdb/src/execution/executor_abstract.h`
- 🔧 类型：`virtual void nextTuple()`
- 🧾 参数：无
- 🧠 功能：前进到下一条可输出记录
- 🎯 场景：外层循环取完当前记录后调用

---

### 3) `AbstractExecutor::Next()`
- 📍 位置：`rmdb/src/execution/executor_abstract.h`
- 🔧 类型：`virtual std::unique_ptr<RmRecord> Next()`
- 🧾 参数：无
- 🧠 功能：返回当前记录（不一定前进游标）
- 🎯 场景：执行器输出当前 tuple

---

### 4) `AbstractExecutor::cols()`
- 📍 位置：`rmdb/src/execution/executor_abstract.h`
- 🔧 类型：`virtual const std::vector<ColMeta>& cols() const`
- 🧾 参数：无
- 🧠 功能：返回执行器输出列元数据（类型/偏移/长度）
- 🎯 场景：上层解码记录、投影、join 时必须用

---

### 5) `QlManager::select_from(...)`
- 📍 位置：`rmdb/src/execution/execution_manager.cpp`
- 🔧 类型：`void select_from(std::unique_ptr<AbstractExecutor>, std::vector<TabCol>, Context*)`
- 🧾 参数：执行器树根 + 输出列 + 上下文
- 🧠 功能：驱动执行器输出结果并格式化打印
- 🎯 场景：`SELECT` 语句执行的最终输出入口

---

## ✅ 二、优化器（Planner）高频函数

### 6) `Planner::generate_select_plan(...)`
- 📍 位置：`rmdb/src/optimizer/planner.cpp`
- 🔧 类型：`std::shared_ptr<Plan> generate_select_plan(std::shared_ptr<Query>, Context*)`
- 🧾 参数：查询树 + 执行上下文
- 🧠 功能：生成 `SELECT` 的执行计划（scan/join/projection/sort）
- 🎯 场景：所有查询执行的计划构造入口

---

### 7) `Planner::make_one_rel(...)`
- 📍 位置：`rmdb/src/optimizer/planner.cpp`
- 🔧 类型：`std::shared_ptr<Plan> make_one_rel(std::shared_ptr<Query>)`
- 🧾 参数：查询对象
- 🧠 功能：根据表/条件生成扫描与连接计划
- 🎯 场景：决定 SeqScan/IndexScan 以及 Join 方式

---

## ✅ 三、元数据层（SM）高频函数

### 8) `TabMeta::get_col(...)`
- 📍 位置：`rmdb/src/system/sm_meta.h`
- 🔧 类型：`std::vector<ColMeta>::iterator get_col(const std::string &col_name)`
- 🧾 参数：列名
- 🧠 功能：从表元数据中按列名找 `ColMeta`
- 🎯 场景：`TabCol -> ColMeta` 的核心一步

---

### 9) `DbMeta::get_table(...)`
- 📍 位置：`rmdb/src/system/sm_meta.h`
- 🔧 类型：`TabMeta& get_table(const std::string &tab_name)`
- 🧾 参数：表名
- 🧠 功能：获取表元数据（列/索引信息）
- 🎯 场景：构造执行器、做字段定位

---

## ✅ 四、记录层（RM）高频函数

### 10) `RmFileHandle::get_record(...)`
- 📍 位置：`rmdb/src/record/rm_file_handle.h`
- 🔧 类型：`std::unique_ptr<RmRecord> get_record(const Rid&, Context*) const`
- 🧾 参数：记录 RID + 上下文
- 🧠 功能：按 RID 读取一条记录
- 🎯 场景：扫描、索引回表、更新/删除前读取

---

### 11) `RmFileHandle::insert_record(...)`
- 📍 位置：`rmdb/src/record/rm_file_handle.h`
- 🔧 类型：`Rid insert_record(char* buf, Context*)`
- 🧾 参数：记录数据指针 + 上下文
- 🧠 功能：插入一条新记录并返回 RID
- 🎯 场景：INSERT 执行

---

### 12) `RmFileHandle::delete_record(...)`
- 📍 位置：`rmdb/src/record/rm_file_handle.h`
- 🔧 类型：`void delete_record(const Rid&, Context*)`
- 🧾 参数：RID + 上下文
- 🧠 功能：删除指定记录
- 🎯 场景：DELETE 执行

---

## ✅ 五、索引层（IX）高频函数

### 13) `IxIndexHandle::insert_entry(...)`
- 📍 位置：`rmdb/src/index/ix_index_handle.h`（或相关实现文件）
- 🔧 类型：`void insert_entry(const char* key, const Rid&, Transaction*)`
- 🧾 参数：索引键 + RID + 事务
- 🧠 功能：插入索引项（key -> rid）
- 🎯 场景：INSERT/UPDATE 后维护索引

---

### 14) `IxIndexHandle::delete_entry(...)`
- 📍 位置：`rmdb/src/index/ix_index_handle.h`
- 🔧 类型：`void delete_entry(const char* key, const Rid&, Transaction*)`
- 🧾 参数：索引键 + RID + 事务
- 🧠 功能：删除索引项
- 🎯 场景：DELETE/UPDATE 后维护索引

---

## ✅ 六、字段/条件相关高频函数

### 15) `AbstractExecutor::get_col(...)`
- 📍 位置：`rmdb/src/execution/executor_abstract.h`
- 🔧 类型：`std::vector<ColMeta>::const_iterator get_col(const std::vector<ColMeta>&, const TabCol&)`
- 🧾 参数：列集合 + 逻辑列引用
- 🧠 功能：按 (tab, col) 找对应 `ColMeta`
- 🎯 场景：取列值时必经（`TabCol -> ColMeta`）

---

### 16) `Value::init_raw(int len)`
- 📍 位置：`rmdb/src/common/common.h`
- 🔧 类型：`void init_raw(int len)`
- 🧾 参数：目标字段长度
- 🧠 功能：把逻辑值编码成记录字节
- 🎯 场景：INSERT/UPDATE 组装记录

---

## ✅ 七、聚合相关高频函数

### 17) `AggregateExecutor::executeAggregation()`
- 📍 位置：`rmdb/src/execution/executor_aggregate.cpp`
- 🔧 类型：`void executeAggregation()`
- 🧾 参数：无
- 🧠 功能：读取 child 全部记录并维护分组聚合状态
- 🎯 场景：聚合执行入口

---

### 18) `AggregateExecutor::buildGroupKey(...)`
- 📍 位置：`rmdb/src/execution/executor_aggregate.cpp`
- 🔧 类型：`GroupKey buildGroupKey(const RmRecord&)`
- 🧾 参数：一条输入记录
- 🧠 功能：根据 GROUP BY 列拼接分组键
- 🎯 场景：聚合分组逻辑核心

---

## ✅ 复习建议（高效记忆法）

- 🧩 **执行层三件套**：`beginTuple / Next / nextTuple`
- 🧭 **字段链路三件套**：`TabCol -> ColMeta -> data+offset`
- 🧠 **聚合三件套**：`GroupKey -> AggregateState -> buildOutputRecord`
- 🗃️ **记录层三件套**：`get_record / insert_record / delete_record`

---

如果你愿意，我可以下一步做一份 **“函数调用链路图 + 记忆卡片版”**，让你考试/答辩前 5 分钟快速复习。