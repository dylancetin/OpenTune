#pragma once

/**
 * ARA 轨道列表侧栏（插件编辑器，ghost tracks）。
 *
 * 每个 ARA region sequence（宿主轨道）一行，按宿主顺序。活动轨道（当前编辑的 region
 * 所在轨道）填充高亮、名称用轨道色；其余轨道带钉选按钮：
 *   - 单击钉选：显示为只读参考（Reference）；再次单击取消；
 *   - 右键菜单：隐藏 / 显示为参考 / 显示为可编辑（Editable，phase 2 预留，当前同样只读）。
 * 单击非活动轨道的名称切换编辑到该轨道。钉选轨道分析未完成时行上显示 "分析中…"。
 *
 * 面板只负责呈现与发出意图；轨道枚举、钉选簿记和 ARA 对象生命周期都在 PluginEditor。
 *
 * Adapted from PitchNet's TrackListPanel (Source/UI/TrackListPanel.{h,cpp},
 * https://github.com/SessionLoops/PitchNet, commit 7fe05a4f), Copyright (C) PitchNet
 * contributors, licensed under the GNU Affero General Public License v3.0 — the same
 * licence as OpenTune. Changes: OpenTune theme colours and fonts, juce::Button rows for
 * keyboard/screen-reader access, two-level pin state, analysis status, collapsible layout.
 */

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <memory>
#include <vector>

#include "Plugin/AraTrackListModel.h"

namespace OpenTune::PluginUI {

class AraTrackListPanel : public juce::Component
{
public:
    using TrackPinState = AraTrackListModel::TrackPinState;

    struct Row
    {
        juce::String key;              // 不透明的会话内轨道标识
        juce::String name;
        juce::Colour colour;
        bool isActive{false};
        TrackPinState pin{TrackPinState::None};
        AraTrackListModel::TrackAnalysisProgress analysis;
        // 钉选轨道与活动内容共享音频（同一 ContentKey）：这些 region 不作为 ghost 显示，
        // 对活动内容的编辑同时作用于它。行上显示提示标记与 tooltip。
        bool sharesActiveContent{false};

        bool operator==(const Row& other) const noexcept
        {
            return key == other.key && name == other.name && colour == other.colour
                && isActive == other.isActive && pin == other.pin
                && sharesActiveContent == other.sharesActiveContent
                && analysis.totalRegions == other.analysis.totalRegions
                && analysis.readyRegions == other.analysis.readyRegions
                && analysis.pendingRegions == other.analysis.pendingRegions
                && analysis.failedRegions == other.analysis.failedRegions;
        }
        bool operator!=(const Row& other) const noexcept { return !(*this == other); }
    };

    AraTrackListPanel();
    ~AraTrackListPanel() override;

    /** 替换行；内容不变时不做任何事。 */
    void setRows(std::vector<Row> rows);
    const std::vector<Row>& getRows() const noexcept { return rows_; }

    void setCollapsed(bool collapsed);
    bool isCollapsed() const noexcept { return collapsed_; }

    void refreshLocalizedText();

    void paint(juce::Graphics& g) override;
    void resized() override;

    /** 用户请求切换编辑到该轨道（非活动行被单击）。 */
    std::function<void(const juce::String& trackKey)> onTrackActivationRequested;
    /** 用户修改了钉选状态。 */
    std::function<void(const juce::String& trackKey, TrackPinState newState)> onPinStateRequested;
    /** 用户折叠/展开了面板。 */
    std::function<void(bool collapsed)> onCollapsedChanged;

    static constexpr int kExpandedWidth = 176;
    static constexpr int kCollapsedWidth = 30;

private:
    class RowButton;
    class PinButton;
    class CollapseButton;

    void rebuildRowComponents();
    void updateRowComponents();
    void showPinMenu(int rowIndex);
    juce::String statusTextFor(const Row& row) const;
    static juce::String tooltipFor(const Row& row);
    juce::Rectangle<int> contentBounds() const;

    std::vector<Row> rows_;
    std::vector<std::unique_ptr<RowButton>> rowButtons_;
    std::vector<std::unique_ptr<PinButton>> pinButtons_;
    std::unique_ptr<CollapseButton> collapseButton_;
    bool collapsed_{false};

    static constexpr int kHeaderHeight = 30;
    static constexpr int kRowHeight = 44;
    static constexpr int kRowGap = 6;
    static constexpr int kPinButtonSize = 24;
    static constexpr int kPanelInset = 6;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(AraTrackListPanel)
};

} // namespace OpenTune::PluginUI
