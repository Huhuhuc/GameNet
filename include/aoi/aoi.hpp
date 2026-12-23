#pragma once
// AOI (Area of Interest) 公共接口。
//
// 设计取舍：
//  * 三个实现（九宫格 / 四叉树 / 暴力基线）共用这一组接口，便于正确性对拍和性能对比。
//  * 坐标使用整数格点（场景服务端从客户端收到的是离散移动），避免浮点比较的边界抖动。
//  * 单位由调用方管理，结构只存 `id`，不拥有实体生命周期；同一 id 只能 Add 一次。
//  * 每次 Tick() 返回本 tick 内“新增可见”和“离开可见”的 id 集合（差值），
//    调用方据此下发增量消息；集合内部保证升序、无重复。
//
// 参考与许可：接口模型参考了 MIT 许可的 disenone/AoiTesting（squares/cross 两种实现）和
// fananchong/aoi（QuadTree）。实现为对 C++17 的独立改写，许可证见 THIRD_PARTY_NOTICES.md。

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace aoi {

using EntityId = std::uint64_t;

struct Pos {
    int x = 0;
    int y = 0;
    bool operator==(const Pos& o) const { return x == o.x && y == o.y; }
    bool operator!=(const Pos& o) const { return !(*this == o); }
};

struct Config {
    int width = 128;     // 场景尺寸（格点数）
    int height = 128;
    int view_radius = 8; // 视野半径
};

// 某个实体在本 tick 的可见变化。ids 升序、无重复、不包含自身。
struct Update {
    EntityId id = 0;
    std::vector<EntityId> enter;
    std::vector<EntityId> leave;
    std::string to_string() const;
};

class Aoi {
  public:
    virtual ~Aoi() = default;
    virtual const char* name() const = 0;
    virtual const Config& config() const = 0;

    // 添加新实体；id 已存在或坐标越界返回 false。
    virtual bool add(EntityId id, Pos pos) = 0;
    // 删除实体；返回是否删除成功。不存在的 id 返回 false。
    virtual bool remove(EntityId id) = 0;
    // 更新坐标；不存在或越界返回 false（此时状态不变）。
    virtual bool move(EntityId id, Pos pos) = 0;

    // 执行一次 tick，收集所有实体的可见变化。
    // 只有 enter/leave 非空的实体才会出现在返回列表中。
    // tick 是“状态提交点”：本 tick 内被 move/add 影响的实体（以及因其他实体移动
    // 而可见集合发生变化的实体）都会在这里得到最终的可见集合与增量。
    virtual std::vector<Update> tick() = 0;

    // 某实体当前视野内（不含自己）的 id，升序。
    virtual std::vector<EntityId> visible(EntityId id) const = 0;
    // 当前实体总数。
    virtual std::size_t size() const = 0;
    // 是否有尚未在 tick 中提交的变化（新加入的实体或移动过的实体）。
    // 只要为 true，tick() 就必须计算并返回相应变化；用于保证语义一致。
    virtual bool dirty() const = 0;
    virtual bool contains(EntityId id) const = 0;
    // 从内部状态全量重建可见集合（校验用）。
    virtual std::vector<EntityId> rebuild_visible(EntityId id) const = 0;
};

using AoiPtr = std::unique_ptr<Aoi>;

AoiPtr make_grid(const Config& cfg);
AoiPtr make_quadtree(const Config& cfg);
AoiPtr make_bruteforce(const Config& cfg);
std::vector<std::string> aoi_names();
AoiPtr make_named(const std::string& name, const Config& cfg);

} // namespace aoi
