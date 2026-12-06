// SPDX-License-Identifier: AGPL-3.0-or-later
#include "MultiContentInteraction.h"

#include "PianoRollTimeMap.h"
#include "../PianoRollComponent.h"
#include "../../../PluginProcessor.h"
#include "../../../Content/EditableContentSnapshot.h"
#include "../../../Utils/LocalizationManager.h"
#include "../../../Utils/PitchUtils.h"
#include "../../../Utils/ScaleUiMapping.h"

#include <algorithm>
#include <cmath>
#include <set>

namespace OpenTune {

namespace {

bool isMultiContentTool(ToolId tool, bool openDyne) noexcept
{
    return tool == ToolId::Select || (openDyne && tool == ToolId::Pitch);
}

bool sameSelection(const MultiContentNoteSelection& a, const MultiContentNoteSelection& b)
{
    if (a.keyCount() != b.keyCount())
        return false;
    for (const auto& [key, entry] : a.entries()) {
        const auto* other = b.find(key);
        if (other == nullptr || other->expectedNotesRevision != entry.expectedNotesRevision
            || other->noteIndices != entry.noteIndices)
            return false;
    }
    return true;
}

juce::String trackCountText(std::size_t notes, std::size_t contents, const char* pattern)
{
    return Loc::format(LOC_RAW(pattern), juce::String(static_cast<int>(notes)),
                       juce::String(static_cast<int>(contents)));
}

} // namespace

MultiContentInteraction::MultiContentInteraction(PianoRollComponent& owner) : owner_(owner) {}

// ── Selection ────────────────────────────────────────────────────────────────────────────────

MultiContentNoteSelection MultiContentInteraction::fullSelection() const
{
    MultiContentNoteSelection selection = others_;
    const auto primary = owner_.editedContentKey_;
    if (primary.isValid() && !owner_.interactionState_.noteSelection.empty())
        selection.add(primary, owner_.lastKnownNotesRevision_, owner_.interactionState_.noteSelection.selectedIndices);
    selection.setPrimaryKey(primary);
    return selection;
}

std::vector<const TimelineContentPlacement*> MultiContentInteraction::editablePlacements() const
{
    std::vector<const TimelineContentPlacement*> placements;
    for (const auto& placement : owner_.timelineContentPlacements_)
        // Same-track inactive content (Capture mode's other segments) is Editable only to keep its
        // waveform: never cross-selectable (click activates it instead).
        if (placement.isValid() && placement.role == PlacementRole::Editable && !placement.sameTrackInactive
            && placement.contentKey != owner_.editedContentKey_)
            placements.push_back(&placement);
    return placements;
}

bool MultiContentInteraction::validate()
{
    if (others_.empty() || drag_.has_value())
        return false;
    std::set<ContentKey> editableKeys;
    for (const auto* placement : editablePlacements())
        editableKeys.insert(placement->contentKey);

    std::vector<ContentKey> drop;
    for (const auto& [key, entry] : others_.entries()) {
        const auto snapshot = owner_.readSnapshotFor(key);
        if (editableKeys.count(key) == 0 || snapshot == nullptr
            || snapshot->notesRevision != entry.expectedNotesRevision
            || std::any_of(entry.noteIndices.begin(), entry.noteIndices.end(),
                           [&](int index) { return index >= static_cast<int>(snapshot->notes.size()); }))
            drop.push_back(key);
    }
    if (drop.empty())
        return false;
    owner_.parameterTargetWillChange(PianoRollComponent::Listener::ParameterTargetChangePolicy::Cancel);
    for (const auto& key : drop)
        others_.remove(key);
    owner_.parameterTargetDidChange();
    owner_.repaint();
    return true;
}

void MultiContentInteraction::narrowToPrimary()
{
    if (others_.empty())
        return;
    selectionWillChange();
    others_.clear();
    selectionDidChange();
}

void MultiContentInteraction::reset()
{
    cancelDrag();
    others_.clear();
    marqueeArmed_ = false;
    ownsPress_ = false;
}

void MultiContentInteraction::placementsChanged()
{
    if (drag_.has_value()) {
        std::set<ContentKey> editableKeys;
        for (const auto* placement : editablePlacements())
            editableKeys.insert(placement->contentKey);
        const auto primary = owner_.editedContentKey_;
        const bool lost = std::any_of(drag_->selection.entries().begin(), drag_->selection.entries().end(),
                                      [&](const auto& entry) {
                                          return entry.first != primary && editableKeys.count(entry.first) == 0;
                                      });
        if (!lost)
            return;
        // The release then commits nothing (ownsPress_ stays set, so the tool never sees it).
        cancelDrag();
        owner_.requestContentRedraw();
    }
    validate();
}

void MultiContentInteraction::selectionWillChange()
{
    owner_.parameterTargetWillChange(PianoRollComponent::Listener::ParameterTargetChangePolicy::Commit);
}

void MultiContentInteraction::selectionDidChange()
{
    owner_.parameterTargetDidChange();
    owner_.invalidateSelectionFeedback();
}

void MultiContentInteraction::announce(const juce::String& text)
{
    if (text.isNotEmpty())
        owner_.announceForAccessibility(text);
}

// ── Hit testing ──────────────────────────────────────────────────────────────────────────────

bool MultiContentInteraction::toolSupportsMultiContent() const noexcept
{
    return isMultiContentTool(owner_.currentTool_, owner_.isOpenDyne());
}

bool MultiContentInteraction::pressInNoteArea(const juce::MouseEvent& e) const noexcept
{
    return e.x >= owner_.getTimelineContentStartX()
        && e.y >= PianoRollComponent::rulerHeight_ + PianoRollComponent::timelineExtendedHitArea_
        && owner_.getTimelineViewportBounds().contains(e.getPosition());
}

int MultiContentInteraction::primaryNoteIndexAt(juce::Point<int> position) const
{
    if (owner_.findEditedPlacement() == nullptr)
        return -1;
    const auto& notes = owner_.getDisplayedNotes();
    // Topmost first: later notes draw over earlier ones.
    for (int index = static_cast<int>(notes.size()) - 1; index >= 0; --index)
        if (owner_.getNoteBounds(notes[static_cast<std::size_t>(index)]).contains(position))
            return index;
    return -1;
}

MultiContentInteraction::NoteHit MultiContentInteraction::hitTestEditableNote(juce::Point<int> position) const
{
    const auto viewport = owner_.getTimelineViewportBounds();
    if (!viewport.contains(position) || position.x < owner_.getTimelineContentStartX())
        return {};

    const auto mapper = owner_.makeViewMapper();
    const float semitone = owner_.pixelsPerSemitone_;
    const auto placements = editablePlacements();
    // Topmost first: placements later in the list draw over earlier ones.
    for (auto it = placements.rbegin(); it != placements.rend(); ++it) {
        const auto& placement = **it;
        const int clipStartX = mapper.timeToX(placement.projection.timelineStartSeconds);
        const int clipEndX = mapper.timeToX(placement.projection.timelineEndSeconds());
        if (position.x < clipStartX || position.x > clipEndX)
            continue;
        const auto snapshot = owner_.readSnapshotFor(placement.contentKey);
        if (snapshot == nullptr || snapshot->timeGrid == nullptr)
            continue;
        const PianoRollTimeMap map(placement.projection, *snapshot->timeGrid, mapper);
        for (int index = static_cast<int>(snapshot->notes.size()) - 1; index >= 0; --index) {
            const auto& note = snapshot->notes[static_cast<std::size_t>(index)];
            const float adjustedPitch = note.getAdjustedPitch();
            if (adjustedPitch <= 0.0f)
                continue;
            const int x1 = map.sourceToX(note.startTime);
            const int x2 = map.sourceToX(note.endTime);
            const float y = mapper.midiToY(mapper.freqToMidi(adjustedPitch)) - semitone * 0.5f;
            const auto bounds = juce::Rectangle<int>(x1, static_cast<int>(std::floor(y)), std::max(1, x2 - x1),
                                                     std::max(1, static_cast<int>(std::ceil(semitone))))
                                    .expanded(2)
                                    .translated(0, PianoRollComponent::rulerHeight_);
            if (bounds.contains(position))
                return {&placement, placement.contentKey, index, snapshot->notesRevision};
        }
    }
    return {};
}

MultiContentNoteSelection MultiContentInteraction::editableNotesInRect(juce::Rectangle<int> area) const
{
    MultiContentNoteSelection selection;
    const auto mapper = owner_.makeViewMapper();
    const auto midiAt = [&](int y) {
        return juce::jlimit(PianoRollComponent::minMidi_, PianoRollComponent::maxMidi_,
                            mapper.freqToMidi(mapper.yToFreq(static_cast<float>(y - PianoRollComponent::rulerHeight_))));
    };
    // Same pitch rule as the single-content marquee (handleSelectDrag): ±0.5 semitone.
    const float minMidi = std::min(midiAt(area.getY()), midiAt(area.getBottom()));
    const float maxMidi = std::max(midiAt(area.getY()), midiAt(area.getBottom()));
    for (const auto* placement : editablePlacements()) {
        const auto snapshot = owner_.readSnapshotFor(placement->contentKey);
        if (snapshot == nullptr || snapshot->timeGrid == nullptr)
            continue;
        const int clipStartX = mapper.timeToX(placement->projection.timelineStartSeconds);
        const int clipEndX = mapper.timeToX(placement->projection.timelineEndSeconds());
        const int left = std::max(area.getX(), clipStartX);
        const int right = std::min(area.getRight(), clipEndX);
        if (right <= left)
            continue;
        const PianoRollTimeMap map(placement->projection, *snapshot->timeGrid, mapper);
        std::vector<int> indices;
        for (int index = 0; index < static_cast<int>(snapshot->notes.size()); ++index) {
            const auto& note = snapshot->notes[static_cast<std::size_t>(index)];
            const float adjustedPitch = note.getAdjustedPitch();
            if (adjustedPitch <= 0.0f)
                continue;
            const int x1 = map.sourceToX(note.startTime);
            const int x2 = map.sourceToX(note.endTime);
            const float noteMidi = mapper.freqToMidi(adjustedPitch);
            if (x2 > left && x1 < right && noteMidi >= minMidi - 0.5f && noteMidi <= maxMidi + 0.5f)
                indices.push_back(index);
        }
        // Shared content on two placements: add() unions the indices of the one key.
        selection.add(placement->contentKey, snapshot->notesRevision, indices);
    }
    return selection;
}

void MultiContentInteraction::selectAllEditable()
{
    MultiContentNoteSelection all;
    for (const auto* placement : editablePlacements()) {
        const auto snapshot = owner_.readSnapshotFor(placement->contentKey);
        if (snapshot == nullptr)
            continue;
        std::vector<int> indices(snapshot->notes.size());
        for (std::size_t i = 0; i < indices.size(); ++i)
            indices[i] = static_cast<int>(i);
        all.add(placement->contentKey, snapshot->notesRevision, indices);
    }
    if (all.empty() && others_.empty())
        return;
    selectionWillChange();
    others_ = std::move(all);
    selectionDidChange();
}

// ── Mouse ────────────────────────────────────────────────────────────────────────────────────

bool MultiContentInteraction::mouseDown(const juce::MouseEvent& e)
{
    ownsPress_ = false;
    marqueeArmed_ = false;
    if (e.mods.isPopupMenu() || !e.mods.isLeftButtonDown() || !pressInNoteArea(e))
        return false;

    if (!toolSupportsMultiContent()) {
        // Single-content tools: narrow first so they never act beside a stale cross-track selection.
        narrowToPrimary();
        return false;
    }
    if (!owner_.readContentSnapshot_)
        return false;
    validate();
    // No cross-track selection and nothing Editable shown: the single-content path, untouched.
    if (others_.empty() && editablePlacements().empty())
        return false;

    const bool toggle = e.mods.isCtrlDown() || e.mods.isCommandDown();
    const bool extend = e.mods.isShiftDown();
    auto& primarySelection = owner_.interactionState_.noteSelection;

    // Hit order: a primary note drawn under the press (the active track is drawn on top), then an
    // Editable note drawn there, then a primary note within the tool's pitch tolerance.
    auto primaryHit = owner_.findEditedPlacement() != nullptr ? owner_.toolHandler_->hitTestPressedNote(e)
                                                              : PianoRollToolHandler::NoteHitResult{};
    const int drawnPrimary = primaryNoteIndexAt(e.getPosition());
    const auto hit = hitTestEditableNote(e.getPosition());
    if (drawnPrimary < 0 && hit.valid())
        primaryHit = {};
    else if (primaryHit.noteIndex < 0)
        primaryHit.noteIndex = drawnPrimary;
    if (primaryHit.noteIndex >= 0) {
        if (!active() || toggle || extend)
            return false; // the tool selects on the primary key; other keys stay selected
        if (primaryHit.edge == NoteResizeEdge::None && primarySelection.isSelected(primaryHit.noteIndex)) {
            beginDrag(owner_.editedContentKey_, primaryHit.noteIndex, e);
            return true;
        }
        // A plain click on an unselected note replaces the selection; a resize edge is single-content.
        narrowToPrimary();
        return false;
    }

    if (!hit.valid()) {
        // Empty space or an F0 stretch: the tool replaces its selection, so drop the other
        // keys (a marquee that starts here re-adds what it covers).
        if (active() && !toggle && !extend)
            narrowToPrimary();
        return false;
    }

    ownsPress_ = true;
    owner_.grabKeyboardFocus();
    if (toggle) {
        selectionWillChange();
        others_.toggle(hit.key, hit.notesRevision, hit.noteIndex);
        selectionDidChange();
        return true;
    }
    if (extend) {
        selectionWillChange();
        others_.add(hit.key, hit.notesRevision, {hit.noteIndex});
        selectionDidChange();
        return true;
    }
    if (!others_.contains(hit.key, hit.noteIndex)) {
        selectionWillChange();
        primarySelection.clear();
        owner_.interactionState_.frameSelection.clear();
        others_.clear();
        others_.add(hit.key, hit.notesRevision, {hit.noteIndex});
        selectionDidChange();
    }
    beginDrag(hit.key, hit.noteIndex, e);
    return true;
}

void MultiContentInteraction::afterToolMouseDown(const juce::MouseEvent& e)
{
    const auto& state = owner_.interactionState_;
    if (state.noteResize.isResizing) {
        // Resizing (timing) is single-content.
        narrowToPrimary();
        return;
    }
    marqueeArmed_ = toolSupportsMultiContent() && !editablePlacements().empty()
        && (state.emptySpaceIntent.active || state.selection.isSelectingArea);
    if (marqueeArmed_)
        marqueeOrigin_ = e.getPosition();
}

bool MultiContentInteraction::mouseDrag(const juce::MouseEvent& e)
{
    if (!ownsPress_)
        return false;
    if (!drag_.has_value())
        return true; // a toggle/extend click: nothing to drag
    const auto targets = dragTargets(e);
    if (targets.size() != drag_->lastTargets.size()
        || !std::equal(targets.begin(), targets.end(), drag_->lastTargets.begin(),
                       [](const MultiContentPitchTarget& a, const MultiContentPitchTarget& b) {
                           return a.key == b.key && a.noteIndex == b.noteIndex
                               && std::abs(a.value - b.value) < 1.0e-6;
                       }))
        updateDragPreview(targets);
    drag_->moved = true;

    // Audition the anchor note's new pitch, as the single-content drag does.
    if (owner_.processor_ != nullptr) {
        const auto snapshot = previewSnapshotFor(drag_->anchorKey);
        const auto& notes = snapshot != nullptr ? snapshot->notes : drag_->base.at(drag_->anchorKey)->notes;
        if (drag_->anchorIndex >= 0 && drag_->anchorIndex < static_cast<int>(notes.size())) {
            const auto& anchor = notes[static_cast<std::size_t>(drag_->anchorIndex)];
            const float hz = anchor.getAdjustedPitch();
            if (hz > 0.0f && std::abs(hz - drag_->lastAuditionHz) > 1.0e-4f) {
                drag_->lastAuditionHz = hz;
                owner_.processor_->auditionNotePitch(drag_->anchorKey, anchor.startTime, anchor.endTime, hz);
            }
        }
    }
    return true;
}

void MultiContentInteraction::afterToolMouseDrag(const juce::MouseEvent& e)
{
    if (!marqueeArmed_ || !owner_.interactionState_.selection.isSelectingArea)
        return;
    const auto area = juce::Rectangle<int>(marqueeOrigin_, e.getPosition());
    auto selection = editableNotesInRect(area);
    if (sameSelection(selection, others_))
        return;
    others_ = std::move(selection);
    owner_.invalidateSelectionFeedback();
}

void MultiContentInteraction::beforeToolMouseUp(const juce::MouseEvent& e)
{
    if (!marqueeArmed_)
        return;
    marqueeArmed_ = false;
    const auto& state = owner_.interactionState_;
    if (state.selection.isSelectingArea) {
        // The tool's mouseUp notifies the parameter target after this, so the panel sees both.
        others_ = editableNotesInRect(juce::Rectangle<int>(marqueeOrigin_, e.getPosition()));
        owner_.invalidateSelectionFeedback();
    } else if (state.emptySpaceIntent.active && e.getPosition().getDistanceFrom(marqueeOrigin_) <= owner_.dragThreshold_) {
        narrowToPrimary(); // plain click on empty space clears everything
    }
}

bool MultiContentInteraction::mouseUp(const juce::MouseEvent& e)
{
    if (!ownsPress_)
        return false;
    ownsPress_ = false;
    if (drag_.has_value())
        finishDrag(e);
    return true;
}

bool MultiContentInteraction::mouseDoubleClick(const juce::MouseEvent& e)
{
    if (e.mods.isPopupMenu() || !toolSupportsMultiContent() || !pressInNoteArea(e))
        return false;
    if (primaryNoteIndexAt(e.getPosition()) >= 0)
        return false;
    const auto hit = hitTestEditableNote(e.getPosition());
    if (!hit.valid())
        return false;
    // Double-click on an Editable note activates its track (the first click selected it).
    cancelDrag();
    ownsPress_ = false;
    const ContentKey key = hit.key;
    const juce::String trackKey = hit.placement->trackKey;
    owner_.referenceActivationPress_ = true;
    owner_.listeners_.call([&](PianoRollComponent::Listener& l) { l.referencePlacementActivationRequested(key, trackKey); });
    return true;
}

bool MultiContentInteraction::mouseMove(const juce::MouseEvent& e)
{
    if (owner_.currentTool_ != ToolId::Select || e.mods.isAnyModifierKeyDown() || !pressInNoteArea(e)
        || editablePlacements().empty() || primaryNoteIndexAt(e.getPosition()) >= 0)
        return false;
    if (!hitTestEditableNote(e.getPosition()).valid())
        return false;
    owner_.setMouseCursor(juce::MouseCursor::UpDownLeftRightResizeCursor);
    return true;
}

// ── Drag ─────────────────────────────────────────────────────────────────────────────────────

void MultiContentInteraction::beginDrag(ContentKey key, int noteIndex, const juce::MouseEvent& e)
{
    ownsPress_ = true;
    Drag drag;
    drag.start = e.getPosition();
    drag.anchorKey = key;
    drag.anchorIndex = noteIndex;
    drag.selection = fullSelection();
    for (const auto& [selectedKey, entry] : drag.selection.entries()) {
        auto snapshot = owner_.readSnapshotFor(selectedKey);
        if (snapshot == nullptr || snapshot->notesRevision != entry.expectedNotesRevision)
            return; // stale: no drag (validate() cleans up on the next tick)
        drag.base[selectedKey] = std::move(snapshot);
    }
    if (drag.base.count(key) == 0)
        return;
    drag_ = std::move(drag);
}

std::vector<MultiContentPitchTarget> MultiContentInteraction::dragTargets(const juce::MouseEvent& e) const
{
    std::vector<MultiContentPitchTarget> targets;
    if (!drag_.has_value())
        return targets;
    const auto mapper = owner_.makeViewMapper();
    const float startF0 = mapper.yToFreq(static_cast<float>(drag_->start.y - PianoRollComponent::rulerHeight_));
    const float currentF0 = mapper.yToFreq(static_cast<float>(e.y - PianoRollComponent::rulerHeight_));
    const float deltaSemitones = startF0 > 0.0f && currentF0 > 0.0f ? 12.0f * std::log2(currentF0 / startF0) : 0.0f;

    const auto mode = owner_.toolHandler_->dragPitchStepMode(e.mods.isAltDown());
    const auto& anchorNotes = drag_->base.at(drag_->anchorKey)->notes;
    if (drag_->anchorIndex < 0 || drag_->anchorIndex >= static_cast<int>(anchorNotes.size()))
        return targets;
    const float wholeMove = NotePitchStep::wholeMoveDeltaSemitones(
        anchorNotes[static_cast<std::size_t>(drag_->anchorIndex)], deltaSemitones, mode);

    for (const auto& [key, entry] : drag_->selection.entries()) {
        const auto& notes = drag_->base.at(key)->notes;
        for (const int index : entry.noteIndices) {
            if (index < 0 || index >= static_cast<int>(notes.size()))
                continue;
            const auto& baseline = notes[static_cast<std::size_t>(index)];
            const float offset = NotePitchStep::dragPitchOffset(baseline, wholeMove, mode);
            if (std::abs(offset - baseline.pitchOffset) <= 0.001f)
                continue;
            MultiContentPitchTarget target;
            target.key = key;
            target.noteIndex = index;
            target.expectedNotesRevision = entry.expectedNotesRevision;
            target.kind = MultiContentPitchTarget::Kind::SetPitchOffset;
            target.value = offset;
            targets.push_back(target);
        }
    }
    return targets;
}

void MultiContentInteraction::updateDragPreview(const std::vector<MultiContentPitchTarget>& targets)
{
    if (!drag_.has_value())
        return;
    drag_->lastTargets = targets;

    // Notes-only preview per key (curves bake on mouse-up); the damage is each key's old
    // and new note rectangles through every placement of that key.
    std::map<ContentKey, std::shared_ptr<const EditableContentSnapshot>> next;
    if (!targets.empty() && owner_.contentCommands_ != nullptr) {
        MultiContentNoteEdit edit(*owner_.contentCommands_);
        const auto preview = edit.previewPitchTargets(targets);
        if (preview.status == MultiContentEditStatus::Ready)
            for (const auto& key : preview.keys)
                if (key.changed)
                    next[key.key] = MultiContentPreview::makeSnapshot(key);
    }

    std::set<ContentKey> keys;
    for (const auto& [key, snapshot] : preview_) keys.insert(key);
    for (const auto& [key, snapshot] : next) keys.insert(key);
    auto previous = std::move(preview_);
    preview_ = std::move(next);
    for (const auto& key : keys) {
        const auto base = drag_->base.count(key) != 0 ? drag_->base.at(key) : owner_.readSnapshotFor(key);
        if (base == nullptr)
            continue;
        const auto before = previous.count(key) != 0 ? previous.at(key) : base;
        const auto after = preview_.count(key) != 0 ? preview_.at(key) : base;
        owner_.invalidateLiveNotesForKey(key, before->notes, after->notes);
    }
}

void MultiContentInteraction::clearPreview()
{
    if (preview_.empty())
        return;
    auto previous = std::move(preview_);
    preview_.clear();
    for (const auto& [key, snapshot] : previous) {
        const auto committed = owner_.readSnapshotFor(key);
        owner_.invalidateLiveNotesForKey(key, snapshot->notes,
                                         committed != nullptr ? committed->notes : snapshot->notes);
    }
}

void MultiContentInteraction::cancelDrag()
{
    if (!drag_.has_value())
        return;
    if (drag_->lastAuditionHz > 0.0f)
        owner_.stopNotePitchAudition();
    drag_.reset();
    clearPreview();
}

void MultiContentInteraction::finishDrag(const juce::MouseEvent& e)
{
    if (!drag_.has_value())
        return;
    if (drag_->lastAuditionHz > 0.0f)
        owner_.stopNotePitchAudition();
    const bool moved = drag_->moved;
    // Final snapping with the modifiers held at release (as the single-content drag).
    const auto targets = moved ? dragTargets(e) : std::vector<MultiContentPitchTarget>{};
    const auto selection = std::move(drag_->selection);
    const auto before = std::move(drag_->base);
    drag_.reset();
    if (targets.empty() || owner_.contentCommands_ == nullptr) {
        clearPreview();
        return;
    }

    MultiContentEditResult result;
    {
        ContentEditBatchScope batch(*owner_.contentCommands_);
        MultiContentNoteEdit edit(*owner_.contentCommands_);
        result = edit.applyPitchTargets(targets, owner_.getCurrentAutoTuneParams(), LOC_RAW("Move note"));
    }
    clearPreview();
    if (result.applied()) {
        adoptResult(result, &selection, before);
        announce(describeResult(result, "Moved {0} notes on {1} tracks"));
    } else {
        afterFailedEdit();
    }
}

std::shared_ptr<const EditableContentSnapshot> MultiContentInteraction::previewSnapshotFor(ContentKey key) const
{
    const auto it = preview_.find(key);
    return it != preview_.end() ? it->second : nullptr;
}

// ── Results ──────────────────────────────────────────────────────────────────────────────────

std::map<ContentKey, std::shared_ptr<const EditableContentSnapshot>> MultiContentInteraction::snapshotsOf(
    const MultiContentNoteSelection& selection) const
{
    std::map<ContentKey, std::shared_ptr<const EditableContentSnapshot>> snapshots;
    for (const auto& [key, entry] : selection.entries())
        if (auto snapshot = owner_.readSnapshotFor(key))
            snapshots[key] = std::move(snapshot);
    return snapshots;
}

void MultiContentInteraction::adoptResult(const MultiContentEditResult& result,
                                          const MultiContentNoteSelection* keep,
                                          const std::map<ContentKey, std::shared_ptr<const EditableContentSnapshot>>& before)
{
    selectionWillChange();
    const auto primary = owner_.editedContentKey_;
    for (const auto& key : result.keys) {
        if (key.snapshot == nullptr)
            continue;
        // Value edits keep note times: every note selected before stays selected (matched by time).
        std::vector<int> indices;
        if (keep != nullptr) {
            const auto* entry = keep->find(key.key);
            const auto base = before.find(key.key);
            indices = entry != nullptr && base != before.end() && base->second != nullptr
                ? MultiContentNoteEdit::reselect(key.snapshot->notes, base->second->notes, entry->noteIndices)
                : key.noteIndices;
        }
        if (key.key == primary) {
            // The piano roll's own commit sync (notes cache, curve, revisions, redraw).
            owner_.applyCommittedContentEditSync(key.snapshot);
            owner_.invalidateEqPopup();
            owner_.interactionState_.noteSelection.setFromIndices(indices, static_cast<int>(key.snapshot->notes.size()));
        } else {
            others_.remove(key.key);
            others_.add(key.key, key.snapshot->notesRevision, indices);
        }
    }
    owner_.requestContentRedraw();
    owner_.listeners_.call([](PianoRollComponent::Listener& listener) { listener.contentEdited(); });
    selectionDidChange();
}

void MultiContentInteraction::afterFailedEdit()
{
    // Stale or failed: nothing was committed. Re-read the primary notes and drop stale keys.
    owner_.refreshEditedContentNotes();
    validate();
    owner_.requestContentRedraw();
    announce(LOC_RAW("Could not apply"));
}

juce::String MultiContentInteraction::describeResult(const MultiContentEditResult& result, const char* action) const
{
    std::size_t notes = 0;
    for (const auto& key : result.keys)
        notes += key.noteIndices.size();
    return trackCountText(notes, result.keys.size(), action);
}

// ── Operations ───────────────────────────────────────────────────────────────────────────────

MultiContentEditResult MultiContentInteraction::deleteSelected()
{
    MultiContentEditResult result;
    if (owner_.contentCommands_ == nullptr)
        return result;
    const auto selection = fullSelection();
    const auto noteCount = selection.noteCount();
    const auto contentCount = selection.keyCount();
    {
        ContentEditBatchScope batch(*owner_.contentCommands_);
        MultiContentNoteEdit edit(*owner_.contentCommands_);
        result = edit.apply(selection, MultiContentNoteOp::deleteNotes(), owner_.getCurrentAutoTuneParams(),
                            LOC_RAW("Delete note"));
    }
    if (result.applied()) {
        adoptResult(result, nullptr, {});
        announce(trackCountText(noteCount, contentCount, "Deleted {0} notes on {1} tracks"));
    } else if (result.status != MultiContentEditStatus::NoChange) {
        afterFailedEdit();
    }
    return result;
}

MultiContentEditResult MultiContentInteraction::transposeByKeyboard(const NotePitchStep::KeyStep& step)
{
    MultiContentEditResult result;
    if (owner_.contentCommands_ == nullptr)
        return result;
    const auto mode = owner_.toolHandler_->keyboardPitchStepMode();
    std::vector<MultiContentPitchTarget> targets;
    const auto selection = fullSelection();
    const auto before = snapshotsOf(selection);
    for (const auto& [key, entry] : selection.entries()) {
        const auto found = before.find(key);
        const auto snapshot = found != before.end() ? found->second : nullptr;
        if (snapshot == nullptr || snapshot->notesRevision != entry.expectedNotesRevision) {
            afterFailedEdit();
            result.status = MultiContentEditStatus::StaleRevision;
            return result;
        }
        for (const int index : entry.noteIndices) {
            if (index < 0 || index >= static_cast<int>(snapshot->notes.size()))
                continue;
            const auto& note = snapshot->notes[static_cast<std::size_t>(index)];
            const float offset = NotePitchStep::keyTargetMidi(note, step, mode) - PitchUtils::freqToMidi(note.pitch);
            if (std::abs(offset - note.pitchOffset) <= 0.001f)
                continue;
            targets.push_back({key, index, entry.expectedNotesRevision,
                               MultiContentPitchTarget::Kind::SetPitchOffset, offset});
        }
    }
    if (targets.empty()) {
        result.status = MultiContentEditStatus::NoChange;
        return result;
    }
    {
        ContentEditBatchScope batch(*owner_.contentCommands_);
        MultiContentNoteEdit edit(*owner_.contentCommands_);
        result = edit.applyPitchTargets(targets, owner_.getCurrentAutoTuneParams(), LOC_RAW("Move note"));
    }
    if (result.applied()) {
        adoptResult(result, &selection, before);
        announce(describeResult(result, "Moved {0} notes on {1} tracks"));
    } else if (result.status != MultiContentEditStatus::NoChange) {
        afterFailedEdit();
    }
    return result;
}

MultiContentEditResult MultiContentInteraction::snapToScale()
{
    MultiContentEditResult result;
    if (owner_.contentCommands_ == nullptr)
        return result;
    // The editor's scale for every key, as the single-content SNAP (chromatic = no scale).
    const auto scale = makeScaleSnapConfigFromUi(owner_.scaleRootNote_, owner_.scaleType_).value_or(ScaleSnapConfig{});
    const auto selection = fullSelection();
    const auto before = snapshotsOf(selection);
    {
        ContentEditBatchScope batch(*owner_.contentCommands_);
        MultiContentNoteEdit edit(*owner_.contentCommands_);
        result = edit.apply(selection, MultiContentNoteOp::snapToScale(scale), owner_.getCurrentAutoTuneParams(),
                            LOC_RAW("Pitch snap"));
    }
    if (result.applied()) {
        adoptResult(result, &selection, before);
        announce(describeResult(result, "Snapped {0} notes on {1} tracks"));
    } else if (result.status != MultiContentEditStatus::NoChange) {
        afterFailedEdit();
    }
    return result;
}

AudioEditingScheme::ParameterEditResult MultiContentInteraction::editParameter(AudioEditingScheme::ParameterId id,
                                                                                float value)
{
    AudioEditingScheme::ParameterEditResult out;
    out.status = AudioEditingScheme::ParameterEditStatus::Failed;
    if (owner_.contentCommands_ == nullptr || id == AudioEditingScheme::ParameterId::NoteSplit)
        return out;
    MultiContentEditResult result;
    const auto selection = fullSelection();
    const auto before = snapshotsOf(selection);
    {
        ContentEditBatchScope batch(*owner_.contentCommands_);
        MultiContentNoteEdit edit(*owner_.contentCommands_);
        result = edit.apply(selection, MultiContentNoteOp::setParameter(id, value),
                            owner_.getCurrentAutoTuneParams(), LOC_RAW("Edit note"));
    }
    if (result.applied()) {
        adoptResult(result, &selection, before);
        out.status = AudioEditingScheme::ParameterEditStatus::Applied;
        out.changed = true;
    } else if (result.status == MultiContentEditStatus::NoChange) {
        out.status = AudioEditingScheme::ParameterEditStatus::Applied;
        out.changed = false;
    } else {
        afterFailedEdit();
    }
    return out;
}

std::optional<MultiContentInteraction::ParameterReadout> MultiContentInteraction::parameterReadout() const
{
    if (!active() || owner_.contentCommands_ == nullptr)
        return std::nullopt;
    MultiContentNoteEdit edit(*owner_.contentCommands_);
    const auto summary = edit.summarizeParameters(fullSelection());
    if (summary.noteCount == 0)
        return std::nullopt;
    ParameterReadout readout;
    // A stored retune speed < 0 follows the default.
    float retune = summary.retuneSpeed.value.value_or(owner_.currentRetuneSpeed_);
    if (retune < 0.0f)
        retune = owner_.currentRetuneSpeed_;
    readout.retuneSpeedPercent = juce::jlimit(0.0f, 100.0f, retune * 100.0f);
    readout.vibratoDepth = juce::jlimit(0.0f, 100.0f, summary.vibratoDepth.value.value_or(owner_.currentVibratoDepth_));
    readout.vibratoRate = juce::jlimit(3.0f, 12.0f, summary.vibratoRate.value.value_or(owner_.currentVibratoRate_));
    readout.retuneSpeedMixed = summary.retuneSpeed.mixed;
    readout.vibratoDepthMixed = summary.vibratoDepth.mixed;
    readout.vibratoRateMixed = summary.vibratoRate.mixed;
    readout.noteCount = summary.noteCount;
    readout.contentCount = summary.contentCount;
    return readout;
}

MultiContentCapabilities MultiContentInteraction::capabilities() const
{
    if (owner_.contentCommands_ == nullptr)
        return {};
    MultiContentNoteEdit edit(*owner_.contentCommands_);
    return edit.capabilities(fullSelection());
}

// ── Keyboard ─────────────────────────────────────────────────────────────────────────────────

bool MultiContentInteraction::keyPressed(const juce::KeyPress& key)
{
    using Id = KeyShortcutConfig::ShortcutId;
    if (drag_.has_value()) {
        // Keys wait for the drag to end; Escape abandons it (the release then commits nothing).
        if (owner_.matchesShortcut(Id::CancelSelection, key))
            cancelDrag();
        return true;
    }

    validate();
    const bool hasEditable = !editablePlacements().empty();

    // Select All: the tool selects the primary notes (with its speech), then every Editable placement.
    if (hasEditable && owner_.matchesShortcut(Id::SelectAll, key)) {
        owner_.toolHandler_->keyPressed(key);
        selectAllEditable();
        if (active())
            announce(trackCountText(fullSelection().noteCount(), fullSelection().keyCount(),
                                    "Selected {0} notes on {1} tracks"));
        return true;
    }
    if (!active())
        return false;

    const auto tool = owner_.currentTool_;
    if (owner_.matchesShortcut(Id::CancelSelection, key)) {
        // First Escape clears the cross-track selection (the next one does what Escape did before).
        selectionWillChange();
        others_.clear();
        owner_.interactionState_.noteSelection.clear();
        owner_.interactionState_.frameSelection.clear();
        selectionDidChange();
        return true;
    }
    if (owner_.matchesShortcut(Id::Delete, key)) {
        if (tool == ToolId::TimeTool)
            return false;
        deleteSelected();
        return true;
    }

    const auto mods = key.getModifiers();
    const int code = key.getKeyCode();
    const bool upOrDown = code == juce::KeyPress::upKey || code == juce::KeyPress::downKey;
    const bool openDyne = owner_.isOpenDyne();
    const bool valueTool = openDyne
        && (tool == ToolId::PitchModulation || tool == ToolId::PitchDrift || tool == ToolId::VolumeEnvelope);
    const bool accessibility = owner_.accessibilityModeEnabled();
    const bool plain = !mods.isAnyModifierKeyDown();
    const bool command = mods.isCtrlDown() || mods.isCommandDown();
    const bool ctrlOnly = command && !mods.isShiftDown() && !mods.isAltDown();
    const bool ctrlShift = command && mods.isShiftDown() && !mods.isAltDown();
    const bool altOnly = mods.isAltDown() && !mods.isShiftDown() && !command;
    const bool isResetKey = code == 'R' || code == 'r';

    // A key the user bound to something else keeps that meaning.
    const auto boundElsewhere = [&] {
        return KeyShortcutConfig::findShortcutForBinding(
                   owner_.shortcutSettings_, KeyShortcutConfig::KeyBinding(code, mods),
                   openDyne ? KeyShortcutConfig::kPianoRollOpenDyneScope : KeyShortcutConfig::kPianoRollOpenTuneScope)
            != KeyShortcutConfig::ShortcutId::Count;
    };

    if (upOrDown && !valueTool) {
        NotePitchStep::KeyStep step;
        step.direction = code == juce::KeyPress::upKey ? 1 : -1;
        if (!accessibility) {
            if (!plain)
                return false;
        } else {
            if (plain)
                return false; // says which keys edit (the tool's hint)
            if (!(ctrlOnly || ctrlShift || altOnly) || boundElsewhere())
                return false;
            step.fineCents = ctrlShift;
            step.semitoneIgnoringScale = altOnly;
        }
        transposeByKeyboard(step);
        return true;
    }
    if (accessibility && plain && isResetKey && !boundElsewhere() && !valueTool) {
        NotePitchStep::KeyStep step;
        step.resetToSung = true;
        transposeByKeyboard(step);
        return true;
    }

    // Single-content keys: narrow to the primary key, then let them run unchanged.
    const bool leftRight = code == juce::KeyPress::leftKey || code == juce::KeyPress::rightKey;
    const bool navigation = leftRight || code == juce::KeyPress::homeKey || code == juce::KeyPress::endKey
        || code == juce::KeyPress::returnKey;
    const bool noteKey = code == 'X' || code == 'x' || code == 'J' || code == 'j';
    if ((upOrDown && valueTool) || navigation || (accessibility && noteKey)
        || owner_.matchesShortcut(Id::Copy, key) || owner_.matchesShortcut(Id::Cut, key)
        || owner_.matchesShortcut(Id::Paste, key) || owner_.matchesShortcut(Id::DuplicateClip, key))
        narrowToPrimary();
    return false;
}

// ── Drawing ──────────────────────────────────────────────────────────────────────────────────

void MultiContentInteraction::drawSelectionHighlights(juce::Graphics& g,
                                                      const PianoRollRenderer::ContentRenderItems* shared)
{
    if (others_.empty())
        return;

    PianoRollRenderer::RenderContext ctx;
    ctx.width = owner_.getTimelineViewportBounds().getWidth();
    ctx.height = owner_.getTimelineContentViewportHeight();
    ctx.pianoKeyWidth = PianoRollComponent::pianoKeyWidth_;
    ctx.contentStartX = owner_.getTimelineContentStartX();
    ctx.rulerHeight = 0;
    ctx.pixelsPerSecond = owner_.camera_.pixelsPerSecond;
    ctx.pixelsPerSemitone = owner_.pixelsPerSemitone_;
    ctx.minMidi = PianoRollComponent::minMidi_;
    ctx.maxMidi = PianoRollComponent::maxMidi_;
    ctx.coords = owner_.makeViewMapper();

    juce::Graphics::ScopedSaveState ss(g);
    g.addTransform(juce::AffineTransform::translation(0.0f, static_cast<float>(PianoRollComponent::rulerHeight_)));

    std::map<ContentKey, PianoRollRenderer::ContentRenderItem> built;
    for (const auto* placement : editablePlacements()) {
        const auto* entry = others_.find(placement->contentKey);
        if (entry == nullptr)
            continue;
        const PianoRollRenderer::ContentRenderItem* item = nullptr;
        if (shared != nullptr) {
            const auto it = shared->find(placement->contentKey);
            if (it != shared->end())
                item = &it->second;
        }
        if (item == nullptr) {
            auto it = built.find(placement->contentKey);
            if (it == built.end()) {
                auto fresh = owner_.buildContentRenderItem(placement->contentKey);
                if (!fresh.has_value())
                    continue;
                it = built.emplace(placement->contentKey, std::move(*fresh)).first;
            }
            item = &it->second;
        }
        // Stale entries are never drawn (validate() drops them on the next tick).
        if (item->committedSnapshot == nullptr
            || item->committedSnapshot->notesRevision != entry->expectedNotesRevision)
            continue;
        owner_.renderer_->drawSelectedNoteHighlights(g, ctx, PianoRollRenderer::PlacedContent{*placement, *item},
                                                     entry->noteIndices);
    }
}

} // namespace OpenTune
