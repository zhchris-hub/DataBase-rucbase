# RMDB 字段相关数据结构解析文档

## 🎯 文档定位（全局视角）

这份文档专门梳理 RMDB 中“和字段（column）直接相关”的核心数据结构，覆盖 **Parser → 语义表示 → 元数据层（SM）→ 记录层（RM）→ 执行层** 的主链路，帮助你把“字段名”一路映射到“记录字节偏移”。

---

## 🧭 先给你一张全局图（字段从 SQL 到字节的路径）

1. SQL 里写 `student.id`
2. Parser 阶段先解析成 AST 里的 `ast::Col`
3. 转成执行层通用列引用 `TabCol`
4. 在表元数据里找到该列的 `ColMeta`
5. 用 `ColMeta.offset` 从 `RmRecord.data` 里取出真实值

一句话：**`列名（逻辑） -> 列元数据（物理） -> 记录字节（数据）`**。

---

## 1️⃣ Parser 层：字段的语法/语义表示（`rmdb/src/parser/ast.h`）

这层的职责是：把 SQL 文本解析成结构化语法树，先表达“你写了哪个字段、字段类型是什么、比较条件是什么”。

### 1.1 `ast::TypeLen`

- 定位：`parser/ast.h`
- 作用：表示建表语句里的列类型定义（例如 `INT`、`CHAR(20)`）
- 关键字段：
  - `SvType type`：字段类型
  - `int len`：长度（尤其字符串）
- 使用场景：`CREATE TABLE` 时列定义进入该结构

### 1.2 `ast::ColDef`

- 定位：`parser/ast.h`
- 作用：表示“一个字段定义项”
- 关键字段：
  - `std::string col_name`
  - `std::shared_ptr<TypeLen> type_len`
- 使用场景：`CREATE TABLE t (id INT, name CHAR(20))`

### 1.3 `ast::Col`

- 定位：`parser/ast.h`
- 作用：表示查询/条件中的列引用
- 关键字段：
  - `std::string tab_name`
  - `std::string col_name`
- 使用场景：`SELECT t.id`、`WHERE t.id = 1`

### 1.4 `ast::BinaryExpr`

- 定位：`parser/ast.h`
- 作用：表示条件表达式（左列 + 比较符 + 右表达式）
- 关键字段：
  - `std::shared_ptr<Col> lhs`
  - `SvCompOp op`
  - `std::shared_ptr<Expr> rhs`
- 使用场景：`WHERE a.id = b.id`、`WHERE age > 18`

### 1.5 `ast::SetClause`

- 定位：`parser/ast.h`
- 作用：表示 `UPDATE ... SET col = value` 里的赋值项
- 关键字段：
  - `std::string col_name`
  - `std::shared_ptr<Value> val`

### 1.6 相关枚举（字段类型/比较）

- `enum SvType`：`SV_TYPE_INT / FLOAT / STRING / BOOL`
- `enum SvCompOp`：`EQ / NE / LT / GT / LE / GE`

---

## 2️⃣ 执行层通用字段引用与条件结构（`rmdb/src/common/common.h`）

这层的职责是：把 parser 的字段语义转成执行器可用的统一结构。

### 2.1 `TabCol`（非常核心）

- 定位：`common/common.h`
- 作用：字段的“逻辑身份标识”
- 关键字段：
  - `tab_name`
  - `col_name`
- 特点：不关心类型和偏移，只负责“你要的是哪一列”

### 2.2 `Value`

- 定位：`common/common.h`
- 作用：条件比较或赋值中的右值容器
- 关键字段：
  - `ColType type`
  - `int_val / float_val / str_val`
  - `std::shared_ptr<RmRecord> raw`
- 关键函数：
  - `set_int/set_float/set_str`：设置逻辑值
  - `init_raw(int len)`：根据列长度生成二进制表示

### 2.3 `Condition`

- 定位：`common/common.h`
- 作用：执行器层面的条件单元
- 关键字段：
  - `TabCol lhs_col`
  - `CompOp op`
  - `bool is_rhs_val`
  - `TabCol rhs_col`
  - `Value rhs_val`
- 说明：右侧可以是“列”也可以是“常量值”

### 2.4 `SetClause`（执行层版本）

- 定位：`common/common.h`
- 作用：更新语句赋值结构
- 关键字段：
  - `TabCol lhs`
  - `Value rhs`

---

## 3️⃣ 元数据层（SM）：字段的“物理描述”（`rmdb/src/system/sm_meta.h`）

这层是重点：它解决“字段在记录里怎么存”的问题。

### 3.1 `ColMeta`（最关键）

- 定位：`system/sm_meta.h`
- 作用：描述单个字段的元数据（逻辑 + 物理）
- 关键字段：
  - `tab_name`：所属表
  - `name`：字段名
  - `type`：字段类型
  - `len`：字段长度
  - `offset`：字段在记录内的字节偏移
  - `index`：是否有索引标记（注释为 unused）

#### 为什么 `offset` 这么重要？
因为执行期读取一条记录时会按：

- `char* rec_buf = tuple->data + col.offset;`

直接定位到字段字节起始位置，再按 `type` 解码。

### 3.2 `TabMeta`

- 定位：`system/sm_meta.h`
- 作用：描述一张表的元数据
- 关键字段：
  - `name`
  - `std::vector<ColMeta> cols`
  - `std::vector<IndexMeta> indexes`
- 关键函数：
  - `is_col(col_name)`：列是否存在
  - `get_col(col_name)`：按列名取 `ColMeta`
  - `is_index/get_index_meta`：和索引有关

### 3.3 `IndexMeta`（与字段关联）

- 定位：`system/sm_meta.h`
- 作用：索引维度的字段信息集合
- 关键字段：
  - `tab_name`
  - `col_num`
  - `col_tot_len`
  - `std::vector<ColMeta> cols`

### 3.4 `DbMeta`

- 定位：`system/sm_meta.h`
- 作用：数据库级元数据总入口
- 关键字段：
  - `std::map<std::string, TabMeta> tabs_`
- 作用补充：通过它可以按表名拿到 `TabMeta`，再拿 `ColMeta`

---

## 4️⃣ 记录层（RM）：字段值最终存在字节数组里（`rmdb/src/record/rm_defs.h`）

### 4.1 `RmRecord`

- 定位：`record/rm_defs.h`
- 作用：一条记录的数据载体
- 关键字段：
  - `char* data`：记录字节起始地址
  - `int size`：记录长度
- 与字段关系：
  - 字段实际值都在 `data` 这段内存中
  - 通过 `ColMeta.offset` 定位字段

### 4.2 `TupleMeta`（补充）

- 定位：`record/rm_defs.h`
- 作用：元组状态元信息（时间戳、删除标记）
- 和字段值读取关系不直接，但属于记录层重要元信息

---

## 5️⃣ 执行器如何把字段“取出来”（主流程）

以 `SELECT` 输出为例，你实际看到的是这条链：

1. 执行器产生一条 `RmRecord`（`Next()`）
2. 执行器维护输出列元信息 `std::vector<ColMeta>`（`cols()`）
3. 对每个输出列：
   - `rec_buf = Tuple->data + col.offset`
   - 按 `col.type` 解释这段字节
4. 把值转字符串打印

这就是为什么你经常同时看到：

- `TabCol`（逻辑列名）
- `ColMeta`（物理描述）
- `RmRecord.data`（真实字节）

---

## 6️⃣ 你最容易混淆的几组结构（高频对比）

### 6.1 `ast::Col` vs `TabCol` vs `ColMeta`

- `ast::Col`：Parser AST 里的列节点（语法树阶段）
- `TabCol`：执行层的逻辑列引用（只标识名字）
- `ColMeta`：存储层字段元数据（类型/长度/偏移）

### 6.2 `ast::Value` vs `common::Value`

- `ast::Value`：语法树里的字面量表达式基类
- `common::Value`：执行层真正拿来比较/赋值的数据容器

### 6.3 `ast::SetClause` vs `common::SetClause`

- 前者：SQL 解析层结构
- 后者：执行层结构（左边 `TabCol`，右边 `Value`）

---

## 7️⃣ 字段相关数据结构总清单（速查表）

### Parser (`parser/ast.h`)
- `ast::TypeLen`
- `ast::ColDef`
- `ast::Col`
- `ast::BinaryExpr`
- `ast::SetClause`
- `ast::SelectStmt`（含列集合）
- `enum SvType`
- `enum SvCompOp`

### Common (`common/common.h`)
- `TabCol`
- `Value`
- `Condition`
- `SetClause`
- `enum CompOp`

### System Meta (`system/sm_meta.h`)
- `ColMeta`
- `TabMeta`
- `IndexMeta`
- `DbMeta`

### Record (`record/rm_defs.h`)
- `RmRecord`
- `TupleMeta`

---

## 8️⃣ 易错点与注意事项

1. ⚠️ 不要把 `TabCol` 当成“可直接读记录”的结构，它没有 `offset`。
2. ⚠️ 真正从记录取值时必须依赖 `ColMeta.offset + ColMeta.type`。
3. ⚠️ 同名字段在多表查询里会冲突，需靠 `tab_name` 消歧（`TabCol` 的意义就在这）。
4. ⚠️ `Value::init_raw(len)` 对字符串长度有边界校验，超长会抛 `StringOverflowError`。
5. ⚠️ AST 层结构和执行层结构名字相似，注意区分命名空间和头文件来源。

---

## ✅ 一句话总结 + 下一步阅读建议

一句话总结：
**RMDB 字段处理主线是：`ast::Col`（解析）→ `TabCol`（逻辑定位）→ `ColMeta`（物理描述）→ `RmRecord.data`（字节读取）**。

下一步建议阅读：
- `rmdb/src/execution/executor_abstract.h`（看执行器接口如何暴露列元信息）
- `rmdb/src/execution/execution_manager.cpp`（看字段如何被格式化输出）
- 具体扫描/连接执行器文件（看 `Condition` 如何参与过滤/连接）
