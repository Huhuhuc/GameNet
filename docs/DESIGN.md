# GameNet 设计说明

## 1. 目标

面向“游戏服务端实习生”岗位的一个可讲透的项目：在一个 C++17 代码库内，把
**AOI（兴趣区域）→ 固定 tick 逻辑帧 → 增量同步 → 重连 → 压测 → 导表工具**
串成一条能跑、能验证、能出数据的链路。不依赖第三方库（无 Boost / protobuf / Redis），
只依赖 CMake、g++/MSVC 与 Python 3（测试与工具）。

## 2. 模块与目录

```
include/
  aoi/aoi.hpp          AOI 统一接口（add/remove/move/tick/visible/rebuild_visible）
  aoi/bench.hpp        AOI 基准结果结构
  game/model.hpp       PlayerState / SkillConfig / GameConfig
  scene/protocol.hpp   线协议（长度前缀 + 紧凑二进制消息）
  scene/scene.hpp      场景内核：输入、tick、增量、重同步
  scene/snapshot.hpp   快照文件读写（JSON）
src/
  aoi/uniform_grid.cpp 九宫格 AOI 实现（改写自 disenone/AoiTesting，MIT）
  aoi/quadtree.cpp     四叉树 AOI 实现（改写自 fananchong/aoi，MIT）
  aoi/bruteforce.cpp   暴力基线（用于对拍与下界）
  aoi/bench.cpp        确定性随机游走基准
  scene/protocol.cpp   编解码 + 帧封装
  scene/scene.cpp      场景内核
  scene/server.cpp     单线程事件循环 + 固定 tick + 重连宽限
tools/
  aoi_bench.cpp        等价性对拍（3 场景）+ CSV 性能基准
  scene_server.cpp     场景服可执行文件（--config 加载导表产物）
  config_loader.hpp    二进制配置表读取
tests/
  check.py             第一阶段 echo 集成测试（保留）
  aoi/*.py             （见 tests 清单）
  gameproto.py         Python 协议编解码（测试/bot 共用）
  test_scene_server.py 场景服集成测试（协议、权威移动、AOI、技能、重连）
  bot.py               压测 bot（N 客户端，10Hz 输入，统计 ack 与下行增量）
scripts/
  export_tables.py     导表工具：CSV/JSON -> data/game_config.bin（带 --check）
data/
  config.json skills.csv game_config.bin
```

## 3. AOI 设计（核心数据结构）

三种实现共用 `aoi::Aoi` 接口，语义完全一致（由 `aoi_bench --verify` 对拍）：

- `add(id, pos)` / `remove(id)` / `move(id, pos)`：只改结构、记脏，不产生事件。
- `tick()`：**提交点**。把所有变化落地成可见集合，并为本 tick 可见集合发生变化的
  实体返回 `Update{id, enter[], leave[]}`（enter/leave 升序、无重复、互斥）。
- `visible(id)`：已提交的可见集合（即客户端已知的集合）。
- `rebuild_visible(id)`：从结构全量重算（校验用，测试中每条都做对拍）。

### 3.1 九宫格（uniform_grid）

- 格边长 `cell = 2r+1`：半径 r 的视野圆必然完全落在自身格的 3×3 邻域内。
- 格子用扁平数组 + `vector<EntityId>`；`move` 跨格时交换-删除（O(1) 均摊）。
- 脏集合：移动者自身 + 旧位置 3×3 邻域（可能“看见它的”）+ 新位置 3×3 邻域
  （可能“被它看见的”）。删除/新增同理用邻域补脏。
- 可见性是**双向**的：A 能看到 B ⇔ A 在 B 的视野圆内（同半径）。移动 A 必须重算
  所有曾看见 A 或现在能看见 A 的实体——这是实现中最容易漏的一步，也是最初
  对拍失败的原因。
- 同 tick 内 remove 再 add 同一 id：先把旧的 leave 暂存，新状态重算后合并成
  **一条** Update（leave 旧视野、enter 新视野、交集抵消），保持“一条消息一个 id”。

### 3.2 四叉树（quadtree）

- 节点 `[x0,x1) × [y0,y1)`，叶容量 8，最大深度 8；叶超容时分裂并把实体重新分发。
- 查询：整数 AABB 相交剪枝 + 欧氏距离过滤；结果排序后与九宫格一致。
- 脏集合与九宫格一致（移动者 + 旧/新位置半径内的实体）。
- 删除不回收空节点（简单、稳定；代价是长时间运行节点只增不减）。

### 3.3 暴力基线（bruteforce）

- 每次查询 O(n)。用于验证两种空间结构正确性，并给出性能下界。
- 移动时把全部实体标脏（简单正确）。

## 4. 场景内核（Scene）

- 输入序号为非零 uint32，按模 2³² 前进，距离必须小于半圈。非法方向、未知技能、死亡移动、重复或过旧序号、超过每帧 8 条上限的输入会被拒绝，拒绝不推进序号。
- 每帧按玩家 ID 排序，先取各自最后一条输入的方向执行一次移动，每轴最多移动 move_speed 格，坐标限制在地图内。没有输入时静止。
- 更新 AOI 后按玩家 ID 和各自输入顺序结算技能。仅从当前视野内挑选射程内最近的存活目标，等距离取较小 ID。同帧先被击杀者无法再出手。玩家 ID 小者有先手优势，若要求同时伤害，需增加伤害汇总阶段。
- 计算当前视野和上一帧的差集，进入者下发完整状态，已知实体仅同步变化，离开后清除缓存。
- DELTA 的 ack_seq 确认本批最后一个已处理输入，即使无状态变化也会发出。无新确认时为 0。确认不保证技能命中或通过冷却检查。ack_wait_ms 保留为输入 ms 原样回显。
- `resync(id)`：重连时返回完整可见快照（含自己），并把该玩家的已知集合与已下发
  状态重置为当前值，保证后续增量基准一致。

### 4.1 增量同步的协议语义

- 新玩家第一次 `tick` 会把整个可见集合以 `enter` + `upd` 发出（`known` 初始为空）。
- `leave` 中的实体被客户端删除；`enter` 中的实体状态在同一帧 `upd` 中给出（全量）。
- 离开视野的实体从 `sent_state` 移除；再次进入时会以全量重新进入 `upd`。
- 已知集合只包含“客户端已收到”的实体，不信任客户端汇报。

## 5. 网络层与事件循环（server.cpp）

- Windows 用 WSAPoll（水平触发），Linux 用 epoll（水平触发）；单线程事件循环。
- 帧格式沿用第一阶段：4 字节大端长度 + 正文；单帧上限 64 KiB；超长帧断开，非法输入拒绝。
- 每连接独立收发缓冲；写不完时保留剩余（非阻塞）；输出积压 > 4 MiB 断开
  （慢客户端保护）。
- 固定 tick：`steady_clock` 累加 1/tick_hz；落后超 5 个 tick 时放弃补帧并重新校准。
- 优雅停服：Windows 写 `build/scene_server_<port>.quit`（或 Ctrl+C）；Linux SIGTERM；
  退出时 stderr 打印 `SUMMARY ...` 与 `TICK_US avg/p50/p99/max`。
- 玩家 ID 到连接的哈希索引用于定向下发，断开立即撤销映射，实体在宽限期内留在场景并可受伤。
- WELCOME 包含系统随机源生成的 16 字节票据。客户端在宽限期内提交 RESUME，成功后轮换票据、发送快照并返回已接收序号，后续从下一非零序号开始。在线、过期或票据不符均拒绝。票据随实体过期清理。明文回环实验不提供公网通信保护。
- 上限：默认最多 512 连接；空闲 `idle` 秒断开。

## 6. 协议（紧凑二进制，全小端，除帧头外）

| 方向 | 类型 | 字段 |
|---|---|---|
| C→S | RESUME(3) | u8 类型, u64 id, u8 长度 16, ticket[16] |
| C→S | JOIN(1) | u8 类型, u8 len, name[len]，可追加小端 u32 房间编号，省略为 0 |
| C→S | INPUT(2) | u8, u32 seq, u32 ms, i8 dx, i8 dy, u8 action, u32 skill_id |
| S→C | WELCOME(10) | u8, u64 id, u32 tick_hz, u32 width, u32 height, u32 radius, u64 seed, u8 长度 16, ticket[16], u32 last_sequence |
| S→C | SNAPSHOT(11) | u8, u32 tick, u32 n, n×{u64 id, i32 x, i32 y, u32 hp, u32 mp, u32 score} |
| S→C | DELTA(13) | u8, u32 tick, u32 n1, n1×u64 enter, u32 n2, n2×u64 leave, u32 n3, n3×(实体), u32 ack_seq, u32 ack_wait |
| 保留 | FRAME(12)/ERROR(14)/PONG(15) | 定义在 protocol.hpp，当前服务端未使用 |

## 7. 测试策略

| 工具 | 验证内容 |
|---|---|
| `tests/check.py` | 第一阶段 echo 行为不变（回归） |
| `aoi_bench --verify` | 3 个场景（40²/r3/30 实体/60 tick、200×150/r10/200 实体/40 tick、512²/r8/300 实体/20 tick）：每 tick 三种实现的可见集合与 enter/leave 差分完全一致，缓存=重建，且对每个实体校验“增量 = 两次提交状态之差” |
| `tests/test_scene_server.py` | 协议握手、权威移动与 ack、非法输入、AOI 视野约束、技能扣蓝、重连恢复状态 |
| `tests/bot.py` | N 客户端持续输入；校验无错误消息；服务端 SUMMARY/TICK_US 输出 |

## 8. 基准结果

见 `docs/BENCH.md`（AOI 三实现横向对比 + 100 客户端 8 秒压测）。

## 9. 已知限制（诚实说明）

- 单进程、单网络线程，固定分配房间，未做跨进程迁移。
- 重连依靠 5 秒宽限，进程崩溃后的持久化恢复未接入（快照读写类已写但未接线）。
- 四叉树删除不回收空节点；`move` 依赖重新插入叶子。
- 测试在 Windows 本机回环完成，Linux epoll 分支同一源码未实测。
- AOI 基准为单线程相对比较，绝对数值依赖机器（i7-12700H 级别，Windows 11）。

## 10. 房间隔离和帧调度

启动参数满足 1 ≤ workers ≤ rooms ≤ 32。网络线程也是第 0 个计算线程，其余线程常驻。房间 i 由 i % workers 对应的线程更新。所有房间共用同一时钟，帧开始前网络线程处理连接和输入，帧内各线程独占各自的 Scene 和输出数组槽位，等待全部线程完成后由网络线程按房间顺序编码下发。线程只在帧边界同步，战斗代码不需要逐实体加锁。网络收发会等待最慢分组，热点房间不能靠增加线程拆开。

JOIN 传入的可选房间号只用于首次选房，越界返回 404。玩家 ID 进程内唯一，映射保留到宽限期结束。RESUME 根据原 ID、票据恢复对应房间。单房间客户端仍可发送原格式。没有房间访问控制，适用于本机演示。规则数据由 --config 导入，显式命令行参数覆盖同名地图设置。

tests/test_scene_server.py 在三房间、两线程下确认跨房间无视野与伤害泄漏、同房间战斗、重连快照以及无效房号拒绝。工具 tools/spectator.py --smoke 额外验证两房间实时增量和界面刷新，需要有图形环境。

## 11. 战斗、录像与离线结算

见 [运行手册](运行手册.md) 和 [投递与演示](投递与演示.md)。场景先合并玩家移动，再按 ID 更新怪物决策、提交 AOI、结算玩家技能。录像收集已接受输入和每帧可见属性，离线回放使用相同 C++ 场景实现，可切换 AOI 算法。结算只在完整录像验证后执行。
