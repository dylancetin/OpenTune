// Adapted from PitchNet's TrackListPanel (https://github.com/SessionLoops/PitchNet,
// commit 7fe05a4f), Copyright (C) PitchNet contributors, GNU AGPL-3.0. See the header
// for the list of changes. OpenTune is distributed under the same licence.

#include "Plugin/AraTrackListPanel.h"

#include "UI/UIColors.h"
#include "Utils/LocalizationManager.h"

namespace OpenTune::PluginUI {

namespace {

constexpr float kRowCorner = 6.0f;
constexpr float kBorderThickness = 1.5f;
constexpr float kInactiveBorderAlpha = 0.35f;
constexpr int kColourBarWidth = 4;

juce::String fallbackTrackName(int index)
{
    return Loc::format(LOC_RAW("Track {0}"), juce::String(index + 1));
}

juce::String sharedContentWarningText()
{
    return LOC_RAW("Shares audio with the active track - edits apply to both");
}

juce::Path makePinGlyph(juce::Rectangle<float> area)
{
    // 图钉：帽 + 锥形身 + 针，整体右倾。
    juce::Path pin;
    pin.addRoundedRectangle(-3.2f, -9.0f, 6.4f, 4.0f, 1.2f);
    pin.addRectangle(-2.0f, -5.4f, 4.0f, 3.2f);
    pin.addTriangle(-5.4f, -2.2f, 5.4f, -2.2f, 0.0f, 2.6f);
    pin.addRectangle(-0.6f, 2.0f, 1.2f, 7.0f);
    const float scale = juce::jmin(area.getWidth(), area.getHeight()) / 20.0f;
    pin.applyTransform(juce::AffineTransform::rotation(0.55f)
                           .scaled(scale)
                           .translated(area.getCentreX(), area.getCentreY()));
    return pin;
}

} // namespace

// ---------------------------------------------------------------------------
// RowButton：整行即按钮（Tab 可达、读屏读作按钮），单击切换编辑到该轨道。
// ---------------------------------------------------------------------------
class AraTrackListPanel::RowButton : public juce::Button
{
public:
    RowButton(AraTrackListPanel& owner, int index)
        : juce::Button({}), owner_(owner), index_(index)
    {
        setWantsKeyboardFocus(true);
        setTriggeredOnMouseDown(false);
    }

    void setRow(const Row& row, const juce::String& status)
    {
        row_ = row;
        status_ = status;
        setTitle(row.name);
        setDescription(row.sharesActiveContent ? status + ". " + sharedContentWarningText() : status);
        setTooltip(AraTrackListPanel::tooltipFor(row));
        // 活动行不可点击（已经在编辑），但仍绘制。
        setEnabled(!row.isActive);
        repaint();
    }

    void mouseDown(const juce::MouseEvent& e) override
    {
        if (e.mods.isPopupMenu()) {
            if (!row_.isActive)
                owner_.showPinMenu(index_);
            return;
        }
        juce::Button::mouseDown(e);
    }

    void paintButton(juce::Graphics& g, bool highlighted, bool down) override
    {
        const auto bounds = getLocalBounds().toFloat().reduced(kBorderThickness * 0.5f);
        const auto colour = row_.colour;

        if (row_.isActive) {
            g.setColour(UIColors::backgroundLight.withAlpha(0.85f));
            g.fillRoundedRectangle(bounds, kRowCorner);
        } else if (highlighted || down) {
            g.setColour(UIColors::buttonHover.withAlpha(down ? 0.45f : 0.3f));
            g.fillRoundedRectangle(bounds, kRowCorner);
        }

        g.setColour(row_.isActive ? colour : colour.withAlpha(kInactiveBorderAlpha));
        g.drawRoundedRectangle(bounds, kRowCorner, kBorderThickness);

        // 左侧轨道色条：钉选或活动时实色，否则半透明。
        const bool shown = row_.isActive || row_.pin != TrackPinState::None;
        auto bar = bounds.reduced(5.0f, 8.0f).withWidth(static_cast<float>(kColourBarWidth));
        g.setColour(shown ? colour : colour.withAlpha(0.4f));
        g.fillRoundedRectangle(bar, 2.0f);

        auto textArea = getLocalBounds().reduced(6, 4);
        textArea.removeFromLeft(kColourBarWidth + 10);
        textArea.removeFromRight(kPinButtonSize + 4); // 钉选按钮的位置

        const bool hasStatus = status_.isNotEmpty();
        auto nameArea = hasStatus ? textArea.removeFromTop(textArea.getHeight() / 2 + 2) : textArea;
        g.setFont(UIColors::getUIFontExact(13.0f, row_.isActive ? juce::Font::bold : juce::Font::plain));
        g.setColour(row_.isActive ? colour.brighter(0.35f)
                                  : (shown ? UIColors::textPrimary : UIColors::textSecondary));
        g.drawFittedText(row_.name, nameArea, juce::Justification::centredLeft, 1, 0.85f);

        if (hasStatus && row_.sharesActiveContent) {
            // 共享音频提示：状态行前的琥珀色小圆点（详细说明在 tooltip / 无障碍描述里）。
            const auto marker = textArea.removeFromLeft(10).toFloat().withSizeKeepingCentre(6.0f, 6.0f);
            g.setColour(UIColors::statusProcessing);
            g.fillEllipse(marker);
            textArea.removeFromLeft(2);
        }

        if (hasStatus) {
            g.setFont(UIColors::getUIFontExact(11.0f));
            const bool busy = row_.analysis.isAnalysing();
            const bool failed = !busy && row_.analysis.failedRegions > 0 && row_.pin != TrackPinState::None;
            g.setColour(busy ? UIColors::statusProcessing
                             : failed ? UIColors::statusError : UIColors::textSecondary);
            g.drawFittedText(status_, textArea, juce::Justification::centredLeft, 1, 0.85f);
        }

        if (hasKeyboardFocus(false)) {
            g.setColour(UIColors::accent.withAlpha(0.9f));
            g.drawRoundedRectangle(bounds.reduced(2.0f), kRowCorner - 1.0f, 1.0f);
        }
    }

private:
    AraTrackListPanel& owner_;
    int index_;
    Row row_;
    juce::String status_;
};

// ---------------------------------------------------------------------------
// PinButton：单击在 不显示 ↔ 参考 之间切换；右键菜单可选 "可编辑"（phase 2 预留）。
// ---------------------------------------------------------------------------
class AraTrackListPanel::PinButton : public juce::Button
{
public:
    PinButton(AraTrackListPanel& owner, int index)
        : juce::Button({}), owner_(owner), index_(index)
    {
        setWantsKeyboardFocus(true);
        // 读屏读作切换按钮（按下 = 在编辑器中显示）；状态由编辑器回写，不自行翻转。
        setToggleable(true);
        setClickingTogglesState(false);
        onClick = [this] {
            if (index_ >= static_cast<int>(owner_.rows_.size()))
                return;
            const auto& row = owner_.rows_[static_cast<size_t>(index_)];
            if (row.isActive || owner_.onPinStateRequested == nullptr)
                return;
            owner_.onPinStateRequested(row.key, AraTrackListModel::nextPinStateOnClick(row.pin));
        };
    }

    void setRow(const Row& row)
    {
        row_ = row;
        setVisible(!row.isActive);
        setToggleState(row.pin != TrackPinState::None, juce::dontSendNotification);
        setTitle(Loc::format(LOC_RAW("Show {0} in the editor"), row.name));
        setTooltip(LOC_RAW("Show this track's notes in the editor (right-click for more)"));
        repaint();
    }

    void mouseDown(const juce::MouseEvent& e) override
    {
        if (e.mods.isPopupMenu()) {
            owner_.showPinMenu(index_);
            return;
        }
        juce::Button::mouseDown(e);
    }

    void paintButton(juce::Graphics& g, bool highlighted, bool down) override
    {
        auto area = getLocalBounds().toFloat().reduced(2.0f);
        if (highlighted || down) {
            g.setColour(UIColors::buttonHover.withAlpha(down ? 0.55f : 0.35f));
            g.fillEllipse(area);
        }
        const auto glyph = makePinGlyph(area.reduced(2.0f));
        switch (row_.pin) {
            case TrackPinState::None:
                g.setColour(UIColors::textDisabled);
                g.strokePath(glyph, juce::PathStrokeType(1.1f));
                break;
            case TrackPinState::Visible:
                g.setColour(row_.colour.withMultipliedSaturation(0.75f).brighter(0.2f));
                g.fillPath(glyph);
                break;
            case TrackPinState::Editable:
                g.setColour(row_.colour.brighter(0.3f));
                g.fillPath(glyph);
                g.setColour(UIColors::accent);
                g.drawEllipse(area.reduced(0.5f), 1.4f);
                break;
        }
        if (hasKeyboardFocus(false)) {
            g.setColour(UIColors::accent.withAlpha(0.9f));
            g.drawEllipse(area, 1.0f);
        }
    }

private:
    AraTrackListPanel& owner_;
    int index_;
    Row row_;
};

// ---------------------------------------------------------------------------
// CollapseButton：标题栏上的折叠/展开箭头。
// ---------------------------------------------------------------------------
class AraTrackListPanel::CollapseButton : public juce::Button
{
public:
    explicit CollapseButton(AraTrackListPanel& owner)
        : juce::Button({}), owner_(owner)
    {
        setWantsKeyboardFocus(true);
        onClick = [this] {
            owner_.setCollapsed(!owner_.collapsed_);
            if (owner_.onCollapsedChanged)
                owner_.onCollapsedChanged(owner_.collapsed_);
        };
    }

    void refresh()
    {
        const auto label = owner_.collapsed_ ? LOC_RAW("Expand track list") : LOC_RAW("Collapse track list");
        setTitle(label);
        setTooltip(label);
        repaint();
    }

    void paintButton(juce::Graphics& g, bool highlighted, bool down) override
    {
        auto area = getLocalBounds().toFloat().reduced(3.0f);
        if (highlighted || down || hasKeyboardFocus(false)) {
            g.setColour(UIColors::buttonHover.withAlpha(down ? 0.55f : 0.35f));
            g.fillRoundedRectangle(area, 4.0f);
        }
        // 展开态箭头朝左（收起），折叠态朝右（展开）。
        const float direction = owner_.collapsed_ ? 0.0f : juce::MathConstants<float>::pi;
        juce::Path arrow;
        arrow.addTriangle(-3.0f, -5.0f, -3.0f, 5.0f, 4.0f, 0.0f);
        arrow.applyTransform(juce::AffineTransform::rotation(direction)
                                 .translated(area.getCentreX(), area.getCentreY()));
        g.setColour(UIColors::textSecondary);
        g.fillPath(arrow);
    }

private:
    AraTrackListPanel& owner_;
};

// ---------------------------------------------------------------------------

AraTrackListPanel::AraTrackListPanel()
{
    setOpaque(false);
    setTitle(LOC(kTracks));
    setFocusContainerType(juce::Component::FocusContainerType::focusContainer);
    collapseButton_ = std::make_unique<CollapseButton>(*this);
    addAndMakeVisible(*collapseButton_);
    collapseButton_->refresh();
}

AraTrackListPanel::~AraTrackListPanel() = default;

juce::String AraTrackListPanel::statusTextFor(const Row& row) const
{
    if (row.isActive)
        return LOC_RAW("Now editing");
    if (row.pin == TrackPinState::None)
        return {};
    const auto& a = row.analysis;
    if (a.isAnalysing())
        return Loc::format(LOC_RAW("Analysing {0}/{1}"), juce::String(a.readyRegions),
                           juce::String(a.totalRegions));
    if (a.failedRegions > 0)
        return LOC_RAW("Analysis failed");
    return row.pin == TrackPinState::Editable ? LOC_RAW("Editable (preview)") : LOC_RAW("Reference");
}

juce::String AraTrackListPanel::tooltipFor(const Row& row)
{
    if (row.isActive)
        return {};
    juce::String tip = LOC_RAW("Click to edit this track");
    if (row.sharesActiveContent)
        tip << "\n" << sharedContentWarningText();
    return tip;
}

void AraTrackListPanel::setRows(std::vector<Row> rows)
{
    for (size_t i = 0; i < rows.size(); ++i)
        if (rows[i].name.isEmpty())
            rows[i].name = fallbackTrackName(static_cast<int>(i));

    if (rows == rows_)
        return;

    const bool countChanged = rows.size() != rows_.size();
    rows_ = std::move(rows);
    if (countChanged)
        rebuildRowComponents();
    updateRowComponents();
    if (countChanged)
        resized();
    repaint();
}

void AraTrackListPanel::setCollapsed(bool collapsed)
{
    if (collapsed_ == collapsed)
        return;
    collapsed_ = collapsed;
    collapseButton_->refresh();
    resized();
    repaint();
}

void AraTrackListPanel::refreshLocalizedText()
{
    setTitle(LOC(kTracks));
    collapseButton_->refresh();
    updateRowComponents();
    repaint();
}

void AraTrackListPanel::rebuildRowComponents()
{
    for (auto& button : rowButtons_)
        removeChildComponent(button.get());
    for (auto& button : pinButtons_)
        removeChildComponent(button.get());
    rowButtons_.clear();
    pinButtons_.clear();

    for (size_t i = 0; i < rows_.size(); ++i) {
        auto row = std::make_unique<RowButton>(*this, static_cast<int>(i));
        row->onClick = [this, i] {
            if (i < rows_.size() && !rows_[i].isActive && onTrackActivationRequested)
                onTrackActivationRequested(rows_[i].key);
        };
        addAndMakeVisible(*row);
        auto pin = std::make_unique<PinButton>(*this, static_cast<int>(i));
        addAndMakeVisible(*pin);
        rowButtons_.push_back(std::move(row));
        pinButtons_.push_back(std::move(pin));
    }
}

void AraTrackListPanel::updateRowComponents()
{
    for (size_t i = 0; i < rows_.size() && i < rowButtons_.size(); ++i) {
        rowButtons_[i]->setRow(rows_[i], statusTextFor(rows_[i]));
        pinButtons_[i]->setRow(rows_[i]);
        rowButtons_[i]->setVisible(!collapsed_);
        pinButtons_[i]->setVisible(!collapsed_ && !rows_[i].isActive);
    }
}

void AraTrackListPanel::showPinMenu(int rowIndex)
{
    if (rowIndex < 0 || rowIndex >= static_cast<int>(rows_.size()))
        return;
    const auto row = rows_[static_cast<size_t>(rowIndex)];
    if (row.isActive)
        return;

    juce::PopupMenu menu;
    menu.addSectionHeader(row.name);
    menu.addItem(1, LOC_RAW("Edit this track"));
    menu.addSeparator();
    menu.addItem(2, LOC_RAW("Hide in editor"), true, row.pin == TrackPinState::None);
    menu.addItem(3, LOC_RAW("Show as reference"), true, row.pin == TrackPinState::Visible);
    menu.addItem(4, LOC_RAW("Show as editable (preview, read-only for now)"), true,
                 row.pin == TrackPinState::Editable);

    juce::Component* target = rowIndex < static_cast<int>(pinButtons_.size())
        ? static_cast<juce::Component*>(pinButtons_[static_cast<size_t>(rowIndex)].get())
        : this;
    juce::Component::SafePointer<AraTrackListPanel> safeThis(this);
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(target),
                       [safeThis, key = row.key](int result) {
                           if (safeThis == nullptr || result == 0)
                               return;
                           if (result == 1) {
                               if (safeThis->onTrackActivationRequested)
                                   safeThis->onTrackActivationRequested(key);
                               return;
                           }
                           const auto state = result == 2 ? TrackPinState::None
                                            : result == 3 ? TrackPinState::Visible
                                                          : TrackPinState::Editable;
                           if (safeThis->onPinStateRequested)
                               safeThis->onPinStateRequested(key, state);
                       });
}

juce::Rectangle<int> AraTrackListPanel::contentBounds() const
{
    return getLocalBounds().reduced(kPanelInset);
}

void AraTrackListPanel::resized()
{
    auto area = contentBounds();
    auto header = area.removeFromTop(kHeaderHeight);
    if (collapsed_)
        collapseButton_->setBounds(header.withSizeKeepingCentre(juce::jmin(24, header.getWidth()), 24));
    else
        collapseButton_->setBounds(header.removeFromRight(24).withSizeKeepingCentre(24, 24));

    area.reduce(4, 4);
    for (size_t i = 0; i < rowButtons_.size(); ++i) {
        auto rowBounds = area.removeFromTop(kRowHeight);
        area.removeFromTop(kRowGap);
        rowButtons_[i]->setBounds(rowBounds);
        pinButtons_[i]->setBounds(rowBounds.removeFromRight(kPinButtonSize + 8)
                                      .withSizeKeepingCentre(kPinButtonSize, kPinButtonSize));
        rowButtons_[i]->setVisible(!collapsed_);
        pinButtons_[i]->setVisible(!collapsed_ && !rows_[i].isActive);
        pinButtons_[i]->toFront(false);
    }
}

void AraTrackListPanel::paint(juce::Graphics& g)
{
    const auto& style = UIColors::currentThemeStyle();
    const auto themeId = UIColors::currentThemeId();
    const auto bounds = contentBounds().toFloat();
    const float radius = juce::jmin(style.panelRadius, 10.0f);

    UIColors::drawShadow(g, bounds);
    if (themeId == ThemeId::Overdose)
        UIColors::fillOverdosePanelBackground(g, bounds, radius);
    else if (themeId == ThemeId::Aurora)
        UIColors::fillAuroraSidebarShell(g, bounds, radius);
    else
        UIColors::fillPanelBackground(g, bounds, radius);
    if (themeId == ThemeId::Aurora)
        UIColors::drawAuroraSidebarShellFrame(g, bounds, radius);

    auto header = contentBounds().removeFromTop(kHeaderHeight);
    if (collapsed_) {
        // 折叠态：标题下方每条轨道一个色点（活动轨道带环，钉选轨道实心）。
        auto dots = contentBounds().withTrimmedTop(kHeaderHeight + 6);
        for (const auto& row : rows_) {
            if (dots.getHeight() < 14)
                break;
            const auto dot = dots.removeFromTop(16).toFloat().withSizeKeepingCentre(9.0f, 9.0f);
            const bool shown = row.isActive || row.pin != TrackPinState::None;
            g.setColour(shown ? row.colour : row.colour.withAlpha(0.35f));
            g.fillEllipse(dot);
            if (row.isActive) {
                g.setColour(UIColors::textPrimary);
                g.drawEllipse(dot.expanded(2.5f), 1.2f);
            }
            dots.removeFromTop(4);
        }
        return;
    }

    g.setColour(UIColors::textSecondary);
    g.setFont(UIColors::getUIFontExact(13.0f, juce::Font::bold));
    g.drawFittedText(LOC(kTracks), header.withTrimmedLeft(12).withTrimmedRight(28),
                     juce::Justification::centredLeft, 1);
}

} // namespace OpenTune::PluginUI
