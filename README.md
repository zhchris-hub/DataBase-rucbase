# RMDB / Rucbase

基于人大 RMDB 框架的 C++17 数据库项目。

当前已接通 SQL 聚合、事务与锁、快照隔离 MVCC、WAL 和崩溃恢复，并修复记录、索引与执行层的基础问题。具体语义、运行方式及边界见 [功能实现与测试](docs/功能实现与测试.md)。

```bash
cmake -S rmdb -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j4
ctest --test-dir build --output-on-failure
./build/bin/rmdb demo
```

默认严格两阶段锁；使用 `./build/bin/rmdb --mvcc demo` 启用快照隔离。服务端和客户端位于 `build/bin/`。

原框架介绍与许可证见 [rmdb/README.md](rmdb/README.md)。
