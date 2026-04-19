# 文件 I/O 与 Linux 系统调用速查（RMDB 项目专用）

> 本文档只讲 RMDB 项目中实际用到的文件操作和系统调用，结合项目代码举例。

---

## 一、C++ 文件流（用于文本文件，如 db.meta）

### 1.1 写文件：`std::ofstream`

```cpp
#include <fstream>

// ofstream = output file stream = 输出文件流 = 写文件
std::ofstream ofs("db.meta");   // 打开（或创建）文件，默认会清空已有内容
ofs << "hello";                  // 写入字符串
ofs << 42;                       // 写入数字
ofs << db_;                      // 写入自定义对象（需要重载 operator<<）
// 离开作用域时自动关闭文件
```

**项目中的用法** — `flush_meta()`：
```cpp
void SmManager::flush_meta() {
    std::ofstream ofs(DB_META_NAME);  // 打开 db.meta，清空旧内容
    ofs << db_;                        // 把整个数据库元数据写进去
}
```

### 1.2 读文件：`std::ifstream`

```cpp
// ifstream = input file stream = 输入文件流 = 读文件
std::ifstream ifs("db.meta");   // 打开已有文件
int x;
ifs >> x;                        // 从文件读一个 int
ifs >> db_;                      // 读取自定义对象（需要重载 operator>>）
```

**项目中的用法** — `open_db()` 里读元数据：
```cpp
std::ifstream ifs(DB_META_NAME);  // 打开 db.meta
ifs >> db_;                        // 读回数据库的所有元数据
```

### 1.3 追加写：`std::fstream`

```cpp
// fstream 可以同时读写
std::fstream outfile;
outfile.open("output.txt", std::ios::out | std::ios::app);  // app = append，追加模式
outfile << "一行内容\n";
outfile.close();
```

**项目中的用法** — `show_tables()` 和 `select_from()` 把结果写入 output.txt。

### 1.4 对比总结

| 类型 | 方向 | 用途 | 项目场景 |
|------|------|------|----------|
| `ofstream` | 写（覆盖） | 创建/覆盖写文件 | 写 db.meta |
| `ifstream` | 读 | 读取文件 | 读 db.meta |
| `fstream` | 读写 | 灵活控制 | 追加写 output.txt |

### 1.5 运算符重载 `<<` 和 `>>`

C++ 默认知道怎么读写 int、float、string，但不知道怎么读写你自定义的类。所以需要重载：

```cpp
struct ColMeta {
    std::string tab_name;
    std::string name;
    ColType type;
    int len;
    int offset;
    bool index;

    // 写：把对象的每个字段用空格分隔写出去
    friend std::ostream &operator<<(std::ostream &os, const ColMeta &col) {
        return os << col.tab_name << ' ' << col.name << ' ' << col.type 
                  << ' ' << col.len << ' ' << col.offset << ' ' << col.index;
    }

    // 读：按同样的顺序读回来
    friend std::istream &operator>>(std::istream &is, ColMeta &col) {
        return is >> col.tab_name >> col.name >> col.type 
                  >> col.len >> col.offset >> col.index;
    }
};
```

**写到文件后的样子**（纯文本）：
```
students id 0 4 0 0
students name 2 20 4 0
students score 1 4 24 0
```

读回来时，`>>` 按空格/换行自动分割，依次填入每个字段。

**嵌套调用**：DbMeta >> 调用 TabMeta >> 调用 ColMeta >>，一层层自动完成整个数据库元数据的读写。

---

## 二、Linux 系统调用（用于目录和底层文件操作）

### 2.1 `chdir()` — 切换工作目录

```cpp
#include <unistd.h>

chdir("test_db");   // 相当于终端的 cd test_db
chdir("..");         // 相当于终端的 cd ..
// 返回 0 成功，-1 失败
```

**为什么需要**：RMDB 中表文件用相对路径（如 `"students"`），必须先 cd 到数据库目录才能找到文件。

### 2.2 `stat()` — 获取文件/目录信息

```cpp
#include <sys/stat.h>

struct stat st;
stat("test_db", &st);           // 获取 test_db 的信息，存入 st
S_ISDIR(st.st_mode);            // 判断是不是目录
S_ISREG(st.st_mode);            // 判断是不是普通文件
```

**项目中的用法** — `is_dir()`：
```cpp
bool SmManager::is_dir(const std::string& db_name) {
    struct stat st;
    return stat(db_name.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}
```

### 2.3 `open()` / `close()` / `read()` / `write()` — 底层文件 I/O

这些是 **DiskManager** 使用的，比 C++ 文件流更底层：

```cpp
#include <fcntl.h>    // O_CREAT, O_RDWR 等常量
#include <unistd.h>   // read, write, close, lseek

// 创建文件
int fd = open("students", O_CREAT | O_RDWR, 0600);
// fd = file descriptor（文件描述符），是一个整数，代表打开的文件

// 定位到指定位置（用于按页读写）
lseek(fd, page_no * PAGE_SIZE, SEEK_SET);

// 读 PAGE_SIZE 个字节到 buf
read(fd, buf, PAGE_SIZE);

// 写 PAGE_SIZE 个字节
write(fd, buf, PAGE_SIZE);

// 关闭文件
close(fd);
```

**对比 C++ 文件流**：

| 特性 | C++ 文件流 (ifstream/ofstream) | Linux 系统调用 (open/read/write) |
|------|------|------|
| 操作单位 | 文本、对象 | 原始字节 |
| 用途 | 读写文本格式数据 | 读写二进制页数据 |
| 项目场景 | 读写 db.meta | DiskManager 读写数据页 |
| 缓冲 | 有 C++ 内置缓冲 | 无缓冲，直接操作 |

**你在系统层只需要用 C++ 文件流**，底层的 open/read/write 是 DiskManager 的事。

### 2.4 `system()` — 执行 shell 命令

```cpp
system("mkdir test_db");   // 创建目录，相当于终端输入 mkdir test_db
system("rm -r test_db");   // 删除目录
// 返回值 < 0 表示执行失败
```

**项目中的用法** — `create_db()` 和 `drop_db()`：
```cpp
std::string cmd = "mkdir " + db_name;
system(cmd.c_str());   // .c_str() 把 string 转成 char*，因为 system() 需要 char*
```

### 2.5 `unlink()` — 删除文件

```cpp
#include <unistd.h>

unlink("students");   // 删除文件，相当于终端的 rm students
```

**项目中的用法** — `DiskManager::destroy_file()` 用它删除表文件和索引文件。

---

## 三、`.c_str()` — string 转 char*

很多 C/Linux 函数需要 `const char*` 参数，但 C++ 用的是 `std::string`：

```cpp
std::string name = "test_db";
chdir(name.c_str());          // string → const char*
open(name.c_str(), O_RDWR);   // string → const char*
```

`.c_str()` 就是把 `std::string` 转成 C 风格的字符串指针。

---

## 四、项目中的常量

```cpp
// sm_defs.h 中定义
#define DB_META_NAME "db.meta"     // 数据库元数据文件名
#define LOG_FILE_NAME "log.log"    // 日志文件名
```

---

## 五、系统层你需要用到的函数速查表

| 你要做的事 | 用什么 |
|---|---|
| 读 db.meta | `std::ifstream ifs(DB_META_NAME); ifs >> db_;` |
| 写 db.meta | `std::ofstream ofs(DB_META_NAME); ofs << db_;` |
| 进入数据库目录 | `chdir(db_name.c_str())` |
| 回上级目录 | `chdir("..")` |
| 判断目录是否存在 | `is_dir(db_name)` |
| 创建目录 | `system("mkdir xxx")` |
| 删除目录 | `system("rm -r xxx")` |
| 创建表文件 | `rm_manager_->create_file(tab_name, record_size)` |
| 打开表文件 | `rm_manager_->open_file(tab_name)` → 返回 `unique_ptr<RmFileHandle>` |
| 关闭表文件 | `rm_manager_->close_file(fh.get())` |
| 删除表文件 | `rm_manager_->destroy_file(tab_name)` |
| 创建索引文件 | `ix_manager_->create_index(tab_name, cols)` |
| 打开索引文件 | `ix_manager_->open_index(tab_name, cols)` → 返回 `unique_ptr<IxIndexHandle>` |
| 关闭索引文件 | `ix_manager_->close_index(ih.get())` |
| 删除索引文件 | `ix_manager_->destroy_index(tab_name, cols)` |
| 获取索引文件名 | `ix_manager_->get_index_name(tab_name, cols)` |
