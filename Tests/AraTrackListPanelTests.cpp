// ARA track list side panel: headless layout, intents and paint.
// Set OPENTUNE_TEST_ARTIFACT_DIR to also write the rendered panel as PNG files.

#include "Plugin/AraTrackListPanel.h"
#include "UI/UIColors.h"
#include "Utils/LocalizationManager.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <vector>

using namespace OpenTune;
using namespace OpenTune::PluginUI;
using TrackPinState = AraTrackListModel::TrackPinState;

namespace {

int failures = 0;

void check(bool ok, const char* message)
{
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++failures;
    }
}

std::vector<AraTrackListPanel::Row> sampleRows()
{
    std::vector<AraTrackListPanel::Row> rows(4);
    rows[0].key = "a"; rows[0].name = "Lead Vocal"; rows[0].colour = juce::Colour(0xFFE0533D); rows[0].isActive = true;
    rows[1].key = "b"; rows[1].name = "Harmony High"; rows[1].colour = juce::Colour(0xFF3DB2E0); rows[1].pin = TrackPinState::Visible;
    rows[1].analysis.totalRegions = 3; rows[1].analysis.readyRegions = 1; rows[1].analysis.pendingRegions = 2;
    rows[2].key = "c"; rows[2].name = "Harmony Low"; rows[2].colour = juce::Colour(0xFF7BD35A); rows[2].pin = TrackPinState::Editable;
    rows[2].analysis.totalRegions = 2; rows[2].analysis.readyRegions = 2;
    rows[3].key = "d"; rows[3].name = {}; rows[3].colour = juce::Colour(0xFFB07BE0); // fallback name
    return rows;
}

std::vector<juce::Button*> buttonsOf(juce::Component& parent)
{
    // Returned as [collapse, row0, pin0, row1, pin1, ...] regardless of z-order:
    // the collapse button is added first, pins are the toggleable buttons.
    std::vector<juce::Button*> all, rows, pins;
    for (auto* child : parent.getChildren())
        if (auto* button = dynamic_cast<juce::Button*>(child))
            all.push_back(button);
    if (all.empty())
        return all;
    std::vector<juce::Button*> ordered{ all.front() };
    for (size_t i = 1; i < all.size(); ++i)
        (all[i]->isToggleable() ? pins : rows).push_back(all[i]);
    for (size_t i = 0; i < rows.size() && i < pins.size(); ++i) {
        ordered.push_back(rows[i]);
        ordered.push_back(pins[i]);
    }
    return ordered;
}

int inkPixels(const juce::Image& image, juce::Rectangle<int> area, juce::Colour background)
{
    int count = 0;
    area = area.getIntersection(image.getBounds());
    for (int y = area.getY(); y < area.getBottom(); ++y)
        for (int x = area.getX(); x < area.getRight(); ++x) {
            const auto c = image.getPixelAt(x, y);
            if (std::abs(c.getRed() - background.getRed()) + std::abs(c.getGreen() - background.getGreen())
                    + std::abs(c.getBlue() - background.getBlue()) > 60)
                ++count;
        }
    return count;
}

juce::Image render(AraTrackListPanel& panel, const char* artifactName)
{
    juce::Image image(juce::Image::ARGB, panel.getWidth(), panel.getHeight(), true);
    {
        juce::Graphics g(image);
        g.fillAll(UIColors::backgroundDark);
        panel.paintEntireComponent(g, false);
    }
    if (const char* dir = std::getenv("OPENTUNE_TEST_ARTIFACT_DIR")) {
        const auto file = juce::File(juce::String::fromUTF8(dir)).getChildFile(artifactName);
        file.deleteFile();
        juce::FileOutputStream out(file);
        juce::PNGImageFormat png;
        if (out.openedOk())
            png.writeImageToStream(image.rescaled(image.getWidth() * 2, image.getHeight() * 2), out);
    }
    return image;
}

void testRowsIntentsAndPaint()
{
    AraTrackListPanel panel;
    panel.setSize(AraTrackListPanel::kExpandedWidth, 300);
    panel.setRows(sampleRows());

    check(panel.getRows().size() == 4, "rows stored");
    check(panel.getRows()[3].name == "Track 4", "empty host name falls back to 'Track N'");

    // Children: collapse button, then (row, pin) per track.
    const auto buttons = buttonsOf(panel);
    check(buttons.size() == 1 + 2 * 4, "one row button and one pin button per track");
    if (buttons.size() == 9) {
        check(!buttons[1]->isEnabled(), "active row is not clickable");
        check(!buttons[2]->isVisible(), "active track has no pin button");
        check(buttons[4]->isVisible() && buttons[4]->getToggleState(), "pinned track shows a toggled pin");
        check(!buttons[8]->getToggleState(), "unpinned track shows an untoggled pin");
        check(buttons[3]->getBounds().getBottom() <= buttons[5]->getY(), "rows are stacked without overlap");

        juce::String activated;
        juce::String pinnedKey;
        TrackPinState pinnedState = TrackPinState::None;
        panel.onTrackActivationRequested = [&](const juce::String& key) { activated = key; };
        panel.onPinStateRequested = [&](const juce::String& key, TrackPinState state) {
            pinnedKey = key;
            pinnedState = state;
        };
        buttons[1]->onClick();
        check(activated.isEmpty(), "clicking the active row does nothing");
        buttons[3]->onClick();
        check(activated == "b", "clicking an inactive row requests activation");
        buttons[8]->onClick();
        check(pinnedKey == "d" && pinnedState == TrackPinState::Visible, "pin click on unpinned track -> Visible");
        buttons[4]->onClick();
        check(pinnedKey == "b" && pinnedState == TrackPinState::None, "pin click on pinned track -> None");
        buttons[6]->onClick();
        check(pinnedKey == "c" && pinnedState == TrackPinState::None, "pin click on editable track -> None");
    }

    const auto image = render(panel, "ara-track-list-expanded.png");
    check(inkPixels(image, { 10, 40, panel.getWidth() - 20, 40 }, UIColors::backgroundDark) > 200,
          "the active row paints");

    // Same rows again: no rebuild, no change.
    const auto before = buttonsOf(panel);
    panel.setRows(sampleRows());
    check(buttonsOf(panel) == before, "identical rows keep the same child buttons");

    // Collapse.
    bool collapsedReported = false;
    panel.onCollapsedChanged = [&](bool collapsed) { collapsedReported = collapsed; };
    if (!before.empty())
        before[0]->onClick();
    check(panel.isCollapsed() && collapsedReported, "collapse button collapses and reports");
    for (size_t i = 1; i < before.size(); ++i)
        check(!before[i]->isVisible(), "collapsed panel hides row and pin buttons");
    panel.setSize(AraTrackListPanel::kCollapsedWidth, 300);
    render(panel, "ara-track-list-collapsed.png");
}

void testSharedContentIndication()
{
    AraTrackListPanel panel;
    panel.setSize(AraTrackListPanel::kExpandedWidth, 300);
    auto rows = sampleRows();
    panel.setRows(rows);
    const auto buttons = buttonsOf(panel);
    check(buttons.size() == 9, "shared test: one row and pin button per track");
    if (buttons.size() != 9)
        return;
    auto* sharedRow = dynamic_cast<juce::SettableTooltipClient*>(buttons[5]);
    const juce::String warning = "Shares audio with the active track - edits apply to both";
    check(sharedRow != nullptr && !sharedRow->getTooltip().contains(warning), "no warning by default");
    const auto plain = render(panel, "ara-track-list-plain.png");

    rows[2].sharesActiveContent = true;   // pinned (Editable) track sharing the edited modification
    panel.setRows(rows);
    check(buttonsOf(panel) == buttons, "flag change updates rows in place");
    check(sharedRow != nullptr && sharedRow->getTooltip().contains(warning)
              && sharedRow->getTooltip().contains("Click to edit this track"),
          "shared row tooltip explains why its regions are not shown as ghosts");
    check(buttons[5]->getDescription().contains(warning), "screen readers get the warning too");
    check(!dynamic_cast<juce::SettableTooltipClient*>(buttons[3])->getTooltip().contains(warning),
          "other rows stay unchanged");

    // The marker paints on the status line of the shared row only.
    const auto marked = render(panel, "ara-track-list-shared.png");
    const auto rowBounds = buttons[5]->getBounds();
    int changed = 0;
    for (int y = rowBounds.getY(); y < rowBounds.getBottom(); ++y)
        for (int x = rowBounds.getX(); x < rowBounds.getRight(); ++x)
            if (plain.getPixelAt(x, y) != marked.getPixelAt(x, y))
                ++changed;
    check(changed > 10, "shared row paints a marker");
    int changedElsewhere = 0;
    for (int y = 0; y < plain.getHeight(); ++y)
        for (int x = 0; x < plain.getWidth(); ++x)
            if (!rowBounds.contains(x, y) && plain.getPixelAt(x, y) != marked.getPixelAt(x, y))
                ++changedElsewhere;
    check(changedElsewhere == 0, "nothing else repaints differently");
}

void testFewerRowsRebuilds()
{
    AraTrackListPanel panel;
    panel.setSize(AraTrackListPanel::kExpandedWidth, 300);
    panel.setRows(sampleRows());
    auto rows = sampleRows();
    rows.resize(2);
    panel.setRows(rows);
    check(buttonsOf(panel).size() == 1 + 2 * 2, "row removal rebuilds the buttons");
    panel.setRows({});
    check(buttonsOf(panel).size() == 1, "empty list keeps only the collapse button");
}

} // namespace

int main()
{
    juce::ScopedJuceInitialiser_GUI gui;
    auto language = std::make_shared<LocalizationManager::LanguageState>(
        LocalizationManager::LanguageState{ Language::English });
    LocalizationManager::ScopedLanguageBinding languageBinding(language);
    testRowsIntentsAndPaint();
    testFewerRowsRebuilds();
    testSharedContentIndication();

    if (failures != 0) {
        std::fprintf(stderr, "%d ARA track list panel checks failed\n", failures);
        return 1;
    }
    std::printf("AraTrackListPanelTests passed\n");
    return 0;
}
