#pragma once

/**
 * ARA 轨道列表（ghost tracks）的纯逻辑：与 ARA SDK / JUCE GUI 无关，可在无宿主时单测。
 *
 * - TrackPinState / TrackPinSet：会话内的轨道钉选簿记（按不透明 TrackId，产品里是
 *   ARARegionSequence*）。轨道消失或成为活动轨道时丢弃其钉选。
 * - assembleTimelinePlacements：由（活动轨道 regions、钉选轨道 regions）组装钢琴卷帘
 *   placement 列表并赋予角色；保证活动 ContentKey 绝不同时作为 ghost 出现。
 * - ContentRevisionTracker：ghost key 的修订签名（notes/pitch/timeGrid），变化时请求重绘。
 * - chooseRegionNearestPlayhead：激活轨道时选哪个 region。
 *
 * Placement 是模板参数，只要求成员 contentKey / projection / role / trackKey，
 * 角色枚举需有 Active / Editable / Reference 三个值（产品里是 TimelineContentPlacement）。
 */

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <set>
#include <utility>
#include <vector>

#include "Content/ContentKey.h"

namespace OpenTune::AraTrackListModel {

/** 非活动轨道的显示状态。Editable 为 phase 2（跨轨编辑）预留：当前与 Visible 一样只读。 */
enum class TrackPinState : uint8_t
{
    None,
    Visible,
    Editable
};

/** 钉选按钮单击：未钉选 → 可见；可见/可编辑 → 取消。Editable 只能从菜单进入。 */
constexpr TrackPinState nextPinStateOnClick(TrackPinState state) noexcept
{
    return state == TrackPinState::None ? TrackPinState::Visible : TrackPinState::None;
}

template <typename TrackId>
class TrackPinSet
{
public:
    TrackPinState pinOf(TrackId id) const
    {
        const auto it = pins_.find(id);
        return it != pins_.end() ? it->second : TrackPinState::None;
    }

    /** 设置钉选状态；None 即移除。返回是否发生变化。 */
    bool setPin(TrackId id, TrackPinState state)
    {
        if (state == TrackPinState::None)
            return pins_.erase(id) > 0;
        auto [it, inserted] = pins_.emplace(id, state);
        if (inserted)
            return true;
        if (it->second == state)
            return false;
        it->second = state;
        return true;
    }

    bool remove(TrackId id) { return pins_.erase(id) > 0; }

    /**
     * 对照文档中存活的轨道收敛：丢弃已不存在的轨道与当前活动轨道的钉选。
     * 返回是否丢弃了任何钉选。
     */
    bool reconcile(const std::vector<TrackId>& liveTracks, TrackId activeTrack)
    {
        bool changed = false;
        for (auto it = pins_.begin(); it != pins_.end();) {
            const bool alive = std::find(liveTracks.begin(), liveTracks.end(), it->first) != liveTracks.end();
            if (!alive || it->first == activeTrack) {
                it = pins_.erase(it);
                changed = true;
            } else {
                ++it;
            }
        }
        return changed;
    }

    bool empty() const noexcept { return pins_.empty(); }
    std::size_t size() const noexcept { return pins_.size(); }
    void clear() noexcept { pins_.clear(); }

private:
    std::map<TrackId, TrackPinState> pins_;
};

/** 一个钉选轨道的输入：placements 已带显示颜色与投影，角色和 trackKey 由组装统一赋值。 */
template <typename Placement>
struct GhostTrackInput
{
    decltype(Placement::trackKey) trackKey{};
    TrackPinState pin{TrackPinState::Visible};
    std::vector<Placement> placements;
};

namespace detail {

template <typename Placement>
bool samePlacementSpan(const Placement& a, const Placement& b) noexcept
{
    constexpr double kEpsilon = 1.0e-9;
    return a.contentKey == b.contentKey
        && std::abs(a.projection.timelineStartSeconds - b.projection.timelineStartSeconds) <= kEpsilon
        && std::abs(a.projection.timelineDurationSeconds - b.projection.timelineDurationSeconds) <= kEpsilon
        && std::abs(a.projection.contentStartSeconds - b.projection.contentStartSeconds) <= kEpsilon;
}

template <typename Placement>
bool containsSpan(const std::vector<Placement>& placements, const Placement& candidate) noexcept
{
    return std::any_of(placements.begin(), placements.end(),
                       [&](const Placement& p) { return samePlacementSpan(p, candidate); });
}

} // namespace detail

/**
 * 组装钢琴卷帘 placement 列表。
 *
 * activeTrackPlacements：活动轨道的 regions，front 为被编辑内容（与既有
 * resolveCurrentContentSync 的 "front = edited" 约定一致）。
 *
 * 规则：
 *  - 输出 front = 被编辑 placement，角色 Active；
 *  - 活动轨道其余 regions 角色 Reference（同轨非活动 region：可见但不可编辑）；
 *  - 每个钉选轨道的 regions 按 pin 取 Reference / Editable，按输入顺序（宿主轨道顺序）追加；
 *  - 任何与被编辑内容同 ContentKey 的非活动 placement 被丢弃（活动 key 绝不同时是 ghost）；
 *  - 完全相同的（key、时间线起点/时长、内容起点）只保留第一次出现；同一内容在不同
 *    时间位置的多个 region 仍各自保留；
 *  - 无效 placement 被跳过；活动轨道为空时返回空（没有可编辑内容就不显示 ghost）。
 */
template <typename Placement>
std::vector<Placement> assembleTimelinePlacements(const std::vector<Placement>& activeTrackPlacements,
                                                  const decltype(Placement::trackKey)& activeTrackKey,
                                                  const std::vector<GhostTrackInput<Placement>>& ghostTracks)
{
    using Role = decltype(Placement::role);
    std::vector<Placement> out;

    auto activeIt = std::find_if(activeTrackPlacements.begin(), activeTrackPlacements.end(),
                                 [](const Placement& p) { return p.isValid(); });
    if (activeIt == activeTrackPlacements.end())
        return out;

    auto active = *activeIt;
    active.role = Role::Active;
    active.trackKey = activeTrackKey;
    out.push_back(active);
    const auto activeKey = active.contentKey;

    const auto appendInactive = [&](Placement placement, Role role, const auto& trackKey) {
        if (!placement.isValid() || placement.contentKey == activeKey)
            return;
        if (detail::containsSpan(out, placement))
            return;
        placement.role = role;
        placement.trackKey = trackKey;
        out.push_back(std::move(placement));
    };

    for (auto it = std::next(activeIt); it != activeTrackPlacements.end(); ++it)
        appendInactive(*it, Role::Reference, activeTrackKey);

    for (const auto& ghost : ghostTracks) {
        if (ghost.pin == TrackPinState::None || ghost.trackKey == activeTrackKey)
            continue;
        const Role role = ghost.pin == TrackPinState::Editable ? Role::Editable : Role::Reference;
        for (const auto& placement : ghost.placements)
            appendInactive(placement, role, ghost.trackKey);
    }
    return out;
}

/** 概览条只显示活动轨道的内容：去掉 Reference / Editable placement。 */
template <typename Placement>
std::vector<Placement> withoutGhostPlacements(const std::vector<Placement>& placements)
{
    using Role = decltype(Placement::role);
    std::vector<Placement> out;
    out.reserve(placements.size());
    for (const auto& placement : placements)
        if (placement.role == Role::Active)
            out.push_back(placement);
    return out;
}

/** 与 out 的 placement 一一对应的过滤（例如概览条采样率数组）。 */
template <typename Placement, typename Value>
std::vector<Value> alignedWithoutGhostPlacements(const std::vector<Placement>& placements,
                                                 const std::vector<Value>& values)
{
    using Role = decltype(Placement::role);
    std::vector<Value> out;
    out.reserve(values.size());
    for (std::size_t i = 0; i < placements.size() && i < values.size(); ++i)
        if (placements[i].role == Role::Active)
            out.push_back(values[i]);
    return out;
}

struct ContentRevisions
{
    uint64_t notesRevision{0};
    uint64_t pitchRevision{0};
    uint64_t timeGridRevision{0};
    bool hasSnapshot{false};

    friend bool operator==(const ContentRevisions& a, const ContentRevisions& b) noexcept
    {
        return a.notesRevision == b.notesRevision && a.pitchRevision == b.pitchRevision
            && a.timeGridRevision == b.timeGridRevision && a.hasSnapshot == b.hasSnapshot;
    }
    friend bool operator!=(const ContentRevisions& a, const ContentRevisions& b) noexcept { return !(a == b); }
};

/**
 * ghost key 的修订签名。setTimelineContentPlacements() 只在投影变化时重绘；
 * ghost 内容（别的实例编辑、分析完成）变化时投影不变，需要这里单独判定。
 */
class ContentRevisionTracker
{
public:
    /** 用本次观察替换签名；集合或任一修订变化返回 true。 */
    bool update(std::map<ContentKey, ContentRevisions> observed)
    {
        if (observed == signature_)
            return false;
        signature_ = std::move(observed);
        return true;
    }

    void clear() noexcept { signature_.clear(); }
    const std::map<ContentKey, ContentRevisions>& signature() const noexcept { return signature_; }

private:
    std::map<ContentKey, ContentRevisions> signature_;
};

struct RegionSpan
{
    double startSeconds{0.0};
    double endSeconds{0.0};
};

/**
 * 激活一条轨道时选哪个 region：覆盖播放头的（多个时取起点最晚者，与捕获片段的
 * "倒序取覆盖" 同语义）；否则取与播放头距离最近者，平局取起点更早者。空返回 -1。
 */
inline int chooseRegionNearestPlayhead(const std::vector<RegionSpan>& regions, double playheadSeconds)
{
    int best = -1;
    double bestStart = -std::numeric_limits<double>::infinity();
    for (std::size_t i = 0; i < regions.size(); ++i) {
        const auto& r = regions[i];
        if (playheadSeconds >= r.startSeconds && playheadSeconds < r.endSeconds && r.startSeconds > bestStart) {
            best = static_cast<int>(i);
            bestStart = r.startSeconds;
        }
    }
    if (best >= 0)
        return best;

    double bestDistance = std::numeric_limits<double>::infinity();
    for (std::size_t i = 0; i < regions.size(); ++i) {
        const auto& r = regions[i];
        const double distance = playheadSeconds < r.startSeconds ? r.startSeconds - playheadSeconds
                                                                 : std::max(0.0, playheadSeconds - r.endSeconds);
        const bool tie = best >= 0 && !(distance < bestDistance) && !(distance > bestDistance);
        if (distance < bestDistance
            || (tie && r.startSeconds < regions[static_cast<std::size_t>(best)].startSeconds)) {
            best = static_cast<int>(i);
            bestDistance = distance;
        }
    }
    return best;
}

/** 轨道行上的分析进度（只对钉选轨道统计）。 */
struct TrackAnalysisProgress
{
    int totalRegions{0};
    int readyRegions{0};
    int pendingRegions{0};   // 已请求 Read、尚未 Ready/Failed
    int failedRegions{0};

    bool isAnalysing() const noexcept { return pendingRegions > 0; }
};

} // namespace OpenTune::AraTrackListModel
