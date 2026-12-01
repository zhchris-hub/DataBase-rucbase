# DataBase-rucbase

基于中国人民大学 RMDB 框架持续开发的 C++17 关系型数据库，用于学习和展示数据库内核的设计与实现。项目包含从 SQL 解析、查询执行到存储、事务和崩溃恢复的完整处理链路。

## 已实现功能

- 存储与索引：分页存储、缓冲池、LRU 页面置换、堆文件和 B+ 树唯一索引。
- 查询执行：顺序扫描、索引扫描、投影、嵌套循环连接、排序及条件过滤。
- SQL 聚合：`COUNT`、`SUM`、`AVG`、`MIN`、`MAX`、`GROUP BY` 和投影别名。
- 事务控制：自动提交、`BEGIN`、`COMMIT`、`ROLLBACK`，严格两阶段锁及冲突回滚。
- MVCC：快照隔离、版本链、写冲突检测和历史版本回收。
- 日志与恢复：WAL、提交刷盘、redo/undo、补偿日志和静态检查点。

具体行为、测试覆盖和实现边界见 [功能实现与测试](docs/功能实现与测试.md)。例如，MVCC 当前仍按表串行化写事务，历史版本保存在内存中；查询层暂不支持 HAVING 和子查询。

## 编译与运行

依赖 C++17 编译器、CMake 3.16 及以上、Flex、Bison、Readline 开发库和 Python 3。在仓库根目录执行：

```bash
cmake -S rmdb -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j4
ctest --test-dir build --output-on-failure
./build/bin/rmdb demo
```

另开终端运行 `./build/bin/rmdb_client` 连接服务端，默认端口为 8765。使用 `./build/bin/rmdb --mvcc demo` 启用快照隔离。

## 文档与测试

- [功能实现、运行方式与测试边界](docs/功能实现与测试.md)
- [本地测试记录](docs/本地测试结果.txt)
- [架构与 SQL 执行流程](docs/RMDB架构与执行流程详解.md)
- [项目结构与代码导航](docs/RMDB项目结构详解.md)
- [环境配置](docs/RMDB环境配置文档.md)

CTest 包含存储与索引、SQL 解析、聚合、事务、MVCC、恢复、基础功能以及真实 TCP 服务端回归测试。

## 来源与许可

原始 RMDB 框架由中国人民大学数据库教学团队开发。本项目在其基础上补充功能与测试，保留上游版权声明，采用 [Mulan PSL v2](rmdb/License) 许可证。
