# 案件档案管理系统

C++20 局域网案件档案服务。网页与命令行操作同一份案件和账号数据。支持卷宗号精确查询、三个人名字段的子串查询、结案状态与日期筛选、版本冲突提示，以及管理员快照。

除单机 SQLite WAL 外，也支持 **DHT + Raft 分布式存储**。三个独立节点可在失去一个节点后继续读写；Web 和 CLI 仍使用相同的卷宗操作。见 [三节点启动、迁移和故障验证](doc/分布式存储.md)。

## 构建与运行

```sh
mkdir -p build/release/tmp
export TMPDIR="$PWD/build/release/tmp"
cmake -S . -B build/release -DCMAKE_BUILD_TYPE=Release
cmake --build build/release --parallel
ctest --test-dir build/release --output-on-failure
./build/release/server
```

依赖 CMake 3.20+、支持 C++20 的编译器和 OpenSSL 开发库。优先使用本机 SQLite 3.35+ 和 nlohmann/json 3.11+ 开发包；未安装时 CMake 将校验过的固定版本下载到构建目录。集成测试使用 Python 3 和 `openssl` 命令；仅构建程序可传 `-DBUILD_TESTING=OFF`。Windows 多配置构建使用 `--config Release`，可执行文件在相应配置目录中，旁边须保留 `web/`。

**下载正式版**：在 [GitHub Releases](https://github.com/Bigherta/Case-Record-System/releases) 下载 `App.zip`（Windows x64 安装包和用户须知）、`ArchiveDB-Linux-x86_64.tar.gz`、`ArchiveDB-source.zip` 和覆盖三个包的 `SHA256SUMS`。Windows 解压后运行 `App/CaseDataSystemSetup.exe`，支持直接覆盖安装 v1.0.0。启动开始菜单中的“卷宗数据库管理系统”，再点“打开本机网页”；服务器窗口需保持打开。在与构建机兼容的 Linux 上，下载完整附件后可运行 `sha256sum -c SHA256SUMS`，解压 `.tar.gz` 后在 `ArchiveDB/` 中执行 `./server`。集群用法见 `doc/分布式存储.md`。

**维护者发版**：日常推送、PR 和手动运行只测试并上传 Actions Artifacts。发布时先让 `CMakeLists.txt` 的项目版本与目标版本一致，然后在已通过 CI 的提交打标签，例如 `git tag -a v2.0.0 -m "ArchiveDB 2.0.0"`、`git push origin refs/tags/v2.0.0`。标签工作流重新测试 Linux 和 Windows（含实际安装 v1.0.0、更改密码、写入卷宗、覆盖升级和卸载保留数据），再用这一轮的原始产物创建 Release。发版中断时可重跑失败任务；附件校验完整后才从草稿公开，已发布的版本不覆盖。

在 Linux 本地可从干净检出复现打包（需要 Go 1.22+）：

```sh
cmake -S . -B build/release -DCMAKE_BUILD_TYPE=Release -DARCHIVEDB_BUILD_CLUSTER=ON
cmake --build build/release --parallel 2 --target verify
bash scripts/package.sh build/release dist
```

源码 ZIP 的根目录含 `CMakeLists.txt`，内容来自当前 Git 提交；运行包只安装程序、网页和手册。

Windows 本地打包使用与 CI 相同的 MSYS2 UCRT64 工具链及 Inno Setup 6。将上例构建目录改为 `build/windows`，配置时加 `-G Ninja`，构建 Release 后运行 `python scripts/package_windows.py build/windows dist`。脚本收集运行时 DLL、网页与手册，并按 v1 的结构输出 `dist/App.zip`。

`include/validator.hpp` 提供链式参数校验，例如 `expect(level).toBeOneOf(1, 7)`。`Not()` 持续取反，`And`、`Or`、`but` 仅用于连接。`toBe<派生类>()` 通过多态基类引用检查动态类型。正则按整个字符串匹配；在 Windows 等 `wchar_t` 仅 16 位的平台，UTF-32 正则使用 SRELL，CMake 会查找本机头文件，缺失时下载并校验固定版本。

默认访问 `http://127.0.0.1:8081`。服务常驻，不会随浏览器关闭而退出。首次用 Web 服务建库时，`root` 的随机初始密码会打印到服务端终端；首次用 `server --cli` 建库时，沿用原版的 `root / 88888888`。两种入口均可在建库前用 `ARCHIVEDB_ADMIN_PASSWORD` 预设密码（1–30 位英文字母、数字或下划线）；已有库沿用已有密码。

**局域网 HTTPS 部署**：在存放数据库的机器运行服务器，浏览器通过证书对应的主机名访问。使用受客户端信任的证书。

```sh
ARCHIVEDB_TLS_CERT=/path/to/cert.pem ARCHIVEDB_TLS_KEY=/path/to/key.pem \
  ./build/release/server
```

提供证书时默认监听 `0.0.0.0:8081`。若在内网直接使用 HTTP，运行 `ARCHIVEDB_BIND=0.0.0.0 ./build/release/server`，客户端访问 `http://服务器局域网IP:8081`。`ARCHIVEDB_PORT` 可覆盖端口。若用反向代理终止 TLS，保持后端监听回环地址，设置 `ARCHIVEDB_PROXY_HTTPS=1`，代理须保留原 `Host`。前端和 API 同源；每个浏览器有自己的 HttpOnly 会话。管理员可以创建普通账号（1 级）或管理员（7 级）。

## 存储与恢复

- `src/page_store.cpp`：按键分片的磁盘 Bε 树。叶页按键排序，内部页缓冲插入、更新和删除消息，达到阈值后按子树批量下推；点查和范围查优先应用较新的消息。页分裂、合并和索引变更属于同一事务。卷宗号唯一索引和辅助索引通过不随重命名变化的内部编号引用案件。
- `include/arc.hpp`：树页缓冲池采用 ARC，跟踪近期页、频繁页和两份淘汰历史，根据历史命中调整配额。读者持有只读页引用，淘汰不会使在用引用失效。
- SQLite 管理**物理页、元数据和事务日志**；案件的键查找、缓冲写入、分裂和范围遍历由上述树实现。读取使用一致的已提交视图；写事务在各自视图中准备页，在短写事务中校验所涉及的分片版本并发布。不同请求可并行准备，最终磁盘提交串行。同一卷宗版本仅允许一个保存成功，另一个得到 HTTP `409`。
- 数据页、根目录、快照父节点、会话代次和业务审计在同一个 WAL 事务提交，启用 `synchronous=FULL`。提交成功后才返回成功；重启由 WAL 恢复，无须重放历史用户命令。数据库放在服务器本地支持文件锁和同步写的文件系统上，不应由各客户端通过共享盘直接打开。完整备份可在停服后进行，或使用 SQLite 在线备份；运行时不要单独复制主文件或删除 `-wal`。
- 数据目录延用旧版解析方式，包括 `ARCHIVEDB_DATA_DIR` 指定的**基目录下的 `data/`**。首次打开新库 `archive.db` 时，从同目录旧主档和 `userData` 一次性导入并重建索引，保留原文件。旧版默认日期 `1900-01-01` 导入为空；旧格式无法区分其是否为真实历史日期。旧管理员可用原密码登录，首次验证成功后升级为带随机盐的 PBKDF2 凭据。

## 快照

网页管理员面板和 `server --cli` 均支持以下操作。名称为 1–16 位大小写英文字母或数字。

| 7 级指令 | 效果 |
|---|---|
| `snapshot create ID` | 记录当前分片根和父节点，不复制数据页。之后首次修改共享路径时复制所需页；后续修改私有页可原位更新。 |
| `snapshot restore ID` | 把当前根切换到指定分支，撤销所有旧登录。原快照和其他命名快照仍可恢复。 |
| `snapshot delete ID` | 移除名称，保留当前状态。仍是分支公共祖先的节点继续保留；不再可达的页被回收。旧读事务可能推迟 WAL 文件的物理截短。 |
| `snapshot merge ID` | 以最近公共祖先为基准，逐案件、逐账号合并到当前状态。仅单方新增或修改的保留；祖先已有的对象任一方删除则删除。双方新增同一账号/卷宗号，或双方修改同一对象，整次合并失败。成功后所有旧登录失效；源快照不变。 |

案件的内部编号随重命名保持不变，卷宗号仍全库唯一。审计日志保留当前历史，不随数据倒退或并入另一分支的日志。快照指令在命令行成功不输出，失败输出 `Invalid`；合并失败不撤销登录。

账号按 UserID、权限和实际密码做三方比较。以原权限、原密码重建同名账号视为未改；双方都改了密码时，即使新密码相同也会冲突。每次设密仍使用新的随机盐做 PBKDF2 登录校验。

同一 UserID 已验证的密码等价关系与账号变更在同一 WAL 事务提交，不随快照回退。删除提供证据的快照后，只要两份旧凭据仍在当前状态或保留的快照中（包括未命名的公共祖先），合并仍能认出它们相等，无须先登录旧账号。不可达的校验值会被回收；只剩一份登录凭据时不再保存该组关系。若从未验证过，单凭两个独立加盐的旧哈希无法证明密码相同。

首次打开格式 1 的 `archive.db` 时会在一个事务中从当前状态和所有保留快照补录已有证据，再升级为格式 2。旧程序不能打开升级后的数据库。

```text
su root 你的密码
select A001
modify -client="张三" -assign_date=2026-1-5
snapshot create Base
modify -case_id=A002 -third_party=null
snapshot restore Base
su root 你的密码
show -case_id=A001
```

原命令行 `select` 保留“没有则新建”的行为，`show -name="姓名"` 保留精确匹配和原来的制表符分列格式；空日期在 `show` 中仍显示 `1900-1-1`。`case delete` 删除本次选中且版本未变的卷宗。网页新建与编辑分开，姓名检索支持部分匹配，未填日期显示为空。可选日期、第三方以 `null` 明确清空。

HTTP 客户端通过 `GET /api/cases` 或 `POST /api/select` 取得 `uid` 和 `version`。编辑或删除时须一并提交这两个值：缺少时返回 `428`，旧版本返回 `409`。更新对象中未出现的字段保持原值。网页操作详见 [用户须知](doc/用户须知.md)。

存储与 HTTPS 集成测试可用 `ctest -V` 查看页数、字节数、并发请求和故障注入结果。另有浏览器回归测试：装有 Playwright 和对应 Chromium 的环境可运行 `node tests/browser.cjs ./build/release/server`，验证两个独立会话的草稿冲突、核对和保存。
