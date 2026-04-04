# RMDB 使用指南

## 目录

- [环境配置](#环境配置)
- [项目下载](#项目下载)
- [编译](#编译)
- [运行 (S/C)](#运行-sc)
- [单元测试](#单元测试)
- [flex & bison文件的修改](#flex--bison文件的修改)

---

## 环境配置

### 依赖环境要求

RMDB需要以下依赖环境库配置：

- **gcc**: 7.1及以上版本（要求完全支持C++17）
- **cmake**: 3.16及以上版本
- **flex**: 词法分析器生成器
- **bison**: 语法分析器生成器
- **readline**: 命令行输入库

### 安装依赖（Debian/Ubuntu）

可以通过以下命令完成环境配置（以Debian/Ubuntu-apt为例）：

```bash
# 安装基础构建工具，包括 gcc, g++, make 等
sudo apt-get install build-essential

# 安装 cmake
sudo apt-get install cmake

# 安装 flex & bison
sudo apt-get install flex bison

# 安装 readline 库
sudo apt-get install libreadline-dev
```

### 检查 CMake 版本

可以通过以下命令来查看cmake版本：

```bash
cmake --version
```

如果低于3.16，需要在[官网](https://cmake.org/download/)下载3.16以上的版本并解压，手动进行安装。

### 注意事项

⚠️ **重要**: 在CentOS下，编译时可能存在头文件冲突的问题，我们不建议你使用Ubuntu以外的操作系统。

---

## 项目下载

RMDB位于DB2024仓库中。

```bash
git clone <repository_url>
cd rmdb-rucbase-hao
```

---

## 编译

整个系统分为服务端和客户端，需要分别进行编译。

### 编译服务端

使用以下命令来进行服务端的编译：

```bash
mkdir build
cd build
cmake .. [-DCMAKE_BUILD_TYPE=Debug]|[-DCMAKE_BUILD_TYPE=Release]  # []中为可选项
make rmdb <-j4>|<-j8>  # 选择4或8线程编译
```

**说明**:
- `-DCMAKE_BUILD_TYPE=Debug`: 编译调试版本
- `-DCMAKE_BUILD_TYPE=Release`: 编译发布版本（性能更好）
- `-j4` 或 `-j8`: 使用4或8个线程并行编译，加快编译速度

⚠️ **注意**: 在未完成代码之前，无法编译成功。

### 编译客户端

使用以下命令来进行客户端的编译：

```bash
cd rmdb_client
mkdir build
cd build
cmake .. [-DCMAKE_BUILD_TYPE=Debug]|[-DCMAKE_BUILD_TYPE=Release]
make rmdb_client <-j4>|<-j8>  # 选择4或8线程编译
```

---

## 运行 (S/C)

### 启动服务端

首先运行服务端：

```bash
cd build
./bin/rmdb <database_name>
```

**说明**:
- 如果存在该数据库，直接加载
- 若不存在该数据库，自动创建

**示例**:

```bash
./bin/rmdb test_db
```

### 启动客户端

然后开启客户端，用户可以同时开启多个客户端：

```bash
cd rmdb_client/build
./rmdb_client
```

启动后会进入交互式命令行界面：

```
RMDB>
```

### 关闭客户端

用户可以通过在客户端界面使用 `exit` 命令来进行客户端的关闭：

```sql
RMDB> exit;
```

### 关闭服务端

服务端的关闭需要在服务端运行界面使用 `Ctrl+C` 来进行关闭。

⚠️ **重要**: 关闭服务端时，系统会把数据页刷新到磁盘中。

### 数据库管理

#### 删除数据库

如果需要删除数据库，则需要在 `build` 文件夹下删除与数据库同名的目录：

```bash
cd build
rm -rf <database_name>
```

#### 删除表文件

如果需要删除某个数据库中的表文件，则需要：

1. 在 `build` 文件夹下找到数据库同名目录
2. 进入该目录
3. 删除表文件

```bash
cd build/<database_name>
rm <table_name>.*
```

---

## 单元测试

### 测试框架

单元测试使用 **GoogleTest** 框架。

在项目的 `src/` 文件夹下包含测试示例文件 `unit_test.cpp` 文件，参赛队伍可以运行 `unit_test` 单元测试来了解单元测试流程。

### 运行单元测试

以 `unit_test` 为例，可以通过以下命令进行测试：

```bash
cd build
make unit_test
./bin/unit_test
```

### 编写自定义测试

你可以在 `src/` 目录下创建自己的测试文件，参考 `unit_test.cpp` 的格式：

```cpp
#include "gtest/gtest.h"

TEST(TestSuiteName, TestName) {
    // 测试代码
    EXPECT_EQ(1, 1);
}

int main(int argc, char **argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
```

---

## flex & bison 文件的修改

### 什么是 flex 和 bison

- **flex**: 词法分析器生成器，用于生成词法分析器
- **bison**: 语法分析器生成器，用于生成语法分析器

在 `parser` 子文件夹下涉及 flex 和 bison 文件的修改。

### 修改流程

开发者修改 `lex.l` 和 `yacc.y` 文件之后，需要通过以下命令重新生成对应文件：

```bash
# 生成词法分析器
flex --header-file=lex.yy.hpp -o lex.yy.cpp lex.l

# 生成语法分析器
bison --defines=yacc.tab.hpp -o yacc.tab.cpp yacc.y
```

### 文件说明

| 源文件 | 生成文件 | 说明 |
|--------|----------|------|
| `lex.l` | `lex.yy.cpp`, `lex.yy.hpp` | 词法分析器源码和头文件 |
| `yacc.y` | `yacc.tab.cpp`, `yacc.tab.hpp` | 语法分析器源码和头文件 |

### 注意事项

⚠️ **重要**: 
- 不要直接修改生成的 `.cpp` 和 `.hpp` 文件
- 修改 `.l` 和 `.y` 文件后，必须重新生成对应文件
- 重新生成后需要重新编译项目

---

## 常见问题

### Q1: 编译时出现 C++17 相关错误

**A**: 确保你的 gcc 版本在 7.1 及以上：

```bash
gcc --version
```

如果版本过低，需要升级 gcc。

### Q2: CMake 版本过低

**A**: 从官网下载并手动安装 CMake 3.16+：

```bash
wget https://cmake.org/files/v3.16/cmake-3.16.0.tar.gz
tar -zxvf cmake-3.16.0.tar.gz
cd cmake-3.16.0
./bootstrap
make
sudo make install
```

### Q3: 找不到 readline 库

**A**: 安装 readline 开发库：

```bash
sudo apt-get install libreadline-dev
```

### Q4: 服务端无法启动

**A**: 检查：
1. 数据库目录权限
2. 端口是否被占用
3. 查看错误日志

---

## 开发工作流

推荐的开发工作流程：

1. **修改代码** → 在 `src/` 目录下修改源代码
2. **编译** → `cd build && make rmdb -j8`
3. **测试** → 运行单元测试或启动服务端/客户端测试
4. **调试** → 使用 gdb 或 IDE 调试工具
5. **提交** → 使用 git 提交代码

```bash
# 完整开发流程示例
cd rmdb-rucbase-hao
# 修改代码...
cd build
make rmdb -j8
./bin/unit_test  # 运行测试
./bin/rmdb test_db  # 启动服务端测试
```

---

## 总结

完成以上步骤后，你就可以开始 RMDB 项目的开发和测试了。建议：

- ✅ 熟悉编译和运行流程
- ✅ 了解单元测试框架
- ✅ 掌握 flex 和 bison 的使用
- ✅ 建立良好的开发习惯

如遇到问题，请参考相关文档或寻求技术支持。
