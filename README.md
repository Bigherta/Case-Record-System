# 案件档案数据库系统

## 简介

这是一个用 C++ 实现的轻量级案件档案数据库系统，面向需要管理大量案件记录的场景（如律所、档案管理部门等）。系统目标是提供稳定、高效的案件录入、更新、检索与时间节点管理能力。

## 主要功能

- 案件录入：录入完整案件信息（委托时间、结案时间、当事人等）。
- 案件更新：修改案件信息与状态。
- 时间节点管理：记录案件各阶段（如一审、二审、执行）的时间点与状态。
- 查询检索：按时间范围、当事人、案件状态等条件查询。 
- 性能优化：采用块状链表等数据结构以提升大数据量下的操作效率。

## 项目结构（简要）

- `CMakeLists.txt`：CMake 构建配置。
- `include/`：头文件接口（`case.hpp`、`date.hpp`、`parser.hpp`、`storage.hpp`、`Token.hpp`、`user.hpp` 等）。
- `src/`：源代码实现（`case.cpp`、`date.cpp`、`http_server.cpp`、`parser.cpp`、`Token.cpp`、`user.cpp`）。
- `web/`：前端示例页面（`mainwindow.html`）。
- `doc/`：项目文档（中文说明）。
- `README.md`：本说明文件。

## 构建与运行

推荐在独立的构建目录中进行：

```bash
git clone <仓库地址>
cd casedatasystem
mkdir -p build && cd build
cmake ..
cmake --build .
# 或者在类 Unix 环境下直接运行 `make`（若生成了 Makefile）
```

构建完成后，会在 `build` 目录生成可执行文件（通常为 `server`）。运行示例：

```bash
cd build
./server
```

如果希望在仓库根目录直接运行：

```bash
cp build/server .
./server
```

## 开发与调试建议

- 源码位于 `src/`，接口位于 `include/`，修改时注意保持头文件与实现的一致性。
- 修改 CMake 配置后，重新运行 `cmake .. && cmake --build .` 以应用变更。
- 若新增单元测试或示例数据，建议将其放在 `testcases/` 或 `examples/` 目录，并在 README 中说明使用方式。

## 设计说明（简要）

为提升大量记录下的操作效率，系统采用块状链表（block-based linked list）存储案件记录：每个块包含若干记录，支持块内批量操作与块间链表扩展，从而减少遍历开销并便于批量合并/分割。查询可结合辅助索引按日期或当事人加速检索。

## 贡献

欢迎提交 Issue 或 Pull Request：

- 提交 bug：请在 Issue 中给出复现步骤与环境信息。
- 提交新功能：先在 Issue 中讨论设计，再提交 PR。保持代码风格一致并补充必要的文档或测试。

## 联系与许可

如需联系或了解许可，请在仓库中留下 Issue 或查看项目根目录的许可文件（若有）。

---

如果你希望我同时添加英文版 README、示例请求/响应或运行截图，我可以继续补充。 
