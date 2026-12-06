// SPDX-License-Identifier: AGPL-3.0-or-later
#include "HarmonyActions.h"

#include "../../../Utils/LocalizationManager.h"
#include "../../../Utils/ScaleUiMapping.h"
#include "../UIColors.h"

#include <algorithm>
#include <cmath>
#include <set>

namespace OpenTune {

using namespace HarmonyTools;

namespace {

constexpr int kHintTicks = 40;          // x 100 ms
constexpr int kHintFadeTicks = 6;

juce::String count(std::size_t value)
{
    return juce::String(static_cast<int>(value));
}

/** "Track N" for a standalone track key (its id), else "Track <position>" in the menu. */
juce::String trackLabel(const juce::String& trackKey, std::size_t position)
{
    if (trackKey.isNotEmpty() && trackKey.containsOnly("0123456789"))
        return Loc::format(LOC_RAW("Track {0}"), juce::String(trackKey.getIntValue() + 1));
    return Loc::format(LOC_RAW("Track {0}"), juce::String(static_cast<int>(position) + 1));
}

struct ShiftEntry
{
    HarmonyActions::Item item;
    const char* label;
    ScaleStepShift shift;
};

const ShiftEntry kShiftEntries[] = {
    {HarmonyActions::Item::StepUp, "Up a Scale Step", {1, 0}},
    {HarmonyActions::Item::StepDown, "Down a Scale Step", {-1, 0}},
    {HarmonyActions::Item::ThirdUp, "Up a Third", {2, 0}},
    {HarmonyActions::Item::ThirdDown, "Down a Third", {-2, 0}},
    {HarmonyActions::Item::FifthUp, "Up a Fifth", {4, 0}},
    {HarmonyActions::Item::FifthDown, "Down a Fifth", {-4, 0}},
    {HarmonyActions::Item::SixthUp, "Up a Sixth", {5, 0}},
    {HarmonyActions::Item::SixthDown, "Down a Sixth", {-5, 0}},
    {HarmonyActions::Item::OctaveUp, "Up an Octave", {0, 1}},
    {HarmonyActions::Item::OctaveDown, "Down an Octave", {0, -1}},
};

const ShiftEntry kCopyEntries[] = {
    {HarmonyActions::Item::CopyUnison, "Unison (Double)", {0, 0}},
    {HarmonyActions::Item::CopyThirdAbove, "A Third Above", {2, 0}},
    {HarmonyActions::Item::CopyThirdBelow, "A Third Below", {-2, 0}},
    {HarmonyActions::Item::CopyFifthAbove, "A Fifth Above", {4, 0}},
    {HarmonyActions::Item::CopyFifthBelow, "A Fifth Below", {-4, 0}},
    {HarmonyActions::Item::CopySixthAbove, "A Sixth Above", {5, 0}},
    {HarmonyActions::Item::CopySixthBelow, "A Sixth Below", {-5, 0}},
    {HarmonyActions::Item::CopyOctaveAbove, "An Octave Above", {0, 1}},
    {HarmonyActions::Item::CopyOctaveBelow, "An Octave Below", {0, -1}},
};

constexpr double kStrengths[] = {0.25, 0.5, 0.75, 1.0};

juce::String percent(double strength)
{
    return juce::String(static_cast<int>(strength * 100.0 + 0.5)) + "%";
}

} // namespace

// ---- Hint ------------------------------------------------------------------------------------------

HarmonyHintComponent::HarmonyHintComponent()
{
    setInterceptsMouseClicks(false, false);
    setAccessible(false);
    setVisible(false);
}

void HarmonyHintComponent::show(const juce::String& text)
{
    text_ = text;
    auto* parent = getParentComponent();
    if (parent == nullptr)
        return;
    const auto font = UIColors::getUIFontExact(14.0f);
    juce::GlyphArrangement glyphs;
    const int maxWidth = juce::jmax(160, juce::jmin(parent->getWidth() - 40, 560));
    glyphs.addFittedText(font, text_, 0.0f, 0.0f, static_cast<float>(maxWidth - 24), 200.0f,
                         juce::Justification::centredLeft, 4);
    const auto box = glyphs.getBoundingBox(0, -1, true);
    const int width = juce::jlimit(120, maxWidth, static_cast<int>(std::ceil(box.getWidth())) + 28);
    const int height = juce::jmax(30, static_cast<int>(std::ceil(box.getHeight())) + 16);
    setBounds((parent->getWidth() - width) / 2, 36, width, height);
    setAlpha(1.0f);
    setVisible(true);
    toFront(false);
    ticksLeft_ = kHintTicks;
    startTimer(100);
    repaint();
}

void HarmonyHintComponent::paint(juce::Graphics& g)
{
    auto bounds = getLocalBounds().toFloat().reduced(1.0f);
    g.setColour(UIColors::backgroundDark.withAlpha(0.92f));
    g.fillRoundedRectangle(bounds, 6.0f);
    g.setColour(UIColors::accent.withAlpha(0.8f));
    g.drawRoundedRectangle(bounds, 6.0f, 1.0f);
    g.setColour(UIColors::textPrimary);
    g.setFont(UIColors::getUIFontExact(14.0f));
    g.drawFittedText(text_, getLocalBounds().reduced(12, 6), juce::Justification::centred, 4);
}

void HarmonyHintComponent::timerCallback()
{
    if (--ticksLeft_ <= 0) {
        stopTimer();
        setVisible(false);
        return;
    }
    if (ticksLeft_ < kHintFadeTicks)
        setAlpha(static_cast<float>(ticksLeft_) / static_cast<float>(kHintFadeTicks));
}

// ---- Actions ---------------------------------------------------------------------------------------

HarmonyActions::HarmonyActions(Context context, juce::Component& host)
    : context_(std::move(context)), host_(host), hint_(std::make_unique<HarmonyHintComponent>())
{
    host_.addChildComponent(*hint_);
}

HarmonyActions::~HarmonyActions()
{
    host_.removeChildComponent(hint_.get());
}

juce::String HarmonyActions::lastHint() const
{
    return hint_->getText();
}

void HarmonyActions::hint(const juce::String& text)
{
    hint_->show(text);
    if (context_.announce)
        context_.announce(text);
}

std::optional<std::vector<std::size_t>> HarmonyActions::selection() const
{
    if (!context_.getSelectedNoteIndices)
        return std::nullopt;
    std::vector<std::size_t> indices;
    for (const int index : context_.getSelectedNoteIndices())
        if (index >= 0)
            indices.push_back(static_cast<std::size_t>(index));
    if (indices.empty())
        return std::nullopt;
    return indices;
}

std::vector<HarmonyPlacedContent> HarmonyActions::chosenReferences(const std::vector<ReferencePlacement>& ghosts) const
{
    std::vector<HarmonyPlacedContent> references;
    for (const auto& ghost : ghosts)
        if (ghost.content.isValid() && (referenceTrackKey_.isEmpty() || ghost.trackKey == referenceTrackKey_))
            references.push_back(ghost.content);
    return references;
}

std::optional<HarmonyActions::CrossTrack> HarmonyActions::crossTrack(const HarmonyPlacedContent& edited,
                                                                      const std::vector<ReferencePlacement>& ghosts) const
{
    if (!context_.getCrossTrackSelection)
        return std::nullopt;
    CrossTrack crossTrack;
    crossTrack.selection = context_.getCrossTrackSelection();
    if (crossTrack.selection.empty())
        return std::nullopt;
    for (const auto& [key, entry] : crossTrack.selection.entries()) {
        HarmonyPitchTarget target;
        if (key == edited.key) {
            target.content = edited;
        } else {
            // A content shown on two tracks is one key: the first placement places it.
            for (const auto& ghost : ghosts)
                if (ghost.content.key == key && ghost.content.isValid()) {
                    target.content = ghost.content;
                    break;
                }
        }
        const auto& snapshot = target.content.snapshot;
        if (!target.content.isValid() || snapshot->notesRevision != entry.expectedNotesRevision) {
            crossTrack.stale = true;
            return crossTrack;
        }
        for (const int index : entry.noteIndices)
            if (index >= 0)
                target.selection.push_back(static_cast<std::size_t>(index));
        target.scale = scaleFor(key, *snapshot, edited.key);
        crossTrack.before[key] = snapshot;
        crossTrack.targets.push_back(std::move(target));
    }
    return crossTrack;
}

ScaleSnapConfig HarmonyActions::scaleFor(ContentKey key, const EditableContentSnapshot& snapshot, ContentKey editedKey) const
{
    // The edited content uses the editor's scale (as its single-content command); another content
    // uses its own key (as the Control API's clipKey), or the editor's scale when it has none.
    const auto editorScale = context_.getScale ? context_.getScale() : std::nullopt;
    if (key == editedKey || snapshot.detectedKey.origin == Origin::Unset)
        return harmonyScaleOrChromatic(editorScale);
    return harmonyScaleOrChromatic(makeScaleSnapConfig(snapshot.detectedKey));
}

std::vector<HarmonyPlacedContent> HarmonyActions::referencesOutside(const std::vector<ReferencePlacement>& ghosts,
                                                                    const CrossTrack& crossTrack) const
{
    std::vector<HarmonyPlacedContent> references;
    for (auto& reference : chosenReferences(ghosts))
        if (crossTrack.before.count(reference.key) == 0)
            references.push_back(std::move(reference));
    return references;
}

void HarmonyActions::finishCrossTrackPitch(const HarmonyMultiPitchCommandResult& result, const CrossTrack& crossTrack,
                                           bool copy)
{
    juce::StringArray lines;
    lines.add(Loc::format(copy ? LOC_RAW("Pitch copied to {0} notes on {1} tracks.")
                               : LOC_RAW("{0} notes shifted on {1} tracks."),
                          count(result.changedNoteCount), count(result.changedContentCount)));
    if (result.outOfScaleCount > 0)
        lines.add(Loc::format(copy ? LOC_RAW("{0} reference notes were out of scale.")
                                   : LOC_RAW("{0} notes were out of scale and kept their distance to the scale."),
                              count(result.outOfScaleCount)));
    if (result.skipped.noOverlappingReference > 0)
        lines.add(Loc::format(LOC_RAW("{0} notes have no reference note and were left unchanged."),
                              count(result.skipped.noOverlappingReference)));
    if (result.skipped.noPitch > 0)
        lines.add(Loc::format(LOC_RAW("{0} unvoiced notes were skipped."), count(result.skipped.noPitch)));
    const auto text = lines.joinIntoString("\n");

    switch (result.status) {
        case HarmonyCommandStatus::Committed:
            if (context_.applyMultiContentResult)
                context_.applyMultiContentResult(result.commit, crossTrack.selection, crossTrack.before);
            if (copy || result.outOfScaleCount > 0 || result.skipped.noOverlappingReference > 0
                || result.skipped.noPitch > 0)
                hint(text);
            else if (context_.announce)
                context_.announce(text);
            break;
        case HarmonyCommandStatus::NoReference:
            hint(LOC_RAW("Show the lead's track in the note editor to use it as the reference."));
            break;
        case HarmonyCommandStatus::NoNotes:
            hint(LOC_RAW("No notes to edit."));
            break;
        case HarmonyCommandStatus::NoChange:
            hint(copy && result.skipped.noOverlappingReference > 0 ? text : LOC_RAW("Nothing to change."));
            break;
        case HarmonyCommandStatus::Unavailable:
        case HarmonyCommandStatus::InvalidContent:
        case HarmonyCommandStatus::StaleContent:
        case HarmonyCommandStatus::CommitFailed:
            hint(LOC_RAW("The harmony edit could not be applied."));
            break;
    }
}

juce::PopupMenu HarmonyActions::buildMenu(int firstItemId, const KeyShortcutConfig::KeyShortcutSettings* shortcuts)
{
    const auto id = [firstItemId](Item item) { return firstItemId + static_cast<int>(item); };
    const auto edited = context_.getEditedContent ? context_.getEditedContent() : HarmonyPlacedContent{};
    const bool hasContent = edited.key.isValid() && edited.snapshot != nullptr && !edited.snapshot->notes.empty();
    const auto ghosts = context_.getReferencePlacements ? context_.getReferencePlacements()
                                                        : std::vector<ReferencePlacement>{};
    // A chosen track that is no longer shown falls back to every ghost track.
    menuReferenceTracks_.clear();
    for (const auto& ghost : ghosts)
        if (std::find(menuReferenceTracks_.begin(), menuReferenceTracks_.end(), ghost.trackKey)
            == menuReferenceTracks_.end())
            menuReferenceTracks_.push_back(ghost.trackKey);
    if (referenceTrackKey_.isNotEmpty()
        && std::find(menuReferenceTracks_.begin(), menuReferenceTracks_.end(), referenceTrackKey_)
               == menuReferenceTracks_.end())
        referenceTrackKey_ = {};
    const bool hasReference = hasContent && !chosenReferences(ghosts).empty();
    const auto domain = edited.key.domainKind;
    const bool timingAvailable = isHarmonyToolAvailable(HarmonyTool::AlignTimingToReference, domain);
    const bool quantizeAvailable = domain == DomainKind::StandaloneClip;
    const bool hasEditableGhost = std::any_of(ghosts.begin(), ghosts.end(), [](const ReferencePlacement& ghost) {
        return ghost.role == PlacementRole::Editable;
    });

    juce::PopupMenu menu;
    // Shift by scale degree
    menu.addSectionHeader(LOC_RAW("Shift Selected Notes by Scale Degree"));
    for (const auto& entry : kShiftEntries) {
        juce::PopupMenu::Item item(LOC_RAW(entry.label));
        item.itemID = id(entry.item);
        item.isEnabled = hasContent;
        if (shortcuts != nullptr && entry.item == Item::StepUp)
            item.shortcutKeyDescription =
                KeyShortcutConfig::getShortcutBinding(*shortcuts, KeyShortcutConfig::ShortcutId::HarmonyScaleStepUp)
                    .getDisplayNames();
        if (shortcuts != nullptr && entry.item == Item::StepDown)
            item.shortcutKeyDescription =
                KeyShortcutConfig::getShortcutBinding(*shortcuts, KeyShortcutConfig::ShortcutId::HarmonyScaleStepDown)
                    .getDisplayNames();
        menu.addItem(std::move(item));
    }

    // Reference track choice
    menu.addSeparator();
    juce::PopupMenu referenceMenu;
    referenceMenu.addItem(id(Item::ReferenceAll), LOC_RAW("All Visible Tracks"), !ghosts.empty(),
                          referenceTrackKey_.isEmpty());
    for (std::size_t i = 0; i < menuReferenceTracks_.size(); ++i) {
        if (static_cast<int>(Item::ReferenceTrackBase) + static_cast<int>(i) >= static_cast<int>(Item::Last))
            break;
        referenceMenu.addItem(firstItemId + static_cast<int>(Item::ReferenceTrackBase) + static_cast<int>(i),
                              trackLabel(menuReferenceTracks_[i], i), true,
                              referenceTrackKey_ == menuReferenceTracks_[i]);
    }
    menu.addSubMenu(ghosts.empty() ? LOC_RAW("Reference Track (show a track in the note editor first)")
                                   : LOC_RAW("Reference Track"),
                    referenceMenu, !ghosts.empty());

    // Copy pitch from reference
    juce::PopupMenu copyMenu;
    for (const auto& entry : kCopyEntries)
        copyMenu.addItem(id(entry.item), LOC_RAW(entry.label), hasReference);
    copyMenu.addSeparator();
    copyMenu.addItem(id(Item::CopyMatchCents), LOC_RAW("Match Exact Cents"), true, matchExactCents_);
    menu.addSubMenu(hasReference || !hasContent ? LOC_RAW("Copy Pitch from Reference")
                                                : LOC_RAW("Copy Pitch from Reference (no reference track shown)"),
                    copyMenu, hasReference);

    // Timing tools: standalone and Capture only; hidden for ARA contents.
    if (timingAvailable) {
        juce::PopupMenu alignMenu;
        for (std::size_t i = 0; i < 4; ++i)
            alignMenu.addItem(id(static_cast<Item>(static_cast<int>(Item::Align25) + static_cast<int>(i))),
                              Loc::format(LOC_RAW("Strength {0}"), percent(kStrengths[i])), hasReference);
        alignMenu.addSeparator();
        alignMenu.addItem(id(Item::AlignEnds), LOC_RAW("Also Align Note Ends"), true, alignEnds_);
        menu.addSubMenu(hasReference || !hasContent ? LOC_RAW("Align Timing to Reference")
                                                    : LOC_RAW("Align Timing to Reference (no reference track shown)"),
                        alignMenu, hasReference);
    }
    if (quantizeAvailable) {
        const bool gridKnown = context_.getGridStepSeconds && context_.getGridStepSeconds() > 0.0;
        juce::PopupMenu quantizeMenu;
        const bool crossTrackSelected =
            context_.getCrossTrackSelection && !context_.getCrossTrackSelection().empty();
        quantizeMenu.addSectionHeader(crossTrackSelected ? LOC_RAW("The selected notes on every track")
                                      : hasEditableGhost ? LOC_RAW("This track and the editable tracks")
                                                         : LOC_RAW("This track (mark tracks editable to include them)"));
        for (std::size_t i = 0; i < 4; ++i)
            quantizeMenu.addItem(id(static_cast<Item>(static_cast<int>(Item::QuantizeGrid25) + static_cast<int>(i))),
                                 Loc::format(LOC_RAW("To Grid, Strength {0}"), percent(kStrengths[i])),
                                 hasContent && gridKnown);
        quantizeMenu.addSeparator();
        bool hasReferenceStarts = false;
        for (const auto& ghost : ghosts)
            if (ghost.role == PlacementRole::Reference
                && (referenceTrackKey_.isEmpty() || ghost.trackKey == referenceTrackKey_))
                hasReferenceStarts = true;
        if (referenceTrackKey_.isNotEmpty())
            hasReferenceStarts = !chosenReferences(ghosts).empty();
        for (std::size_t i = 0; i < 4; ++i)
            quantizeMenu.addItem(
                id(static_cast<Item>(static_cast<int>(Item::QuantizeReference25) + static_cast<int>(i))),
                Loc::format(LOC_RAW("To Reference Note Starts, Strength {0}"), percent(kStrengths[i])),
                hasContent && hasReferenceStarts);
        menu.addSubMenu(LOC_RAW("Quantize Timing Across Tracks"), quantizeMenu, hasContent);
    }
    return menu;
}

void HarmonyActions::addHarmonySubmenu(juce::PopupMenu& menu, int firstItemId,
                                       const KeyShortcutConfig::KeyShortcutSettings* shortcuts)
{
    menu.addSubMenu(LOC_RAW("Harmony"), buildMenu(firstItemId, shortcuts));
}

bool HarmonyActions::performMenuItem(int itemId, int firstItemId)
{
    const int offset = itemId - firstItemId;
    if (offset <= 0 || offset >= static_cast<int>(Item::Last))
        return false;
    for (const auto& entry : kShiftEntries)
        if (offset == static_cast<int>(entry.item)) {
            shiftByScaleSteps(entry.shift);
            return true;
        }
    for (const auto& entry : kCopyEntries)
        if (offset == static_cast<int>(entry.item)) {
            copyPitchFromReference(entry.shift);
            return true;
        }
    const auto item = static_cast<Item>(offset);
    if (item == Item::CopyMatchCents) {
        matchExactCents_ = !matchExactCents_;
        return true;
    }
    if (item == Item::AlignEnds) {
        alignEnds_ = !alignEnds_;
        return true;
    }
    if (offset >= static_cast<int>(Item::Align25) && offset <= static_cast<int>(Item::Align100)) {
        alignTimingToReference(kStrengths[offset - static_cast<int>(Item::Align25)]);
        return true;
    }
    if (offset >= static_cast<int>(Item::QuantizeGrid25) && offset <= static_cast<int>(Item::QuantizeGrid100)) {
        quantizeTiming(false, kStrengths[offset - static_cast<int>(Item::QuantizeGrid25)]);
        return true;
    }
    if (offset >= static_cast<int>(Item::QuantizeReference25)
        && offset <= static_cast<int>(Item::QuantizeReference100)) {
        quantizeTiming(true, kStrengths[offset - static_cast<int>(Item::QuantizeReference25)]);
        return true;
    }
    if (item == Item::ReferenceAll) {
        referenceTrackKey_ = {};
        return true;
    }
    if (offset >= static_cast<int>(Item::ReferenceTrackBase)) {
        const auto index = static_cast<std::size_t>(offset - static_cast<int>(Item::ReferenceTrackBase));
        if (index < menuReferenceTracks_.size())
            referenceTrackKey_ = menuReferenceTracks_[index];
        return true;
    }
    return false;
}

juce::String HarmonyActions::pitchOutcome(const HarmonyPitchCommandResult& result, bool copy) const
{
    juce::StringArray lines;
    lines.add(Loc::format(copy ? LOC_RAW("Pitch copied to {0} notes.") : LOC_RAW("{0} notes shifted."),
                          count(result.changedNoteIndices.size())));
    if (result.outOfScaleCount > 0)
        lines.add(Loc::format(copy ? LOC_RAW("{0} reference notes were out of scale.")
                                   : LOC_RAW("{0} notes were out of scale and kept their distance to the scale."),
                              count(result.outOfScaleCount)));
    const auto skipped = countSkipped(result.plan);
    if (skipped.noOverlappingReference > 0)
        lines.add(Loc::format(LOC_RAW("{0} notes have no reference note and were left unchanged."),
                              count(skipped.noOverlappingReference)));
    if (skipped.noPitch > 0)
        lines.add(Loc::format(LOC_RAW("{0} unvoiced notes were skipped."), count(skipped.noPitch)));
    return lines.joinIntoString("\n");
}

void HarmonyActions::shiftByScaleSteps(ScaleStepShift shift)
{
    auto* commands = context_.getCommands ? context_.getCommands() : nullptr;
    const auto edited = context_.getEditedContent ? context_.getEditedContent() : HarmonyPlacedContent{};
    if (commands == nullptr || !edited.key.isValid() || edited.snapshot == nullptr) {
        hint(LOC_RAW("No notes to edit."));
        return;
    }
    HarmonyPitchCommandOptions options;
    options.correctionParams = context_.getCorrectionParams ? context_.getCorrectionParams() : NoteGeneratorParams{};
    options.description = harmonyToolDescription(HarmonyTool::ShiftByScaleDegree);
    const auto ghosts = context_.getReferencePlacements ? context_.getReferencePlacements()
                                                        : std::vector<ReferencePlacement>{};
    if (const auto cross = crossTrack(edited, ghosts)) {
        if (cross->stale) {
            hint(LOC_RAW("The harmony edit could not be applied."));
            return;
        }
        finishCrossTrackPitch(shiftNotesByScaleStepsAcrossContents(*commands, cross->targets, shift, options), *cross,
                              false);
        return;
    }
    const auto scale = harmonyScaleOrChromatic(context_.getScale ? context_.getScale() : std::nullopt);
    const auto result =
        shiftNotesByScaleSteps(*commands, edited.key, *edited.snapshot, selection(), shift, scale, options);
    switch (result.status) {
        case HarmonyCommandStatus::Committed:
            if (context_.applyCommittedNotes)
                context_.applyCommittedNotes(result.commit.snapshot);
            if (result.outOfScaleCount > 0 || !result.plan.skipped.empty())
                hint(pitchOutcome(result, false));
            else if (context_.announce)
                context_.announce(pitchOutcome(result, false));
            break;
        case HarmonyCommandStatus::NoNotes:
            hint(LOC_RAW("No notes to edit."));
            break;
        case HarmonyCommandStatus::NoChange:
            hint(LOC_RAW("Nothing to change."));
            break;
        case HarmonyCommandStatus::NoReference:
        case HarmonyCommandStatus::Unavailable:
        case HarmonyCommandStatus::InvalidContent:
        case HarmonyCommandStatus::StaleContent:
        case HarmonyCommandStatus::CommitFailed:
            hint(LOC_RAW("The harmony edit could not be applied."));
            break;
    }
}

void HarmonyActions::copyPitchFromReference(ScaleStepShift shift)
{
    auto* commands = context_.getCommands ? context_.getCommands() : nullptr;
    const auto edited = context_.getEditedContent ? context_.getEditedContent() : HarmonyPlacedContent{};
    if (commands == nullptr || !edited.isValid()) {
        hint(LOC_RAW("No notes to edit."));
        return;
    }
    const auto ghosts = context_.getReferencePlacements ? context_.getReferencePlacements()
                                                        : std::vector<ReferencePlacement>{};
    HarmonyPitchCommandOptions options;
    options.correctionParams = context_.getCorrectionParams ? context_.getCorrectionParams() : NoteGeneratorParams{};
    options.description = harmonyToolDescription(HarmonyTool::CopyPitchFromReference);
    CopyPitchOptions copy;
    copy.shift = shift;
    copy.matchReferenceCents = matchExactCents_;
    if (const auto cross = crossTrack(edited, ghosts)) {
        // The references are the shown tracks that are not part of the selection.
        if (cross->stale) {
            hint(LOC_RAW("The harmony edit could not be applied."));
            return;
        }
        finishCrossTrackPitch(HarmonyTools::copyPitchFromReferenceAcrossContents(
                                  *commands, cross->targets, referencesOutside(ghosts, *cross), copy, options),
                              *cross, true);
        return;
    }
    const auto scale = harmonyScaleOrChromatic(context_.getScale ? context_.getScale() : std::nullopt);
    const auto result = HarmonyTools::copyPitchFromReference(*commands, edited, selection(), chosenReferences(ghosts),
                                                             scale, copy, options);
    switch (result.status) {
        case HarmonyCommandStatus::Committed:
            if (context_.applyCommittedNotes)
                context_.applyCommittedNotes(result.commit.snapshot);
            hint(pitchOutcome(result, true));
            break;
        case HarmonyCommandStatus::NoReference:
            hint(LOC_RAW("Show the lead's track in the note editor to use it as the reference."));
            break;
        case HarmonyCommandStatus::NoNotes:
            hint(LOC_RAW("No notes to edit."));
            break;
        case HarmonyCommandStatus::NoChange: {
            const auto skipped = countSkipped(result.plan);
            hint(skipped.noOverlappingReference > 0 ? pitchOutcome(result, true) : LOC_RAW("Nothing to change."));
            break;
        }
        case HarmonyCommandStatus::Unavailable:
        case HarmonyCommandStatus::InvalidContent:
        case HarmonyCommandStatus::StaleContent:
        case HarmonyCommandStatus::CommitFailed:
            hint(LOC_RAW("The harmony edit could not be applied."));
            break;
    }
}

void HarmonyActions::alignTimingToReference(double strength)
{
    auto* commands = context_.getCommands ? context_.getCommands() : nullptr;
    const auto edited = context_.getEditedContent ? context_.getEditedContent() : HarmonyPlacedContent{};
    if (commands == nullptr || !edited.isValid()) {
        hint(LOC_RAW("No notes to edit."));
        return;
    }
    const auto ghosts = context_.getReferencePlacements ? context_.getReferencePlacements()
                                                        : std::vector<ReferencePlacement>{};
    HarmonyTimingCommandOptions options;
    options.description = harmonyToolDescription(HarmonyTool::AlignTimingToReference);
    if (const auto cross = crossTrack(edited, ghosts)) {
        alignCrossTrack(*commands, *cross, referencesOutside(ghosts, *cross), strength, options);
        return;
    }
    const auto result = HarmonyTools::alignTimingToReference(*commands, edited, selection(), chosenReferences(ghosts),
                                                             strength, alignEnds_, options);
    switch (result.status) {
        case HarmonyCommandStatus::Committed: {
            if (context_.timeGridCommitted)
                context_.timeGridCommitted();
            juce::StringArray lines;
            lines.add(Loc::format(LOC_RAW("Timing aligned to the reference ({0})."), percent(strength)));
            if (!result.plan.notesWithoutReference.empty())
                lines.add(Loc::format(LOC_RAW("{0} notes have no reference note and were left unchanged."),
                                      count(result.plan.notesWithoutReference.size())));
            hint(lines.joinIntoString("\n"));
            break;
        }
        case HarmonyCommandStatus::Unavailable:
            hint(LOC_RAW("Timing tools are not available for this clip."));
            break;
        case HarmonyCommandStatus::NoReference:
            hint(LOC_RAW("Show the lead's track in the note editor to use it as the reference."));
            break;
        case HarmonyCommandStatus::NoChange:
            hint(LOC_RAW("The timing already matches the reference."));
            break;
        case HarmonyCommandStatus::NoNotes:
            hint(LOC_RAW("No notes to edit."));
            break;
        case HarmonyCommandStatus::InvalidContent:
        case HarmonyCommandStatus::StaleContent:
        case HarmonyCommandStatus::CommitFailed:
            hint(LOC_RAW("The harmony edit could not be applied."));
            break;
    }
}

void HarmonyActions::quantizeTiming(bool toReferenceStarts, double strength)
{
    auto* commands = context_.getCommands ? context_.getCommands() : nullptr;
    const auto edited = context_.getEditedContent ? context_.getEditedContent() : HarmonyPlacedContent{};
    if (commands == nullptr || !edited.isValid()) {
        hint(LOC_RAW("No notes to edit."));
        return;
    }
    const auto ghosts = context_.getReferencePlacements ? context_.getReferencePlacements()
                                                        : std::vector<ReferencePlacement>{};
    // Targets: the edited content (its selection) and every Editable ghost (all its notes), one entry per content.
    // The chosen reference track is never a target.
    // With a cross-track selection the targets are exactly the selected notes of each content.
    std::vector<HarmonyQuantizeTarget> targets;
    std::set<ContentKey> keys;
    const auto cross = crossTrack(edited, ghosts);
    if (cross.has_value()) {
        if (cross->stale) {
            hint(LOC_RAW("The harmony edit could not be applied."));
            return;
        }
        for (const auto& target : cross->targets)
            if (!target.selection.empty() && keys.insert(target.content.key).second)
                targets.push_back({target.content, target.selection});
    } else {
        targets.push_back({edited, selection()});
        keys.insert(edited.key);
        for (const auto& ghost : ghosts)
            if (ghost.role == PlacementRole::Editable && ghost.content.isValid()
                && (referenceTrackKey_.isEmpty() || ghost.trackKey != referenceTrackKey_ || !toReferenceStarts)
                && keys.insert(ghost.content.key).second)
                targets.push_back({ghost.content, std::nullopt});
    }

    TimingQuantizeGrid grid;
    if (toReferenceStarts) {
        std::vector<HarmonyPlacedContent> references;
        if (cross.has_value())
            references = referencesOutside(ghosts, *cross);
        else
            for (const auto& ghost : ghosts)
                if (ghost.content.isValid() && keys.count(ghost.content.key) == 0
                    && (referenceTrackKey_.isEmpty() ? ghost.role == PlacementRole::Reference
                                                     : ghost.trackKey == referenceTrackKey_))
                    references.push_back(ghost.content);
        const auto starts = referenceStartsOf(collectReferenceNotes(references));
        if (starts.empty()) {
            hint(LOC_RAW("Show the lead's track in the note editor to use it as the reference."));
            return;
        }
        grid = TimingQuantizeGrid::referenceStarts(starts);
    } else {
        const double step = context_.getGridStepSeconds ? context_.getGridStepSeconds() : 0.0;
        if (!(step > 0.0)) {
            hint(LOC_RAW("The project grid is not available."));
            return;
        }
        grid = TimingQuantizeGrid::secondsGrid(step);
    }

    HarmonyTimingCommandOptions options;
    options.description = harmonyToolDescription(HarmonyTool::QuantizeTimingAcrossContents);
    const auto result = quantizeTimingAcrossContents(*commands, targets, grid, strength, options);
    switch (result.status) {
        case HarmonyCommandStatus::Committed:
            if (context_.timeGridCommitted)
                context_.timeGridCommitted();
            hint(Loc::format(LOC_RAW("Timing quantized on {0} tracks ({1})."), count(result.changedContentCount),
                             percent(strength)));
            break;
        case HarmonyCommandStatus::NoChange:
            hint(LOC_RAW("The timing is already on the grid."));
            break;
        case HarmonyCommandStatus::Unavailable:
            hint(LOC_RAW("Timing tools are not available for this clip."));
            break;
        case HarmonyCommandStatus::NoNotes:
            hint(LOC_RAW("No notes to edit."));
            break;
        case HarmonyCommandStatus::NoReference:
        case HarmonyCommandStatus::InvalidContent:
        case HarmonyCommandStatus::StaleContent:
        case HarmonyCommandStatus::CommitFailed:
            hint(LOC_RAW("The harmony edit could not be applied."));
            break;
    }
}

void HarmonyActions::alignCrossTrack(ContentEditCommands& commands, const CrossTrack& cross,
                                     const std::vector<HarmonyPlacedContent>& references, double strength,
                                     const HarmonyTimingCommandOptions& options)
{
    if (cross.stale) {
        hint(LOC_RAW("The harmony edit could not be applied."));
        return;
    }
    std::vector<HarmonyQuantizeTarget> targets;
    for (const auto& target : cross.targets)
        if (!target.selection.empty())
            targets.push_back({target.content, target.selection});
    const auto result =
        alignTimingToReferenceAcrossContents(commands, targets, references, strength, alignEnds_, options);
    switch (result.status) {
        case HarmonyCommandStatus::Committed: {
            if (context_.timeGridCommitted)
                context_.timeGridCommitted();
            juce::StringArray lines;
            lines.add(Loc::format(LOC_RAW("Timing aligned to the reference on {0} tracks ({1})."),
                                  count(result.changedContentCount), percent(strength)));
            if (result.notesWithoutReference > 0)
                lines.add(Loc::format(LOC_RAW("{0} notes have no reference note and were left unchanged."),
                                      count(result.notesWithoutReference)));
            hint(lines.joinIntoString("\n"));
            break;
        }
        case HarmonyCommandStatus::Unavailable:
            hint(LOC_RAW("Timing tools are not available for this clip."));
            break;
        case HarmonyCommandStatus::NoReference:
            hint(LOC_RAW("Show the lead's track in the note editor to use it as the reference."));
            break;
        case HarmonyCommandStatus::NoChange:
            hint(LOC_RAW("The timing already matches the reference."));
            break;
        case HarmonyCommandStatus::NoNotes:
            hint(LOC_RAW("No notes to edit."));
            break;
        case HarmonyCommandStatus::InvalidContent:
        case HarmonyCommandStatus::StaleContent:
        case HarmonyCommandStatus::CommitFailed:
            hint(LOC_RAW("The harmony edit could not be applied."));
            break;
    }
}

} // namespace OpenTune
