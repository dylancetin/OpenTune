#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <memory>
#include <utility>
#include <vector>

#include "Utils/LocalizationManager.h"
#include "Utils/ScreenReaderAnnouncer.h"
#include "Standalone/UI/AuroraLookAndFeel.h"
#include "Standalone/UI/OpenTuneLookAndFeel.h"
#include "Standalone/UI/UIColors.h"

namespace OpenTune {

// 包装页面使其可滚动：Viewport 填满 tab 区域，内部页面保持内容高度。
// Content width follows the visible width (minus the vertical scroll bar when it is needed, so
// no horizontal bar appears just because of it); content height is the page's preferred height,
// so a page taller than the tab area scrolls instead of being clipped.
class ScrollablePage : public juce::Viewport
{
public:
    // Below this width the page scrolls horizontally instead of squeezing its fixed-width rows.
    static constexpr int kMinContentWidth = 420;

    explicit ScrollablePage(std::unique_ptr<juce::Component> content, int contentHeight)
    {
        setScrollBarThickness(8);
        // Accessibility: the viewport itself took Tab focus (NVDA: "unknown")
        // and the scroll bars are mouse-only. Page controls stay reachable.
        setWantsKeyboardFocus(false);
        getVerticalScrollBar().setAccessible(false);
        getHorizontalScrollBar().setAccessible(false);
        // setViewedComponent 将 content 放入内部 contentHolder
        // content 保持自身高度，viewport 自动提供滚动
        contentHeight_ = juce::jmax(0, contentHeight);
        content_ = std::move(content);
        setViewedComponent(content_.get(), false);
        content_->setSize(kMinContentWidth, contentHeight_); // 初始宽度，resized 时会更新
    }

    /** For pages whose height changes at runtime (e.g. the audio device page when the number
        of output channels changes). Relays the page out at the new height. */
    void setContentHeight(int newHeight)
    {
        newHeight = juce::jmax(0, newHeight);
        if (newHeight == contentHeight_)
            return;
        contentHeight_ = newHeight;
        layoutContent();
    }

    void resized() override
    {
        juce::Viewport::resized();
        layoutContent();
    }

private:
    void layoutContent()
    {
        if (content_ == nullptr)
            return;
        const bool needsVerticalBar = contentHeight_ > getHeight();
        const int visibleWidth = getWidth() - (needsVerticalBar ? getScrollBarThickness() : 0);
        content_->setSize(juce::jmax(kMinContentWidth, visibleWidth), contentHeight_);
    }

    std::unique_ptr<juce::Component> content_;
    int contentHeight_ = 0;
};

class TabbedPreferencesDialog : public juce::Component
{
public:
    struct PageSpec {
        juce::String title;
        std::unique_ptr<juce::Component> content;
        int totalHeight = 0; // 内容总高度，用于判断是否需要滚动
    };

    explicit TabbedPreferencesDialog(std::vector<PageSpec> pages)
    {
        applyCurrentLookAndFeel();

        addAndMakeVisible(tabbedComponent_);
        tabbedComponent_.setColour(juce::TabbedComponent::backgroundColourId, UIColors::backgroundDark);
        tabbedComponent_.setColour(juce::TabbedButtonBar::tabOutlineColourId, UIColors::panelBorder);
        tabbedComponent_.setTabBarDepth(kTabBarDepth);

        for (auto& page : pages) {
            jassert(page.content != nullptr);
            if (page.content == nullptr) {
                continue;
            }

            nameControlsByPrecedingLabels(*page.content);
            tallestPageHeight_ = juce::jmax(tallestPageHeight_, page.totalHeight);

            // 统一包装为可滚动：内容比视口矮时滚动条不出现，比视口高时自动出现
            auto* scrollable = new ScrollablePage(std::move(page.content), page.totalHeight);
            tabbedComponent_.addTab(page.title, UIColors::backgroundDark, scrollable, true);
        }

        // Accessibility: tab buttons do not take focus by default, so Tab skipped them.
        // Only the current tab is a Tab stop; arrows move between tabs (see keyPressed).
        auto& tabBar = tabbedComponent_.getTabbedButtonBar();
        updateTabStops();
        // The tab bar acted as a keyboard focus container: Tab cycled through the tab buttons
        // only and never reached the page or the Close button.
        tabBar.setFocusContainerType(juce::Component::FocusContainerType::none);
        tabbedComponent_.setFocusContainerType(juce::Component::FocusContainerType::none);
        // On a tab change JUCE moves focus into the new page (toFront(true)), and the tab name
        // announced after that cut off NVDA reading the page's first control, so it sounded as
        // if focus stayed on the tab (user test). Keep focus on the tab button instead, as in
        // Windows tab dialogs: its focus speech names the tab, and Tab goes on into the page.
        tabbedComponent_.onTabChanged = [this](const juce::String& name) {
            updateTabStops();
            auto& bar = tabbedComponent_.getTabbedButtonBar();
            auto* tabButton = bar.getTabButton(bar.getCurrentTabIndex());
            if (tabButton == nullptr || !tabButton->isShowing())
                return;
            if (tabButton->hasKeyboardFocus(false))
                a11y::announce(*this, name);   // focus did not move: no focus speech to rely on
            else
                tabButton->grabKeyboardFocus();
        };

        // Sliders on the pages: Tab lands in the value box editor, which has no name.
        for (int i = 0; i < tabbedComponent_.getNumTabs(); ++i)
            if (auto* page = tabbedComponent_.getTabContentComponent(i))
                addSliderEditorNamers(*page);

        closeButton_.setButtonText(LOC(kClose));
        closeButton_.setColour(juce::TextButton::buttonColourId, UIColors::accent);
        closeButton_.setColour(juce::TextButton::textColourOffId, UIColors::textPrimary);
        closeButton_.onClick = [this] { closeDialog(); };
        addAndMakeVisible(closeButton_);
    }

    ~TabbedPreferencesDialog() override
    {
        setLookAndFeel(nullptr);
    }

    void paint(juce::Graphics& g) override
    {
        g.fillAll(UIColors::backgroundDark);
    }

    void resized() override
    {
        // The button row is taken first so it stays visible at any height; the tabs (and their
        // scrollable pages) get whatever is left.
        auto bounds = getLocalBounds().reduced(kOuterPadding);
        auto buttonRow = bounds.removeFromBottom(juce::jmin(kButtonRowHeight, bounds.getHeight()));
        tabbedComponent_.setBounds(bounds);
        closeButton_.setBounds(buttonRow.removeFromRight(96).withTrimmedTop(6));
    }

    /** Content height that shows the tallest page without scrolling, capped so the dialog does
        not open needlessly tall. The window is still clamped to the screen when it is created. */
    int getPreferredHeight() const noexcept
    {
        const int chrome = 2 * kOuterPadding + kButtonRowHeight + kTabBarDepth + 8; // + tab outline slack
        return juce::jlimit(kMinHeight, kMaxPreferredHeight, chrome + tallestPageHeight_);
    }

    /** Creates the preferences window (not yet modal) centred on `anchor` and sized to fit the
        screen area around it. Used by both the standalone and the plugin editor.

        - macOS: native title bar, so the window resizes from any edge and can be moved like any
          other macOS window (the borderless JUCE window only had an 18 px corner grip, and no
          title bar to drag it by).
        - Windows / Linux: themed borderless window with the bottom-right corner resizer.

        In both cases the initial size never exceeds the display's user area (which excludes the
        macOS menu bar and Dock / the Windows taskbar) minus the native frame and a margin, and
        the window has minimum size limits. If the window is ever added to a parent component
        (embedded in an editor) it is kept inside that parent instead. */
    static std::unique_ptr<juce::DialogWindow> createWindow(std::vector<PageSpec> pages,
                                                            const juce::String& title,
                                                            juce::Component* anchor)
    {
        auto content = std::make_unique<TabbedPreferencesDialog>(std::move(pages));
        const int preferredWidth = kPreferredWidth;
        const int preferredHeight = content->getPreferredHeight();
        content->setSize(preferredWidth, preferredHeight); // provisional; fitted below

        juce::DialogWindow::LaunchOptions options;
        options.content.setOwned(content.release());
        options.dialogTitle = title;
        options.dialogBackgroundColour = UIColors::backgroundDark;
        options.escapeKeyTriggersCloseButton = true;
        options.useNativeTitleBar = kUseNativeTitleBar;
        options.resizable = true;
        // With a native title bar the OS frame does the resizing (the JUCE corner would be hidden).
        options.useBottomRightCornerResizer = !kUseNativeTitleBar;
        // 独立弹窗以 transformed content root 为锚点（与 VST3 版一致，§7.4）。
        options.componentToCentreAround = anchor;

        std::unique_ptr<juce::DialogWindow> window(options.create());
        fitWindowToAvailableArea(*window, anchor, preferredWidth, preferredHeight);
        return window;
    }

    /** 非原生标题栏时移除 DialogWindow 默认标题栏，仅保留主题内容 */
    void parentHierarchyChanged() override
    {
        if (auto* dialogWindow = findParentComponentOfClass<juce::DialogWindow>())
        {
            if (! dialogWindow->isUsingNativeTitleBar())
            {
                const int contentWidth = getWidth();
                const int contentHeight = getHeight();
                dialogWindow->setTitleBarHeight(0);
                dialogWindow->setContentComponentSize(contentWidth, contentHeight);
            }

            // Accessibility: on open, focus sat on the bare window rather than a control.
            // Move it to the selected tab once the window is on screen.
            juce::Component::SafePointer<TabbedPreferencesDialog> safeThis(this);
            juce::Timer::callAfterDelay(100, [safeThis] {
                if (safeThis == nullptr)
                    return;
                auto& bar = safeThis->tabbedComponent_.getTabbedButtonBar();
                if (auto* tabButton = bar.getTabButton(bar.getCurrentTabIndex()))
                    if (tabButton->isShowing())
                        tabButton->grabKeyboardFocus();
            });
        }
    }

    // Ctrl+Tab / Ctrl+Shift+Tab switch to the next / previous tab, as in Windows dialogs.
    bool keyPressed(const juce::KeyPress& key) override
    {
        const auto mods = key.getModifiers();
        // JUCE buttons react to Space through key-state polling, which does not work inside
        // REAPER (NVDA user: Space did not toggle a check box, Enter did). Press the focused
        // button ourselves.
        if (key.getKeyCode() == juce::KeyPress::spaceKey && !mods.isAnyModifierKeyDown()) {
            auto* focused = juce::Component::getCurrentlyFocusedComponent();
            if (auto* button = dynamic_cast<juce::Button*>(focused); button != nullptr && isParentOf(button)) {
                button->triggerClick();
                return true;
            }
        }
        // On a tab button: Up/Left go to the previous tab, Down/Right to the next one (Up/Down
        // as in REAPER's preferences tree, which the user expects), Home/End to the first /
        // last one. No wrap-around: at the ends nothing happens, as in other lists.
        if (!mods.isAnyModifierKeyDown()) {
            auto& bar = tabbedComponent_.getTabbedButtonBar();
            auto* focused = juce::Component::getCurrentlyFocusedComponent();
            const int keyCode = key.getKeyCode();
            const bool previousKey = keyCode == juce::KeyPress::upKey || keyCode == juce::KeyPress::leftKey;
            const bool nextKey = keyCode == juce::KeyPress::downKey || keyCode == juce::KeyPress::rightKey;
            if (focused != nullptr && bar.isParentOf(focused)
                && (previousKey || nextKey
                    || keyCode == juce::KeyPress::homeKey || keyCode == juce::KeyPress::endKey)) {
                const int count = tabbedComponent_.getNumTabs();
                const int current = tabbedComponent_.getCurrentTabIndex();
                int target = current;
                if (previousKey)                              target = current - 1;
                else if (nextKey)                             target = current + 1;
                else if (keyCode == juce::KeyPress::homeKey)  target = 0;
                else                                          target = count - 1;
                if (target >= 0 && target < count && target != current)
                    tabbedComponent_.setCurrentTabIndex(target);
                return true;
            }
        }
        if (key.getKeyCode() == juce::KeyPress::tabKey && mods.isCtrlDown() && !mods.isAltDown()) {
            const int count = tabbedComponent_.getNumTabs();
            if (count > 0) {
                const int step = mods.isShiftDown() ? count - 1 : 1;
                tabbedComponent_.setCurrentTabIndex((tabbedComponent_.getCurrentTabIndex() + step) % count);
            }
            return true;
        }
        return false;
    }

private:
#if JUCE_MAC
    static constexpr bool kUseNativeTitleBar = true;
#else
    static constexpr bool kUseNativeTitleBar = false;
#endif
    static constexpr int kOuterPadding = 16;
    static constexpr int kButtonRowHeight = 40;
    static constexpr int kTabBarDepth = 32;
    static constexpr int kPreferredWidth = 640;
    static constexpr int kMaxPreferredHeight = 720;
    static constexpr int kMinWidth = 480;
    static constexpr int kMinHeight = 300;
    static constexpr int kMaxWidth = 1600;
    static constexpr int kMaxHeight = 2400;
    static constexpr int kScreenMargin = 16;

    /** Desktop scale of the window relative to the global scale: the editor's UI zoom (and the host
        scale in plugins). DialogWindow's override is protected, so call it through Component. */
    static float getWindowScale(const juce::DialogWindow& window)
    {
        const auto& asComponent = static_cast<const juce::Component&>(window);
        return asComponent.getDesktopScaleFactor() / juce::Desktop::getInstance().getGlobalScaleFactor();
    }

    /** Area the window may occupy, in the window's own coordinate space (window bounds are the
        client area: the native frame, if any, lies outside them). */
    static juce::Rectangle<int> getAvailableArea(juce::DialogWindow& window, juce::Component* anchor)
    {
        if (auto* parent = window.getParentComponent())
            return parent->getLocalBounds().reduced(kScreenMargin);

        const auto& displays = juce::Desktop::getInstance().getDisplays();
        const juce::Displays::Display* display = nullptr;
        if (anchor != nullptr && !anchor->getScreenBounds().isEmpty())
            display = displays.getDisplayForRect(anchor->getScreenBounds());
        if (display == nullptr)
            display = displays.getPrimaryDisplay();
        if (display == nullptr)
            return {};

        // userArea is in global logical coordinates and excludes the macOS menu bar and Dock and
        // the Windows taskbar. The native frame (macOS title bar) is outside the window bounds.
        auto area = display->userArea;
        if (auto* peer = window.getPeer())
            if (const auto frame = peer->getFrameSizeIfPresent())
                area = (*frame).subtractedFrom(area);

        // The window is drawn at its desktop scale (the editor's UI zoom, and the host scale in
        // plugins), so its bounds are global coordinates divided by that scale (as JUCE's
        // TopLevelWindow::centreAroundComponent does).
        const float scale = getWindowScale(window);
        if (scale > 0.0f && !juce::approximatelyEqual(scale, 1.0f))
            area = (area.toFloat() / scale).getLargestIntegerWithin();

        return area.reduced(kScreenMargin);
    }

    static void fitWindowToAvailableArea(juce::DialogWindow& window, juce::Component* anchor,
                                         int preferredContentWidth, int preferredContentHeight)
    {
        // Installs the default constrainer first: on Windows/Linux this rebuilds the corner
        // resizer with it (so dragging respects the minimum size), and on macOS the native
        // window gets the same limits.
        window.setResizeLimits(kMinWidth, kMinHeight, kMaxWidth, kMaxHeight);

        const auto area = getAvailableArea(window, anchor);
        if (area.isEmpty())
            return;

        // On a screen smaller than the minimum size, the screen wins.
        const int minWidth = juce::jmin(kMinWidth, area.getWidth());
        const int minHeight = juce::jmin(kMinHeight, area.getHeight());
        window.setResizeLimits(minWidth, minHeight, kMaxWidth, kMaxHeight);

        const auto border = window.getContentComponentBorder();
        const int width = juce::jlimit(minWidth, area.getWidth(), preferredContentWidth + border.getLeftAndRight());
        const int height = juce::jlimit(minHeight, area.getHeight(), preferredContentHeight + border.getTopAndBottom());

        auto centre = area.getCentre();
        if (anchor != nullptr && !anchor->getScreenBounds().isEmpty()) {
            const auto globalCentre = anchor->localPointToGlobal(anchor->getLocalBounds().getCentre().toFloat());
            if (auto* parent = window.getParentComponent()) {
                centre = parent->getLocalPoint(nullptr, globalCentre).roundToInt();
            } else {
                const float scale = getWindowScale(window);
                centre = (scale > 0.0f ? globalCentre / scale : globalCentre).roundToInt();
            }
        }

        window.setBounds(juce::Rectangle<int>(width, height).withCentre(centre).constrainedWithin(area));
    }

    // Only the current tab button takes Tab focus, so Tab goes from it straight into the page.
    void updateTabStops()
    {
        auto& bar = tabbedComponent_.getTabbedButtonBar();
        for (int i = 0; i < bar.getNumTabs(); ++i)
            if (auto* tabButton = bar.getTabButton(i))
                tabButton->setWantsKeyboardFocus(i == bar.getCurrentTabIndex());
    }

    // Reports tab changes made by the user, for the focus handling above.
    class AnnouncingTabs final : public juce::TabbedComponent
    {
    public:
        AnnouncingTabs() : juce::TabbedComponent(juce::TabbedButtonBar::TabsAtTop) {}
        std::function<void(const juce::String&)> onTabChanged;

        void currentTabChanged(int, const juce::String& newTabName) override
        {
            if (onTabChanged != nullptr && isShowing())
                onTabChanged(newTabName);
        }
    };

    // Names the TextEditor that a slider's value box opens with the slider's title.
    // The value box is recreated on look-and-feel changes (e.g. theme switch), so the hook
    // is re-installed whenever the slider's children change.
    class SliderEditorNamer final : private juce::ComponentListener
    {
    public:
        explicit SliderEditorNamer(juce::Slider& slider) : slider_(&slider)
        {
            slider.addComponentListener(this);
            hookValueBox();
        }

        ~SliderEditorNamer() override
        {
            if (slider_ != nullptr)
                slider_->removeComponentListener(this);
        }

    private:
        void componentChildrenChanged(juce::Component&) override { hookValueBox(); }

        void hookValueBox()
        {
            if (slider_ == nullptr)
                return;
            for (auto* child : slider_->getChildren()) {
                if (auto* valueBox = dynamic_cast<juce::Label*>(child)) {
                    valueBox->onEditorShow = [valueBox] {
                        auto* editor = valueBox->getCurrentTextEditor();
                        auto* owner = valueBox->getParentComponent();
                        if (editor != nullptr && owner != nullptr)
                            editor->setTitle(owner->getTitle());
                    };
                }
            }
        }

        juce::Component::SafePointer<juce::Slider> slider_;
    };

    void addSliderEditorNamers(juce::Component& parent)
    {
        for (auto* child : parent.getChildren()) {
            if (auto* slider = dynamic_cast<juce::Slider*>(child))
                sliderEditorNamers_.push_back(std::make_unique<SliderEditorNamer>(*slider));
            else
                addSliderEditorNamers(*child);
        }
    }

    // Preference pages are laid out as "caption label, then control". JUCE exposes a label's
    // text twice (as name and value), while combo boxes and sliders get no name at all.
    // Move the caption into the control's title and hide the caption. Buttons with their own
    // changing text (shortcut binding, colour) get the caption as description instead.
    static void nameControlsByPrecedingLabels(juce::Component& page)
    {
        juce::Label* pendingLabel = nullptr;
        for (auto* child : page.getChildren()) {
            if (auto* label = dynamic_cast<juce::Label*>(child)) {
                pendingLabel = label;
                continue;
            }
            if (pendingLabel != nullptr && child->getTitle().isEmpty()) {
                const auto caption = pendingLabel->getText();
                auto* button = dynamic_cast<juce::Button*>(child);
                if (button != nullptr && button->getButtonText().isNotEmpty()) {
                    button->setDescription(caption);
                    pendingLabel->setAccessible(false);
                } else if (button != nullptr
                           || dynamic_cast<juce::ComboBox*>(child) != nullptr
                           || dynamic_cast<juce::Slider*>(child) != nullptr
                           || dynamic_cast<juce::TextEditor*>(child) != nullptr) {
                    child->setTitle(caption);
                    pendingLabel->setAccessible(false);
                }
            }
            pendingLabel = nullptr;
        }
    }

    void closeDialog()
    {
        if (closing_)
            return;

        closing_ = true;
        if (auto* window = findParentComponentOfClass<juce::DialogWindow>())
            window->exitModalState(0);
    }

    void applyCurrentLookAndFeel()
    {
        if (UIColors::currentThemeId() == ThemeId::Aurora) {
            setLookAndFeel(&auroraLookAndFeel_);
            return;
        }

        setLookAndFeel(&openTuneLookAndFeel_);
    }

    AnnouncingTabs tabbedComponent_;
    // Declared after tabbedComponent_ so they are destroyed first, while the sliders still exist.
    std::vector<std::unique_ptr<SliderEditorNamer>> sliderEditorNamers_;
    juce::TextButton closeButton_;
    OpenTuneLookAndFeel openTuneLookAndFeel_;
    AuroraLookAndFeel auroraLookAndFeel_;
    bool closing_ = false;
    int tallestPageHeight_ = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(TabbedPreferencesDialog)
};

} // namespace OpenTune
