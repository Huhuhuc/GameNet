# GameNet · C++17 多房间实时战斗场景服

模拟玩家与怪物在独立房间内战斗。服务端以 20 Hz 推进房间，按 AOI 同步增量，并支持跨算法逐帧回放、Lua 战斗参数热更新和离线结算。

这是便于招聘方浏览的**源码公开版**，不提交本地构建产物和样例录像。Windows 可先按「快速开始（Windows）」构建，再运行观测器与双人场景演示（需要带 Tk 的 Python 3）。

[投递与演示](docs/投递与演示.md) · [运行手册](docs/运行手册.md) · [架构设计](docs/DESIGN.md) · [性能数据](docs/BENCH.md) · [开源说明](THIRD_PARTY_NOTICES.md)

最近一次 Windows 回环短测使用 4 房间、120 个客户端和 32 只怪物。9,600 条输入得到确认，逻辑帧 P99 为 4.514 ms，输入确认 P99 为 64.889 ms。[原始 CSV](docs/pve_120.csv)

## 运行实时房间观测器

在 GameNet 仓库目录用 PowerShell 执行。需要带 Tk 的 Python 3，构建依赖见下方快速开始。首次运行会编译；观测器不依赖预置录像。

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\run.ps1 -SkipBench
python tools/spectator.py
```

观测器自动启动本地 C++ 服务端，建立两个房间、36 条 TCP 连接。每个点的坐标和生命值来自服务端消息。点击玩家切换观察视角，青色圆圈为视野，金色菱形为可见怪物，橙色为该玩家收到的邻居，灰色为从其他连接汇总的房间成员。右侧可切换全房间与单玩家视野。Tab 换房，空格暂停或恢复输入，Esc 退出。暂停期间服务端仍推进，长时间无通信会触发空闲断开。图表包含界面轮询开销，正式测试使用 bot.py。

## 多房间调度

```powershell
python tests/bot.py build/scene_server.exe --clients 120 --rooms 4 --workers 2 --seconds 8
```

默认 1 房间、1 线程。每房间独立维护 AOI、技能冷却与同步基准。玩家重连由服务端恢复原房间。详见 [调度实现](include/scene/room_scheduler.hpp)、[设计](docs/DESIGN.md) 和 [串并行对照](docs/BENCH.md)。

## 运行双人场景

先按下方步骤编译，再在 GameNet 目录运行。演示脚本会启动本机服务器和两个 TCP 客户端，验证每一步并自动退出。

```powershell
python tests/demo.py build/scene_server.exe
```

| 事件 | 服务端行为 | 客户端可见结果 |
|---|---|---|
| B 进入 A 的视野 | 更新 AOI，生成差集 | A 收到 B 的编号与完整状态 |
| A 移动并施放技能 | 先统一移动，再按当前视野和距离选目标 | B 生命值从 100 降到 75，A 收到输入确认 |
| B 掉线并恢复 | 校验一次性票据，保留原实体并轮换票据 | B 收到快照，生命值仍为 75 |
| B 再次断开 | 演示使用 800 ms 宽限期，默认 5 秒 | 宽限期结束后 A 收到 Leave |

**核心规则** 每人每帧最多接收 8 条合法输入，方向取最后一次采样，技能按事件处理。以玩家 ID 排序，等距离目标优先取较小 ID。静止时也确认新输入。详见 [场景设计](docs/DESIGN.md) 和 [规则测试](tests/scene_rules.cpp)。

**性能口径** Windows 回环 100 客户端、20 Hz 逻辑、8 秒短测，逻辑计算 P99 为 0.429 ms，客户端发送到确认 P99 为 62.824 ms。[原始数据](docs/ack_100.csv) · [测试方法与边界](docs/BENCH.md)

**协议变更** WELCOME 增加票据和已接收序号，重连使用 RESUME。原有客户端需要同步更新，曾用的 id 前缀重连格式已停用。

## 快速开始（Windows）

需要 MinGW gcc、g++、mingw32-make、Python 3、CMake 3.20+（脚本会自动查找 Visual Studio 自带的 CMake）。

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\run.ps1
```

脚本依次：配置 → 构建 → ctest（场景规则、场景联网、Echo、AOI 对拍） → 导表 →
20 客户端短压测。

单独跑：

```powershell
# 场景服（端口 0 = 系统分配，读第一行 LISTEN 输出）
.\build\scene_server.exe --port 0 --tick-hz 20 --config data\game_config.bin

# AOI 等价性对拍 + 性能表（CSV 到 docs/aoi_bench.csv）
.\build\aoi_bench.exe --sizes 1000,5000,10000,20000 --ticks 100 --csv docs\aoi_bench.csv

# 场景服集成测试
python tests\test_scene_server.py build\scene_server.exe

# 压测：100 客户端跑 8 秒
python tests\bot.py build\scene_server.exe --clients 100 --seconds 8

# 导表（CSV/JSON -> data/game_config.bin）；--check 只校验
python scripts\export_tables.py
python scripts\export_tables.py --check
```

Linux 在 GameNet 目录：

```sh
cmake -S . -B build-linux -DCMAKE_BUILD_TYPE=Release && cmake --build build-linux
ctest --test-dir build-linux -V
python3 tests/test_scene_server.py build-linux/scene_server
python3 tests/bot.py build-linux/scene_server --clients 100 --seconds 8
```

## 目录

| 路径 | 说明 |
|---|---|
| [include/aoi/aoi.hpp](include/aoi/aoi.hpp) | AOI 统一接口 |
| [src/aoi/uniform_grid.cpp](src/aoi/uniform_grid.cpp) | 九宫格 AOI（改写自 [disenone/AoiTesting](https://github.com/disenone/AoiTesting)） |
| [src/aoi/quadtree.cpp](src/aoi/quadtree.cpp) | 四叉树 AOI（改写自 [fananchong/aoi](https://github.com/fananchong/aoi)） |
| [src/aoi/bruteforce.cpp](src/aoi/bruteforce.cpp) | 暴力基线 |
| [src/scene/scene.cpp](src/scene/scene.cpp) | 场景内核：输入校验、权威 tick、增量、resync |
| [src/scene/server.cpp](src/scene/server.cpp) | 网络事件循环 + 并行房间调度 + 重连宽限 |
| [include/scene/protocol.hpp](include/scene/protocol.hpp) | 紧凑二进制协议 |
| [tools/aoi_bench.cpp](tools/aoi_bench.cpp) | 等价性对拍 + 性能基准 |
| [tools/scene_server.cpp](tools/scene_server.cpp) | 场景服入口（`--config` 读导表产物） |
| [tools/config_loader.hpp](tools/config_loader.hpp) | 导表产物读取器 |
| [scripts/export_tables.py](scripts/export_tables.py) | 导表工具（含 `--check` 过期检测） |
| [tests/gameproto.py](tests/gameproto.py) | Python 协议编解码 |
| [tests/test_scene_server.py](tests/test_scene_server.py) | 场景服集成测试 |
| [tests/bot.py](tests/bot.py) | 压测 bot |
| [docs/DESIGN.md](docs/DESIGN.md) | 设计说明（数据结构、协议、事件循环、测试策略） |
| [docs/BENCH.md](docs/BENCH.md) | 基准数据 |
| [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) | 开源借用与许可 |

## 借用与改进（相对 GitHub 参考实现）

| 参考 | 借了什么 | 改了什么 | 为什么 |
|---|---|---|---|
| disenone/AoiTesting（MIT） | 九宫格思路：格内实体表按 id 维护、按圆形半径过滤、可见集合归属到实体 | 3D→2D 整数格点；每传感器半径→全局半径；去 boost/khash 依赖；全量重算→脏集合（移动者 + 旧/新邻域）；enter/leave 用有序归并求差；缓存/重建双口径对拍 | 去掉第三方库依赖，并在 2 万实体时将单次 AOI 更新平均耗时从 3550 ms 降到约 90 ms，仍超过 20 Hz 的单帧预算 |
| fananchong/aoi（MIT） | 四叉树结构：固定叶容量 + 深度上限分裂、矩形查询 | 侵入式链表→vector 叶节点；AABB 相交 + 距离过滤；同样的脏集合语义与差分输出 | 与九宫格共用接口，方便对拍与横向比较 |
| 第一阶段 GameNet 网络层 | 4 字节大端长度帧、非阻塞读写、空闲回收 | 保留 echo_server 与原有测试做回归；其帧封装复用于场景服 | 不破坏旧功能 |

完整许可证见 `third_party/licenses/`。两个参考仓库本身不附带 LICENSE 文件，其 MIT 许可见 GitHub API 元数据。

## 已知限制

- 单进程、单网络事件循环，房间间并行计算。最慢的工作线程会影响整帧完成时间，尚未做动态负载均衡。
- 重连默认 5 秒宽限。支持完整录像离线结算与下局角色恢复，尚无崩溃续局。
- 四叉树删除不回收空节点；Linux epoll 分支未在本机实测。
- 重连票据只在本进程有效，明文 TCP 仅用于本机实验，未接入账号认证与 TLS。
- 场景测试已纳入 CTest 和现有 Linux 工作流，Windows 本地已验证，Linux 结果待确认。
