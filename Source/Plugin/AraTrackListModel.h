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
#include <string>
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

namespace detail {

template <typename Placement>
bool isEmptyTrackKey(const Placement& placement)
{
    return placement.trackKey == decltype(placement.trackKey){};
}

template <typename Placement>
const Placement* findActivePlacement(const std::vector<Placement>& placements)
{
    using Role = decltype(Placement::role);
    for (const auto& placement : placements)
        if (placement.role == Role::Active)
            return &placement;
    return nullptr;
}

/** 是否属于另一条轨道（钉选的 ghost）：trackKey 非空且不同于活动 placement 的 trackKey。 */
template <typename Placement>
bool belongsToOtherTrack(const Placement& placement, const Placement* active)
{
    using Role = decltype(Placement::role);
    if (placement.role == Role::Active || isEmptyTrackKey(placement))
        return false;
    return active == nullptr || placement.trackKey != active->trackKey;
}

} // namespace detail

/**
 * 概览条只显示活动轨道自己的内容：去掉属于其它轨道（钉选 ghost）的 placement。
 * 判据是 "trackKey 非空且不同于活动 placement 的 trackKey"，与角色无关——
 * 同轨的非活动 region（ARA 同轨 Reference）与捕获模式的非活动片段（无 trackKey）都保留。
 */
template <typename Placement>
std::vector<Placement> withoutOtherTrackPlacements(const std::vector<Placement>& placements)
{
    const auto* active = detail::findActivePlacement(placements);
    std::vector<Placement> out;
    out.reserve(placements.size());
    for (const auto& placement : placements)
        if (!detail::belongsToOtherTrack(placement, active))
            out.push_back(placement);
    return out;
}

/** 与 withoutOtherTrackPlacements 一一对应的过滤（例如概览条采样率数组）。 */
template <typename Placement, typename Value>
std::vector<Value> alignedWithoutOtherTrackPlacements(const std::vector<Placement>& placements,
                                                      const std::vector<Value>& values)
{
    const auto* active = detail::findActivePlacement(placements);
    std::vector<Value> out;
    out.reserve(values.size());
    for (std::size_t i = 0; i < placements.size() && i < values.size(); ++i)
        if (!detail::belongsToOtherTrack(placements[i], active))
            out.push_back(values[i]);
    return out;
}

/**
 * 某轨道的 placements 中是否有与活动内容同 ContentKey 的（共享音频：standalone share 复制、
 * ARA 多个 region 共用同一 audio modification）。这些 placement 不作为 ghost 显示
 * （活动 key 绝不同时是 ghost），UI 用它解释原因："编辑会同时作用于两者"。
 */
template <typename Placement>
bool sharesContentWith(const std::vector<Placement>& trackPlacements, const ContentKey& activeKey)
{
    if (!activeKey.isValid())
        return false;
    return std::any_of(trackPlacements.begin(), trackPlacements.end(),
                       [&](const Placement& p) { return p.contentKey == activeKey; });
}

// ---------------------------------------------------------------------------
// 捕获模式（非 ARA VST3）：单轨多片段。活动片段按播放头选择；其余片段是同轨的
// 非活动内容，给 Editable 角色：卷帘按略暗的非活动外观绘制、对编辑工具惰性，
// 点击即原地激活。不用 Reference：Reference 不注册波形源，而卷帘与概览条共用
// 波形 mipmap 缓存，非活动片段会在概览条与卷帘里失去波形。片段不带 trackKey，
// 因此仍留在概览条里。
// ---------------------------------------------------------------------------

/** 活动 key 的 placement 为 Active，其余为 Editable（activeKey 无效时全部 Editable）。
    Inactive segments also get sameTrackInactive = true: Editable here only keeps the waveform;
    cross-track selection, multi-content edits and harmony targets must skip them. */
template <typename Placement>
void assignCaptureSegmentRoles(std::vector<Placement>& placements, const ContentKey& activeKey)
{
    using Role = decltype(Placement::role);
    for (auto& placement : placements) {
        const bool active = activeKey.isValid() && placement.contentKey == activeKey;
        placement.role = active ? Role::Active : Role::Editable;
        placement.sameTrackInactive = !active;
    }
}

/**
 * 用户点击非活动捕获片段后的 "原地激活"：在播放头不动期间覆盖按播放头的选择。
 * 播放头移动超过容差（开始播放、宿主定位）或片段消失时自动失效，恢复按播放头选择。
 */
class CaptureActivationOverride
{
public:
    static constexpr double kPlayheadToleranceSeconds = 0.05;

    void activate(const ContentKey& key, double playheadSeconds) noexcept
    {
        key_ = key;
        anchorSeconds_ = playheadSeconds;
    }

    void clear() noexcept { key_ = {}; }
    bool isActive() const noexcept { return key_.isValid(); }

    /** 仍然有效时返回被激活的 key，否则清除并返回无效 key。 */
    template <typename Placement>
    ContentKey resolve(const std::vector<Placement>& placements, double playheadSeconds) noexcept
    {
        if (!key_.isValid())
            return {};
        const bool present = std::any_of(placements.begin(), placements.end(),
                                         [&](const Placement& p) { return p.contentKey == key_; });
        if (!present || !(std::abs(playheadSeconds - anchorSeconds_) <= kPlayheadToleranceSeconds)) {
            key_ = {};
            return {};
        }
        return key_;
    }

private:
    ContentKey key_;
    double anchorSeconds_{0.0};
};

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

// ---------------------------------------------------------------------------
// 宿主隐藏的轨道（ARAEditorView::getHiddenRegionSequences）
// ---------------------------------------------------------------------------

/** 隐藏轨道不进入列表；活动轨道总是列出（正在编辑的内容不能从列表消失）。 */
constexpr bool isTrackListed(bool hiddenByHost, bool isActiveTrack) noexcept
{
    return isActiveTrack || !hiddenByHost;
}

/** 生效的钉选：隐藏轨道的钉选被挂起（保留在 TrackPinSet 中，不显示 ghost、不自动 Read）。 */
constexpr TrackPinState effectivePin(TrackPinState stored, bool hiddenByHost) noexcept
{
    return hiddenByHost ? TrackPinState::None : stored;
}

// ---------------------------------------------------------------------------
// 钉选持久化（VST3 processor state 中的不透明编辑器视图状态）
//
// ARA2 region sequence 没有持久 ID：按（轨道名、宿主顺序号）启发式记录与恢复。
// 恢复规则保守——宁可丢弃也不钉错：
//  1. 名称与顺序号都相同的存活轨道；
//  2. 否则，名称非空、且该名称在存活轨道与未匹配记录中各恰好出现一次；
//  3. 其余记录静默丢弃。每条存活轨道至多匹配一条记录。
// 文本格式（UTF-8）：首行 "OTPINS 1"，之后每行 "<pin>\t<orderIndex>\t<name>"，
// 名称中的 '\\'、'\t'、'\n'、'\r' 转义。未知版本整体忽略，坏行逐行跳过。
// ---------------------------------------------------------------------------

struct PersistedTrackPin
{
    std::string name;   // UTF-8
    int orderIndex{0};
    TrackPinState pin{TrackPinState::Visible};

    friend bool operator==(const PersistedTrackPin& a, const PersistedTrackPin& b) noexcept
    {
        return a.name == b.name && a.orderIndex == b.orderIndex && a.pin == b.pin;
    }
};

namespace detail {

inline constexpr const char* kPinBlobHeader = "OTPINS 1";
inline constexpr std::size_t kMaxPersistedPins = 1024;

inline std::string escapePinName(const std::string& name)
{
    std::string out;
    out.reserve(name.size());
    for (const char c : name) {
        switch (c) {
            case '\\': out += "\\\\"; break;
            case '\t': out += "\\t"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            default: out += c; break;
        }
    }
    return out;
}

inline bool unescapePinName(const std::string& escaped, std::string& out)
{
    out.clear();
    out.reserve(escaped.size());
    for (std::size_t i = 0; i < escaped.size(); ++i) {
        const char c = escaped[i];
        if (c != '\\') {
            out += c;
            continue;
        }
        if (++i >= escaped.size())
            return false;
        switch (escaped[i]) {
            case '\\': out += '\\'; break;
            case 't': out += '\t'; break;
            case 'n': out += '\n'; break;
            case 'r': out += '\r'; break;
            default: return false;
        }
    }
    return true;
}

inline bool parseInt(const std::string& text, int& value)
{
    if (text.empty() || text.size() > 11)
        return false;
    std::size_t i = 0;
    bool negative = false;
    if (text[0] == '-') {
        negative = true;
        i = 1;
        if (text.size() == 1)
            return false;
    }
    long long result = 0;
    for (; i < text.size(); ++i) {
        if (text[i] < '0' || text[i] > '9')
            return false;
        result = result * 10 + (text[i] - '0');
    }
    if (negative)
        result = -result;
    if (result < std::numeric_limits<int>::min() || result > std::numeric_limits<int>::max())
        return false;
    value = static_cast<int>(result);
    return true;
}

} // namespace detail

/** 编码钉选记录；None 状态的记录不写入。没有记录时返回空串（不写字段）。 */
inline std::string encodePersistedPins(const std::vector<PersistedTrackPin>& pins)
{
    std::string out;
    std::size_t written = 0;
    for (const auto& pin : pins) {
        if (pin.pin == TrackPinState::None || written >= detail::kMaxPersistedPins)
            continue;
        if (out.empty())
            out = std::string(detail::kPinBlobHeader) + "\n";
        out += std::to_string(static_cast<int>(pin.pin));
        out += '\t';
        out += std::to_string(pin.orderIndex);
        out += '\t';
        out += detail::escapePinName(pin.name);
        out += '\n';
        ++written;
    }
    return out;
}

/** 解码；格式头不符返回空。坏行（字段缺失、非法状态、坏转义）逐行跳过，从不抛出。 */
inline std::vector<PersistedTrackPin> decodePersistedPins(const std::string& blob)
{
    std::vector<PersistedTrackPin> pins;
    std::size_t lineStart = 0;
    bool headerSeen = false;
    while (lineStart < blob.size() && pins.size() < detail::kMaxPersistedPins) {
        auto lineEnd = blob.find('\n', lineStart);
        if (lineEnd == std::string::npos)
            lineEnd = blob.size();
        const std::string line = blob.substr(lineStart, lineEnd - lineStart);
        lineStart = lineEnd + 1;

        if (!headerSeen) {
            if (line != detail::kPinBlobHeader)
                return {};
            headerSeen = true;
            continue;
        }

        const auto tab1 = line.find('\t');
        const auto tab2 = tab1 == std::string::npos ? std::string::npos : line.find('\t', tab1 + 1);
        if (tab2 == std::string::npos)
            continue;
        int state = 0;
        PersistedTrackPin pin;
        if (!detail::parseInt(line.substr(0, tab1), state)
            || !detail::parseInt(line.substr(tab1 + 1, tab2 - tab1 - 1), pin.orderIndex)
            || !detail::unescapePinName(line.substr(tab2 + 1), pin.name))
            continue;
        if (state != static_cast<int>(TrackPinState::Visible) && state != static_cast<int>(TrackPinState::Editable))
            continue;
        pin.pin = static_cast<TrackPinState>(state);
        pins.push_back(std::move(pin));
    }
    return pins;
}

template <typename TrackId>
struct LiveTrackDescriptor
{
    TrackId id{};
    std::string name;   // UTF-8
    int orderIndex{0};
};

/** 按上面的保守规则把记录解析到存活轨道；未解析的记录静默丢弃。输出按存活轨道顺序。 */
template <typename TrackId>
std::vector<std::pair<TrackId, TrackPinState>> resolvePersistedPins(
    const std::vector<PersistedTrackPin>& saved,
    const std::vector<LiveTrackDescriptor<TrackId>>& live)
{
    std::vector<int> savedForLive(live.size(), -1);
    std::vector<bool> savedUsed(saved.size(), false);

    // 1. 名称 + 顺序号完全一致
    for (std::size_t s = 0; s < saved.size(); ++s) {
        for (std::size_t l = 0; l < live.size(); ++l) {
            if (savedForLive[l] < 0 && live[l].name == saved[s].name
                && live[l].orderIndex == saved[s].orderIndex) {
                savedForLive[l] = static_cast<int>(s);
                savedUsed[s] = true;
                break;
            }
        }
    }

    // 2. 仅名称：名称非空且两侧各唯一（宿主插入/删除轨道导致顺序号漂移）
    for (std::size_t s = 0; s < saved.size(); ++s) {
        if (savedUsed[s] || saved[s].name.empty())
            continue;
        int savedWithName = 0;
        for (std::size_t o = 0; o < saved.size(); ++o)
            if (!savedUsed[o] && saved[o].name == saved[s].name)
                ++savedWithName;
        int candidate = -1;
        int liveWithName = 0;
        for (std::size_t l = 0; l < live.size(); ++l) {
            if (live[l].name != saved[s].name)
                continue;
            ++liveWithName;
            if (savedForLive[l] < 0)
                candidate = static_cast<int>(l);
        }
        if (savedWithName == 1 && liveWithName == 1 && candidate >= 0) {
            savedForLive[static_cast<std::size_t>(candidate)] = static_cast<int>(s);
            savedUsed[s] = true;
        }
    }

    std::vector<std::pair<TrackId, TrackPinState>> resolved;
    for (std::size_t l = 0; l < live.size(); ++l)
        if (savedForLive[l] >= 0)
            resolved.emplace_back(live[l].id, saved[static_cast<std::size_t>(savedForLive[l])].pin);
    return resolved;
}

} // namespace OpenTune::AraTrackListModel
