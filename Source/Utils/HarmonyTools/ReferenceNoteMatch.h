// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Reference matching for the harmony tools: notes of several contents in one TIMELINE time base,
// and the reference note with the largest time overlap.
//
// bestReference is ported from Sonaria's timingalign::bestReference
// (https://github.com/narusenia/sonaria, commit 8ab3aa49, Source/Audio/TimingAlign.h),
// Copyright (c) 2026 Narusenia and contributors, GNU AGPL v3. See NOTICE.txt.
#pragma once

#include "../ContentTimelineProjection.h"
#include "../Note.h"
#include "../TimeGrid.h"

#include <algorithm>
#include <cstddef>
#include <vector>

namespace OpenTune::HarmonyTools {

/** A time span in TIMELINE seconds (the arrangement / host playback time the piano roll draws). */
struct TimelineSpan
{
    double startSeconds = 0.0;
    double endSeconds = 0.0;
};

/** One note of a content, placed on the timeline. */
struct TimelineNote
{
    TimelineSpan span;                // timeline seconds (clipped to the placement window, see below)
    float effectivePitchHz = 0.0f;    // Note::getAdjustedPitch(); 0 for notes without pitch
    std::size_t contentIndex = 0;     // caller's index of the content the note belongs to
    std::size_t noteIndex = 0;        // index into that content's EditableContentSnapshot::notes
};

/**
 * The time chain of one placed content, as the piano roll uses it (PianoRollTimeMap):
 *
 *   source seconds --TimeGrid::tauForward--> content output seconds --projection--> timeline seconds
 *
 * Note::startTime/endTime, F0 frames and TimeGrid handle source_seconds are SOURCE seconds
 * (content-local, before time stretch). TimeHandle::output_seconds and
 * ContentTimelineProjection::content* are content OUTPUT seconds. The projection is the
 * placement's TimelineContentPlacement::projection (standalone: makePianoRollProjection;
 * ARA: makePianoRollLocalProjection; Capture: the segment projection).
 *
 * timeGrid is not owned; nullptr means identity (output == source). The caller keeps the
 * snapshot alive while the mapping is used.
 */
struct ContentTimelineMapping
{
    const TimeGridSnapshot* timeGrid = nullptr;
    ContentTimelineProjection projection;

    double sourceToOutput(double sourceSeconds) const noexcept
    {
        return timeGrid != nullptr ? timeGrid->tauForward(sourceSeconds) : sourceSeconds;
    }

    double outputToSource(double outputSeconds) const noexcept
    {
        return timeGrid != nullptr ? timeGrid->tauInverse(outputSeconds) : outputSeconds;
    }

    double sourceToTimeline(double sourceSeconds) const noexcept
    {
        return projection.projectContentTimeToTimeline(sourceToOutput(sourceSeconds));
    }

    double timelineToOutput(double timelineSeconds) const noexcept
    {
        return projection.projectTimelineTimeToContent(timelineSeconds);
    }

    double timelineToSource(double timelineSeconds) const noexcept
    {
        return outputToSource(timelineToOutput(timelineSeconds));
    }

    /** The timeline window the placement shows: [timelineStart, timelineStart + duration]. */
    TimelineSpan placementWindow() const noexcept
    {
        return {projection.timelineStartSeconds, projection.timelineEndSeconds()};
    }

    bool isValid() const noexcept { return projection.isValid(); }
};

/** The mapping of a snapshot-like object with a `timeGrid` shared_ptr member
    (EditableContentSnapshot). The snapshot must outlive the mapping. */
template <typename SnapshotT>
ContentTimelineMapping makeContentTimelineMapping(const SnapshotT& snapshot,
                                                  const ContentTimelineProjection& projection)
{
    return ContentTimelineMapping{snapshot.timeGrid.get(), projection};
}

/** A note's span on the timeline (not clipped to the placement window). */
inline TimelineSpan noteTimelineSpan(const Note& note, const ContentTimelineMapping& mapping) noexcept
{
    return {mapping.sourceToTimeline(note.startTime), mapping.sourceToTimeline(note.endTime)};
}

/**
 * Every note of a content on the timeline, in note order. Notes are clipped to the placement
 * window (a placement shows only its clip range); notes with no overlap with the window are
 * dropped, so they can never be matched. An invalid projection gives no notes.
 */
inline std::vector<TimelineNote> collectTimelineNotes(const std::vector<Note>& notes,
                                                      const ContentTimelineMapping& mapping,
                                                      std::size_t contentIndex)
{
    std::vector<TimelineNote> result;
    if (!mapping.isValid())
        return result;
    const auto window = mapping.placementWindow();
    result.reserve(notes.size());
    for (std::size_t i = 0; i < notes.size(); ++i) {
        const auto span = noteTimelineSpan(notes[i], mapping);
        const double start = std::max(span.startSeconds, window.startSeconds);
        const double end = std::min(span.endSeconds, window.endSeconds);
        if (!(end > start))
            continue;
        TimelineNote note;
        note.span = {start, end};
        note.effectivePitchHz = notes[i].getAdjustedPitch();
        note.contentIndex = contentIndex;
        note.noteIndex = i;
        result.push_back(note);
    }
    return result;
}

/** Adapter for a snapshot-like object with `notes` and `timeGrid` members (EditableContentSnapshot)
    and its placement projection: callers do not convert times themselves. */
template <typename SnapshotT>
std::vector<TimelineNote> collectTimelineNotes(const SnapshotT& snapshot,
                                               const ContentTimelineProjection& projection,
                                               std::size_t contentIndex)
{
    return collectTimelineNotes(snapshot.notes, makeContentTimelineMapping(snapshot, projection),
                                contentIndex);
}

/** Overlap of two spans in seconds (negative or 0 when they do not overlap; touching is 0). */
inline double overlapSeconds(TimelineSpan a, TimelineSpan b) noexcept
{
    return std::min(a.endSeconds, b.endSeconds) - std::max(a.startSeconds, b.startSeconds);
}

/** The reference with the largest time overlap with `own`, or -1 for none (touching spans do not
    overlap). Ties keep the first. */
inline int bestReference(TimelineSpan own, const std::vector<TimelineSpan>& references) noexcept
{
    int best = -1;
    double bestOverlap = 0.0;
    for (std::size_t i = 0; i < references.size(); ++i) {
        const double overlap = overlapSeconds(own, references[i]);
        if (overlap > bestOverlap) {
            bestOverlap = overlap;
            best = static_cast<int>(i);
        }
    }
    return best;
}

/** As above over timeline notes (several contents may be mixed in one list). With
    voicedOnly, notes without pitch (effectivePitchHz <= 0) are never chosen. */
inline int bestReference(TimelineSpan own, const std::vector<TimelineNote>& references,
                         bool voicedOnly = false) noexcept
{
    int best = -1;
    double bestOverlap = 0.0;
    for (std::size_t i = 0; i < references.size(); ++i) {
        if (voicedOnly && !(references[i].effectivePitchHz > 0.0f))
            continue;
        const double overlap = overlapSeconds(own, references[i].span);
        if (overlap > bestOverlap) {
            bestOverlap = overlap;
            best = static_cast<int>(i);
        }
    }
    return best;
}

} // namespace OpenTune::HarmonyTools
