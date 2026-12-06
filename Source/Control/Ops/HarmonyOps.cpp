// SPDX-License-Identifier: AGPL-3.0-or-later
#include "HarmonyOps.h"

#include "EditSupport.h"
#include "OpsSupport.h"
#include "TrackSupport.h"
#include "WriteEnvelope.h"

#include "Content/EditableContentSnapshot.h"
#include "Control/Edit/ControlUndoId.h"
#include "Control/Edit/TimeGridOps.h"
#include "PluginProcessor.h"
#include "Standalone/StandaloneUiControl.h"
#include "StandaloneArrangement.h"
#include "Utils/HarmonyTools/HarmonyCommands.h"
#include "Utils/PianoRollEditAction.h"
#include "Utils/ScaleUiMapping.h"
#include "Utils/TimeGridEditAction.h"
#include "Utils/UndoActionNames.h"
#include "Utils/UndoManager.h"

#include <algorithm>
#include <cmath>
#include <set>

namespace OpenTune {

namespace {

using namespace HarmonyTools;

/** Changes lists at most this many notes. */
constexpr std::size_t kMaxListedNotes = 200;
constexpr std::size_t kMaxTargets = 16;
constexpr std::size_t kMaxReferenceTracks = 32;

bool failWith(ControlParamReader& reader, std::string& why)
{
    why = reader.why();
    return false;
}

bool reject(ControlParamReader& reader, std::string& why, std::string message)
{
    reader.fail(std::move(message));
    return failWith(reader, why);
}

JsonValue contentRef(const std::string& contentId)
{
    auto ref = JsonValue::object();
    ref.appendMember("contentId", JsonValue::string(contentId));
    return ref;
}

// ---- Shared params ---------------------------------------------------------------------------------

/** The notes a call works on: indices (start-time order), a content range, or all (also when absent). */
struct HarmonySelect
{
    enum class Kind {
        All,
        Indices,
        Range
    };
    Kind kind = Kind::All;
    std::vector<std::size_t> indices;
    double startSec = 0.0;
    double endSec = 0.0;
};

/** select: exactly one of indices (1 to 1000 unique non-negative integers), range (a content range) and all. */
bool parseSelect(const JsonValue* value, HarmonySelect& out, ControlParamReader& outer)
{
    if (value == nullptr)
        return true;
    if (!value->isObject() || value->size() != 1)
        return outer.fail("select must be an object with exactly one of indices, range and all");
    if (const JsonValue* indices = value->find("indices")) {
        if (!indices->isArray() || indices->size() < 1 || indices->size() > 1000)
            return outer.fail("select.indices must be an array of 1 to 1000 note indexes");
        out.kind = HarmonySelect::Kind::Indices;
        for (std::size_t i = 0; i < indices->size(); ++i) {
            const auto& item = indices->at(i);
            const double number = item.isNumber() ? item.asDouble() : -1.0;
            if (!item.isNumber() || !std::isfinite(number) || std::floor(number) != number || number < 0.0
                || number > 9.0e15)
                return outer.fail("select.indices must hold non-negative integers");
            const auto index = static_cast<std::size_t>(number);
            if (std::find(out.indices.begin(), out.indices.end(), index) != out.indices.end())
                return outer.fail("select.indices must not repeat an index");
            out.indices.push_back(index);
        }
        return true;
    }
    if (value->find("range") != nullptr) {
        ControlParamReader reader(*value);
        std::optional<ControlTimeRange> range;
        if (!controlParseRange(reader, "range", false, range) || !range)
            return outer.fail("select." + reader.why());
        if (range->end <= range->start)
            return outer.fail("select.range needs end greater than start");
        out.kind = HarmonySelect::Kind::Range;
        out.startSec = range->start;
        out.endSec = range->end;
        return true;
    }
    const JsonValue* all = value->find("all");
    if (all == nullptr || !all->isBoolean() || !all->asBoolean())
        return outer.fail("select must be an object with exactly one of indices, range and all (all: true)");
    out.kind = HarmonySelect::Kind::All;
    return true;
}

/** The positions in storage of the selected notes; nullopt = all notes. An index beyond the notes gives
    NOT_FOUND(unknown_handle). */
Result<std::optional<std::vector<std::size_t>>> resolveSelect(const HarmonySelect& select,
                                                             const std::vector<Note>& notes)
{
    const auto order = controlNoteIndexOrder(notes);
    std::vector<std::size_t> positions;
    switch (select.kind) {
        case HarmonySelect::Kind::All:
            return std::optional<std::vector<std::size_t>>{};
        case HarmonySelect::Kind::Indices:
            for (const auto index : select.indices) {
                if (index >= order.size())
                    return controlOpError("NOT_FOUND", "unknown_handle",
                                          "a note index is outside the notes at the expected revision");
                positions.push_back(order[index]);
            }
            break;
        case HarmonySelect::Kind::Range:
            for (const auto position : order)
                if (notes[position].endTime > select.startSec && notes[position].startTime < select.endSec)
                    positions.push_back(position);
            if (positions.empty())
                return controlOpError("INVALID_ARGUMENT", "empty_selection", "no note overlaps select.range");
            break;
    }
    return std::optional<std::vector<std::size_t>>(std::move(positions));
}

/** interval (a musical interval number, -15..15) or scaleSteps + octaves; absent = `fallback`. */
bool parseShift(ControlParamReader& reader, std::optional<ScaleStepShift> fallback, ScaleStepShift& out)
{
    std::optional<std::int64_t> interval;
    std::optional<std::int64_t> steps;
    std::optional<std::int64_t> octaves;
    if (!reader.optionalInteger("interval", -15, 15, interval) || !reader.optionalInteger("scaleSteps", -21, 21, steps)
        || !reader.optionalInteger("octaves", -4, 4, octaves))
        return false;
    if (interval && (steps || octaves))
        return reader.fail("give interval or scaleSteps/octaves, not both");
    if (interval) {
        out = scaleStepShiftForInterval(static_cast<int>(*interval));
        return true;
    }
    if (steps || octaves) {
        out.scaleSteps = static_cast<int>(steps.value_or(0));
        out.octaves = static_cast<int>(octaves.value_or(0));
        return true;
    }
    if (!fallback)
        return reader.fail("interval (or scaleSteps/octaves) is required");
    out = *fallback;
    return true;
}

/** key: {root, scale} or "clipKey" (default). */
bool parseKey(ControlParamReader& reader, std::optional<DetectedKey>& out)
{
    const JsonValue* key = reader.member("key");
    if (key == nullptr || (key->isString() && key->text() == "clipKey"))
        return true;
    DetectedKey parsed;
    if (!controlParseKeyInput(*key, parsed))
        return reader.fail("key must be {root: 0..11, scale} or \"clipKey\"");
    out = parsed;
    return true;
}

bool parseBool(ControlParamReader& reader, std::string_view name, bool& out)
{
    const JsonValue* value = reader.member(name);
    if (value == nullptr)
        return true;
    if (!value->isBoolean())
        return reader.fail(std::string(name) + " must be a boolean");
    out = value->asBoolean();
    return true;
}

bool parseTrackIds(ControlParamReader& reader, std::optional<std::vector<int>>& out)
{
    const JsonValue* value = reader.member("referenceTrackIds");
    if (value == nullptr)
        return true;
    if (!value->isArray() || value->size() < 1 || value->size() > kMaxReferenceTracks)
        return reader.fail("referenceTrackIds must be an array of 1 to 32 track ids");
    std::vector<int> ids;
    for (std::size_t i = 0; i < value->size(); ++i) {
        const auto& item = value->at(i);
        const double number = item.isNumber() ? item.asDouble() : -1.0;
        if (!item.isNumber() || std::floor(number) != number || number < 0.0 || number > 1.0e6)
            return reader.fail("referenceTrackIds must hold non-negative integers");
        const int id = static_cast<int>(number);
        if (std::find(ids.begin(), ids.end(), id) != ids.end())
            return reader.fail("referenceTrackIds must not repeat a track");
        ids.push_back(id);
    }
    out = std::move(ids);
    return true;
}

// ---- Placements and references ---------------------------------------------------------------------

struct PlacedTarget
{
    ControlContentRef ref;
    int trackId = -1;
    HarmonyPlacedContent content;
};

/** The target content on the timeline: placementId's placement, or the content's first live placement. */
Result<PlacedTarget> resolvePlacedTarget(ControlOpContext& context, const ControlContentRef& ref,
                                         const std::optional<ControlHandle>& placementId)
{
    PlacedTarget target;
    target.ref = ref;
    std::optional<ControlPlacementRef> placement;
    if (placementId) {
        auto resolved = controlResolvePlacement(context, *placementId);
        if (!resolved.ok())
            return resolved.error();
        if (resolved.value().placement.contentKey != ref.key)
            return controlOpError("INVALID_ARGUMENT", "placement_mismatch",
                                  "placementId does not place contentId on the timeline");
        placement = resolved.value();
    } else {
        for (auto& live : controlLivePlacements(context))
            if (live.placement.contentKey == ref.key) {
                placement = std::move(live);
                break;
            }
    }
    if (!placement)
        return controlOpError("INVALID_ARGUMENT", "content_not_placed",
                              "the content has no clip on the timeline to match references with");
    const auto& p = placement->placement;
    target.trackId = placement->trackId;
    target.content.key = ref.key;
    target.content.snapshot = ref.snapshot;
    target.content.projection =
        standalonePlacementProjection(p.timelineStartSeconds, p.durationSeconds, p.clipInSeconds, *ref.snapshot);
    return target;
}

struct ReferenceSet
{
    std::vector<HarmonyPlacedContent> contents;
    JsonValue wire = JsonValue::array();
};

/**
 * The reference clips: those of referenceTrackIds, or of every visible track shown in the note editor (the ghost
 * tracks the piano roll draws), without the excluded tracks (default list only) and contents.
 */
Result<ReferenceSet> collectReferences(ControlOpContext& context, const std::optional<std::vector<int>>& trackIds,
                                       const std::set<int>& excludedTracks, const std::set<ContentKey>& excludedKeys)
{
    std::vector<int> tracks;
    if (trackIds) {
        for (const int trackId : *trackIds) {
            if (auto unknown = controlCheckTrackSlot(context, trackId))
                return *unknown;
            tracks.push_back(trackId);
        }
    } else if (const auto* arrangement = context.processor().getStandaloneArrangement()) {
        bool derived = false;
        const int visible = controlVisibleTrackCount(context, derived);
        for (const auto& view : arrangement->getNoteEditorTrackViews(true))
            if (view.showInNoteEditor && view.trackId < visible && excludedTracks.count(view.trackId) == 0)
                tracks.push_back(view.trackId);
    }
    ReferenceSet set;
    for (const int trackId : tracks) {
        for (const auto& placement : controlPlacementsOnTrack(context, trackId)) {
            const auto& p = placement.placement;
            if (excludedKeys.count(p.contentKey) != 0)
                continue;
            auto snapshot = controlLiveSnapshot(context, p.contentKey);
            if (snapshot == nullptr)
                continue;
            HarmonyPlacedContent content;
            content.key = p.contentKey;
            content.projection =
                standalonePlacementProjection(p.timelineStartSeconds, p.durationSeconds, p.clipInSeconds, *snapshot);
            content.snapshot = std::move(snapshot);
            auto entry = JsonValue::object();
            entry.appendMember("trackId", JsonValue::integer(trackId));
            entry.appendMember("placementId", JsonValue::string(placement.placementId));
            entry.appendMember("contentId", JsonValue::string(controlContentId(context, p.contentKey)));
            set.wire.append(std::move(entry));
            set.contents.push_back(std::move(content));
        }
    }
    return set;
}

Error noReferenceError()
{
    return controlOpError("INVALID_ARGUMENT", "no_reference",
                          "there are no reference notes: show the lead's track in the note editor (track.set "
                          "showInEditor) or give referenceTrackIds");
}

/** The wire index (start-time order) of each storage position. */
std::vector<std::size_t> wireIndexOf(const std::vector<Note>& notes)
{
    const auto order = controlNoteIndexOrder(notes);
    std::vector<std::size_t> wire(notes.size(), 0);
    for (std::size_t i = 0; i < order.size(); ++i)
        wire[order[i]] = i;
    return wire;
}

const char* skipReasonName(HarmonySkipReason reason)
{
    switch (reason) {
        case HarmonySkipReason::InvalidIndex: return "invalidIndex";
        case HarmonySkipReason::NoPitch: return "noPitch";
        case HarmonySkipReason::NoOverlappingReference: return "noOverlappingReference";
    }
    return "unknown";
}

/** Maps a command status that is an error on the wire; nullopt for committed / noChange / noNotes. */
std::optional<Error> statusError(HarmonyCommandStatus status)
{
    switch (status) {
        case HarmonyCommandStatus::Committed:
        case HarmonyCommandStatus::NoChange:
        case HarmonyCommandStatus::NoNotes:
            return std::nullopt;
        case HarmonyCommandStatus::NoReference:
            return noReferenceError();
        case HarmonyCommandStatus::Unavailable:
            return controlOpError("UNSUPPORTED", "domain_unsupported",
                                  "timing tools need a content whose time grid OpenTune can render");
        case HarmonyCommandStatus::StaleContent:
            return controlOpError("REVISION_CONFLICT", "grid_changed",
                                  "a content's time grid changed while the call ran; read it again");
        case HarmonyCommandStatus::InvalidContent:
            return controlOpError("INVALID_ARGUMENT", "invalid_content", "a content cannot be edited");
        case HarmonyCommandStatus::CommitFailed:
            return controlOpError("INTERNAL", "", "OpenTune did not commit the harmony edit");
    }
    return std::nullopt;
}

/** Checks of a content write: handle, busy state, readiness gate. */
Result<ControlContentRef> checkContent(ControlOpContext& context, const ControlHandle& contentId)
{
    auto content = controlResolveContent(context, contentId);
    if (!content.ok())
        return content.error();
    if (auto busy = controlCheckBusy(context))
        return *busy;
    if (auto notReady = controlCheckContentReady(context, content.value()))
        return *notReady;
    return content;
}

// ---- Pitch tools -----------------------------------------------------------------------------------

struct PitchParams
{
    bool copy = false;  // copyPitchFromReference
    ControlHandle contentId;
    std::optional<ControlHandle> placementId;
    std::string expectedRevision;
    std::optional<std::string> expectedKeyRevision;
    HarmonySelect select;
    ScaleStepShift shift;
    std::optional<DetectedKey> key;  // nullopt = clipKey
    bool matchExactCents = false;
    std::optional<std::vector<int>> referenceTrackIds;
    bool dryRun = false;
};

bool parsePitchCommon(ControlParamReader& reader, PitchParams& out, std::string& why)
{
    std::optional<ControlHandle> contentId;
    std::optional<std::string> expectedRevision;
    if (!reader.optionalHandle("contentId", ControlHandleKind::Content, contentId)
        || !controlReadRevisionToken(reader, "expectedRevision", expectedRevision)
        || !controlReadRevisionToken(reader, "expectedKeyRevision", out.expectedKeyRevision)
        || !parseSelect(reader.member("select"), out.select, reader) || !parseKey(reader, out.key)
        || !parseBool(reader, "dryRun", out.dryRun))
        return failWith(reader, why);
    if (!contentId || !expectedRevision)
        return reject(reader, why, "contentId and expectedRevision are required");
    out.contentId = *contentId;
    out.expectedRevision = *expectedRevision;
    return true;
}

bool parseShiftScaleDegree(const JsonValue& params, PitchParams& out, std::string& why)
{
    ControlParamReader reader(params);
    if (!reader.onlyMembers({"contentId", "expectedRevision", "expectedKeyRevision", "select", "interval", "scaleSteps",
                             "octaves", "key", "dryRun"})
        || !parseShift(reader, std::nullopt, out.shift))
        return failWith(reader, why);
    return parsePitchCommon(reader, out, why);
}

bool parseCopyPitch(const JsonValue& params, PitchParams& out, std::string& why)
{
    ControlParamReader reader(params);
    out.copy = true;
    if (!reader.onlyMembers({"contentId", "placementId", "expectedRevision", "expectedKeyRevision", "select",
                             "interval", "scaleSteps", "octaves", "matchExactCents", "referenceTrackIds", "key",
                             "dryRun"})
        || !parseShift(reader, ScaleStepShift{}, out.shift)
        || !reader.optionalHandle("placementId", ControlHandleKind::Placement, out.placementId)
        || !parseBool(reader, "matchExactCents", out.matchExactCents) || !parseTrackIds(reader, out.referenceTrackIds))
        return failWith(reader, why);
    return parsePitchCommon(reader, out, why);
}

Result<JsonValue> runPitch(ControlOpContext& context, const PitchParams& params)
{
    auto content = checkContent(context, params.contentId);
    if (!content.ok())
        return content.error();
    const auto& ref = content.value();
    const auto versions = controlContentVersions(context, ref.contentId, *ref.snapshot);
    if (auto conflict = controlCheckExpectedTokens(versions, params.expectedRevision, params.expectedKeyRevision))
        return *conflict;
    const auto& snapshot = *ref.snapshot;
    // The scale: the explicit key, or the content's own key as Pitch snap uses it.
    if (!params.key && snapshot.detectedKey.origin == Origin::Unset)
        return controlOpError("INVALID_ARGUMENT", "content_key_unset",
                              "key clipKey names the content's own key, but the content has no key; give the key "
                              "explicitly");
    const auto scale = harmonyScaleOrChromatic(makeScaleSnapConfig(params.key ? *params.key : snapshot.detectedKey));
    auto selection = resolveSelect(params.select, snapshot.notes);
    if (!selection.ok())
        return selection.error();

    auto& processor = context.processor();
    auto commands = processor.getContentCommands();
    const auto beforeWorld = controlCaptureWorldVersions(context);
    ControlWriteEnvelope envelope(context);
    envelope.touchContent(ref.contentId);

    HarmonyPitchCommandOptions options;
    options.correctionParams = productNoteGenerationDefaults(context);
    options.description = harmonyToolDescription(params.copy ? HarmonyTool::CopyPitchFromReference
                                                             : HarmonyTool::ShiftByScaleDegree);
    options.dryRun = params.dryRun;

    HarmonyPitchCommandResult result;
    JsonValue referencesWire;
    {
        // The commit's entries are the API's, not the user's.
        UndoOriginScope originScope(processor.getUndoManager(), UndoOrigin::Control);
        if (params.copy) {
            auto target = resolvePlacedTarget(context, ref, params.placementId);
            if (!target.ok())
                return target.error();
            auto references = collectReferences(context, params.referenceTrackIds, {target.value().trackId},
                                                {ref.key});
            if (!references.ok())
                return references.error();
            if (references.value().contents.empty())
                return noReferenceError();
            referencesWire = references.value().wire;
            CopyPitchOptions copy;
            copy.shift = params.shift;
            copy.matchReferenceCents = params.matchExactCents;
            result = copyPitchFromReference(*commands, target.value().content, selection.value(),
                                            references.value().contents, scale, copy, options);
        } else {
            result = shiftNotesByScaleSteps(*commands, ref.key, snapshot, selection.value(), params.shift, scale,
                                            options);
        }
    }
    if (auto error = statusError(result.status))
        return *error;

    const auto wire = wireIndexOf(snapshot.notes);
    auto harmony = JsonValue::object();
    harmony.appendMember("status", JsonValue::string(harmonyCommandStatusName(result.status)));
    harmony.appendMember("changedCount",
                         JsonValue::integer(static_cast<std::int64_t>(result.changedNoteIndices.size())));
    auto outOfScale = JsonValue::array();
    for (const auto& shift : result.plan.shifts)
        if (shift.outOfScale && shift.noteIndex < wire.size())
            outOfScale.append(JsonValue::integer(static_cast<std::int64_t>(wire[shift.noteIndex])));
    auto skipped = JsonValue::array();
    for (const auto& note : result.plan.skipped) {
        auto entry = JsonValue::object();
        entry.appendMember("index", JsonValue::integer(static_cast<std::int64_t>(
                                        note.noteIndex < wire.size() ? wire[note.noteIndex] : note.noteIndex)));
        entry.appendMember("reason", JsonValue::string(skipReasonName(note.reason)));
        skipped.append(std::move(entry));
    }
    if (outOfScale.size() != 0) {
        auto data = JsonValue::object();
        data.appendMember("count", JsonValue::integer(static_cast<std::int64_t>(outOfScale.size())));
        envelope.addWarning("OUT_OF_SCALE", contentRef(ref.contentId), std::move(data));
    }
    if (skipped.size() != 0) {
        auto data = JsonValue::object();
        data.appendMember("count", JsonValue::integer(static_cast<std::int64_t>(skipped.size())));
        envelope.addWarning("NOTES_SKIPPED", contentRef(ref.contentId), std::move(data));
    }
    harmony.appendMember("outOfScale", std::move(outOfScale));
    harmony.appendMember("skipped", std::move(skipped));
    if (params.copy)
        harmony.appendMember("references", std::move(referencesWire));

    const bool committed = result.committed() && !params.dryRun;
    std::vector<Note> after = result.plannedNotes;
    std::string revisionAfter = versions.revision();
    if (committed) {
        if (result.commit.undoAction == nullptr)
            return controlOpErrorAfterChange("INTERNAL", "", "OpenTune committed the edit without an undo entry");
        const auto undoId =
            controlUndoId(context.instanceShort(), processor.getUndoManager().entryIdOf(result.commit.undoAction));
        envelope.setUndoable(undoId, options.description.toStdString(), {undoActionName(*result.commit.undoAction)});
        auto read = controlReadCommittedNotes(context, ref, snapshot.notes.size());
        if (!read.ok())
            return read.error();
        auto committedNotes = std::move(read).value();
        after = std::move(committedNotes.notes);
        revisionAfter = std::move(committedNotes.revision);
    }
    const auto omitted =
        controlListNoteChanges(envelope, ref.contentId, snapshot.notes, after, revisionAfter, kMaxListedNotes);
    JsonValue out;
    if (params.dryRun) {
        if (result.committed())
            controlAddPredictedReRenderQueued(envelope, ref.contentId);
        out = envelope.predicted(context);
    } else {
        controlAddReRenderQueued(envelope, beforeWorld, controlCaptureWorldVersions(context));
        out = envelope.committed(context);
    }
    out.appendMember("omittedChangeCount", JsonValue::integer(static_cast<std::int64_t>(omitted)));
    out.appendMember("harmony", std::move(harmony));
    return out;
}

// ---- Timing tools ----------------------------------------------------------------------------------

struct TimingTargetParams
{
    ControlHandle contentId;
    std::optional<ControlHandle> placementId;
    std::string expectedGridRevision;
    HarmonySelect select;
};

bool parseTimingTarget(ControlParamReader& reader, TimingTargetParams& out)
{
    std::optional<ControlHandle> contentId;
    std::optional<std::string> expected;
    if (!reader.optionalHandle("contentId", ControlHandleKind::Content, contentId)
        || !reader.optionalHandle("placementId", ControlHandleKind::Placement, out.placementId)
        || !controlReadRevisionToken(reader, "expectedGridRevision", expected)
        || !parseSelect(reader.member("select"), out.select, reader))
        return false;
    if (!contentId || !expected)
        return reader.fail("contentId and expectedGridRevision are required");
    out.contentId = *contentId;
    out.expectedGridRevision = *expected;
    return true;
}

/** The handle edits of one planned grid, as content.editTimeGrid reports them. */
void addGridChanges(ControlWriteEnvelope& envelope, const std::string& contentId, const TimeGridBoundaryPlan& plan)
{
    if (!plan.hasChanges())
        return;
    for (const auto& move : plan.moves) {
        auto handleRef = contentRef(contentId);
        handleRef.appendMember("handleId", JsonValue::string(TimeGridOps::handleIdText(move.handleId)));
        const auto& handles = plan.before->handles();
        const auto existing = std::find_if(handles.begin(), handles.end(),
                                           [&move](const TimeHandle& handle) { return handle.id == move.handleId; });
        if (existing == handles.end()) {
            envelope.addCreated("timeHandle", std::move(handleRef), JsonValue());
            continue;
        }
        auto seconds = JsonValue::object();
        seconds.appendMember("before", controlJsonSeconds(existing->output_seconds));
        seconds.appendMember("after", controlJsonSeconds(move.outputSeconds));
        seconds.appendMember("unit", JsonValue::string("sec"));
        auto fields = JsonValue::object();
        fields.appendMember("outputSec", std::move(seconds));
        envelope.addChange("timeHandle", std::move(handleRef), JsonValue(), std::move(fields));
    }
}

JsonValue boundarySummary(const TimeGridBoundaryPlan& plan)
{
    std::int64_t moved = 0;
    std::int64_t limited = 0;
    for (const auto& boundary : plan.boundaries) {
        if (boundary.status == TimingBoundaryStatus::Moved || boundary.status == TimingBoundaryStatus::Clamped)
            ++moved;
        if (boundary.status == TimingBoundaryStatus::Clamped || boundary.status == TimingBoundaryStatus::Protected
            || boundary.status == TimingBoundaryStatus::NoHandleRoom
            || boundary.status == TimingBoundaryStatus::SharedHandle)
            ++limited;
    }
    auto summary = JsonValue::object();
    summary.appendMember("movedBoundaries", JsonValue::integer(moved));
    summary.appendMember("limitedBoundaries", JsonValue::integer(limited));
    return summary;
}

void finishTimingCommit(ControlOpContext& context, ControlWriteEnvelope& envelope,
                        const ControlWorldVersions& beforeWorld)
{
    if (auto* bridge = context.bridge())
        bridge->onTimeGridChanged();
    controlAddReRenderQueued(envelope, beforeWorld, controlCaptureWorldVersions(context));
}

struct AlignParams
{
    TimingTargetParams target;
    double strength = 1.0;
    bool alignEnds = false;
    std::optional<std::vector<int>> referenceTrackIds;
    bool dryRun = false;
};

bool parseAlign(const JsonValue& params, AlignParams& out, std::string& why)
{
    ControlParamReader reader(params);
    std::optional<double> strength;
    if (!reader.onlyMembers({"contentId", "placementId", "expectedGridRevision", "select", "strength", "alignEnds",
                             "referenceTrackIds", "dryRun"})
        || !parseTimingTarget(reader, out.target) || !reader.optionalNumber("strength", 0.0, 1.0, strength)
        || !parseBool(reader, "alignEnds", out.alignEnds) || !parseTrackIds(reader, out.referenceTrackIds)
        || !parseBool(reader, "dryRun", out.dryRun))
        return failWith(reader, why);
    out.strength = strength.value_or(1.0);
    return true;
}

Result<JsonValue> runAlign(ControlOpContext& context, const AlignParams& params)
{
    auto content = checkContent(context, params.target.contentId);
    if (!content.ok())
        return content.error();
    const auto& ref = content.value();
    if (controlContentVersions(context, ref.contentId, *ref.snapshot).grid != params.target.expectedGridRevision)
        return controlOpError("REVISION_CONFLICT", "grid_changed",
                              "the content's time grid differs from expectedGridRevision; read it again");
    auto selection = resolveSelect(params.target.select, ref.snapshot->notes);
    if (!selection.ok())
        return selection.error();
    auto target = resolvePlacedTarget(context, ref, params.target.placementId);
    if (!target.ok())
        return target.error();
    auto references = collectReferences(context, params.referenceTrackIds, {target.value().trackId}, {ref.key});
    if (!references.ok())
        return references.error();
    if (references.value().contents.empty())
        return noReferenceError();

    auto& processor = context.processor();
    auto commands = processor.getContentCommands();
    const auto beforeWorld = controlCaptureWorldVersions(context);
    ControlWriteEnvelope envelope(context);
    envelope.touchContent(ref.contentId);
    HarmonyTimingCommandOptions options;
    options.description = harmonyToolDescription(HarmonyTool::AlignTimingToReference);
    options.dryRun = params.dryRun;
    HarmonyAlignCommandResult result;
    {
        UndoOriginScope originScope(processor.getUndoManager(), UndoOrigin::Control);
        result = alignTimingToReference(*commands, target.value().content, selection.value(),
                                        references.value().contents, params.strength, params.alignEnds, options);
    }
    if (auto error = statusError(result.status))
        return *error;

    addGridChanges(envelope, ref.contentId, result.plan.grid);
    const auto wire = wireIndexOf(ref.snapshot->notes);
    auto harmony = boundarySummary(result.plan.grid);
    harmony.appendMember("status", JsonValue::string(harmonyCommandStatusName(result.status)));
    auto unmatched = JsonValue::array();
    for (const auto index : result.plan.notesWithoutReference)
        unmatched.append(JsonValue::integer(static_cast<std::int64_t>(index < wire.size() ? wire[index] : index)));
    if (unmatched.size() != 0) {
        auto data = JsonValue::object();
        data.appendMember("count", JsonValue::integer(static_cast<std::int64_t>(unmatched.size())));
        envelope.addWarning("NOTES_SKIPPED", contentRef(ref.contentId), std::move(data));
    }
    harmony.appendMember("notesWithoutReference", std::move(unmatched));
    harmony.appendMember("references", references.value().wire);

    JsonValue out;
    if (params.dryRun) {
        if (result.committed())
            controlAddPredictedReRenderQueued(envelope, ref.contentId);
        out = envelope.predicted(context);
    } else {
        if (result.committed()) {
            const auto undoId =
                controlUndoId(context.instanceShort(), processor.getUndoManager().entryIdOf(result.undoAction));
            envelope.setUndoable(undoId, options.description.toStdString(), {undoActionName(*result.undoAction)});
            finishTimingCommit(context, envelope, beforeWorld);
        }
        out = envelope.committed(context);
    }
    out.appendMember("harmony", std::move(harmony));
    return out;
}

struct QuantizeParams
{
    std::vector<TimingTargetParams> targets;
    bool toReferenceStarts = false;
    std::optional<HarmonyGridDivision> division;
    std::optional<std::vector<int>> referenceTrackIds;
    double maxDistanceSec = 0.0;
    double strength = 1.0;
    bool dryRun = false;
};

bool parseQuantize(const JsonValue& params, QuantizeParams& out, std::string& why)
{
    ControlParamReader reader(params);
    std::optional<double> strength;
    std::optional<double> maxDistance;
    if (!reader.onlyMembers({"targets", "to", "division", "referenceTrackIds", "maxDistanceSec", "strength", "dryRun"})
        || !reader.optionalNumber("strength", 0.0, 1.0, strength)
        || !reader.optionalNumber("maxDistanceSec", 0.0, 10.0, maxDistance)
        || !parseTrackIds(reader, out.referenceTrackIds) || !parseBool(reader, "dryRun", out.dryRun))
        return failWith(reader, why);
    const JsonValue* to = reader.member("to");
    if (to != nullptr) {
        if (!to->isString() || (to->text() != "grid" && to->text() != "referenceStarts"))
            return reject(reader, why, "to must be \"grid\" or \"referenceStarts\"");
        out.toReferenceStarts = to->text() == "referenceStarts";
    }
    if (const JsonValue* division = reader.member("division")) {
        const std::string name = division->isString() ? division->text() : std::string();
        if (name == "sixteenth")
            out.division = HarmonyGridDivision::Sixteenth;
        else if (name == "bar")
            out.division = HarmonyGridDivision::Bar;
        else if (name == "second")
            out.division = HarmonyGridDivision::Second;
        else
            return reject(reader, why, "division must be \"sixteenth\", \"bar\" or \"second\"");
        if (out.toReferenceStarts)
            return reject(reader, why, "division applies to to: \"grid\" only");
    }
    if (out.referenceTrackIds && !out.toReferenceStarts)
        return reject(reader, why, "referenceTrackIds applies to to: \"referenceStarts\" only");
    const JsonValue* targets = reader.member("targets");
    if (targets == nullptr || !targets->isArray() || targets->size() < 1 || targets->size() > kMaxTargets)
        return reject(reader, why, "targets must be an array of 1 to 16 {contentId, expectedGridRevision}");
    for (std::size_t i = 0; i < targets->size(); ++i) {
        if (!targets->at(i).isObject())
            return reject(reader, why, "every target must be an object");
        ControlParamReader inner(targets->at(i));
        TimingTargetParams target;
        if (!inner.onlyMembers({"contentId", "placementId", "expectedGridRevision", "select"})
            || !parseTimingTarget(inner, target))
            return reject(reader, why, "targets[" + std::to_string(i) + "]: " + inner.why());
        out.targets.push_back(std::move(target));
    }
    out.strength = strength.value_or(1.0);
    out.maxDistanceSec = maxDistance.value_or(0.0);
    return true;
}

Result<JsonValue> runQuantize(ControlOpContext& context, const QuantizeParams& params)
{
    if (auto busy = controlCheckBusy(context))
        return *busy;
    std::vector<HarmonyQuantizeTarget> targets;
    std::vector<std::string> contentIds;
    std::set<int> targetTracks;
    std::set<ContentKey> targetKeys;
    for (const auto& item : params.targets) {
        auto content = controlResolveContent(context, item.contentId);
        if (!content.ok())
            return content.error();
        const auto& ref = content.value();
        if (auto notReady = controlCheckContentReady(context, ref))
            return *notReady;
        if (!targetKeys.insert(ref.key).second)
            return controlOpError("INVALID_ARGUMENT", "duplicate_handle", "targets must not repeat a content");
        if (controlContentVersions(context, ref.contentId, *ref.snapshot).grid != item.expectedGridRevision)
            return controlOpError("REVISION_CONFLICT", "grid_changed",
                                  "a target's time grid differs from its expectedGridRevision; read it again");
        auto selection = resolveSelect(item.select, ref.snapshot->notes);
        if (!selection.ok())
            return selection.error();
        auto placed = resolvePlacedTarget(context, ref, item.placementId);
        if (!placed.ok())
            return placed.error();
        targetTracks.insert(placed.value().trackId);
        targets.push_back({placed.value().content, selection.value()});
        contentIds.push_back(ref.contentId);
    }

    auto& processor = context.processor();
    TimingQuantizeGrid grid;
    JsonValue referencesWire = JsonValue::array();
    if (params.toReferenceStarts) {
        auto references = collectReferences(context, params.referenceTrackIds, targetTracks, targetKeys);
        if (!references.ok())
            return references.error();
        const auto starts = referenceStartsOf(collectReferenceNotes(references.value().contents));
        if (starts.empty())
            return noReferenceError();
        grid = TimingQuantizeGrid::referenceStarts(starts, params.maxDistanceSec);
        referencesWire = references.value().wire;
    } else {
        const auto snap = processor.getSnapSettings();
        auto division = HarmonyGridDivision::Sixteenth;
        if (params.division)
            division = *params.division;
        else if (snap.mode == SnapSettings::Mode::Bar)
            division = HarmonyGridDivision::Bar;
        else if (snap.mode == SnapSettings::Mode::Second)
            division = HarmonyGridDivision::Second;
        grid = TimingQuantizeGrid::secondsGrid(harmonyGridStepSeconds(division, processor.getBpm()), 0.0,
                                               params.maxDistanceSec);
    }

    auto commands = processor.getContentCommands();
    const auto beforeWorld = controlCaptureWorldVersions(context);
    ControlWriteEnvelope envelope(context);
    for (const auto& id : contentIds)
        envelope.touchContent(id);
    HarmonyTimingCommandOptions options;
    options.description = harmonyToolDescription(HarmonyTool::QuantizeTimingAcrossContents);
    options.dryRun = params.dryRun;
    HarmonyQuantizeCommandResult result;
    {
        UndoOriginScope originScope(processor.getUndoManager(), UndoOrigin::Control);
        result = quantizeTimingAcrossContents(*commands, targets, grid, params.strength, options);
    }
    if (auto error = statusError(result.status))
        return *error;

    auto perTarget = JsonValue::array();
    for (std::size_t i = 0; i < result.plans.size() && i < contentIds.size(); ++i) {
        addGridChanges(envelope, contentIds[i], result.plans[i]);
        auto entry = boundarySummary(result.plans[i]);
        entry.appendMember("contentId", JsonValue::string(contentIds[i]));
        entry.appendMember("changed", JsonValue::boolean(result.plans[i].hasChanges()));
        perTarget.append(std::move(entry));
    }
    auto harmony = JsonValue::object();
    harmony.appendMember("status", JsonValue::string(harmonyCommandStatusName(result.status)));
    harmony.appendMember("changedContentCount",
                         JsonValue::integer(static_cast<std::int64_t>(result.changedContentCount)));
    harmony.appendMember("targets", std::move(perTarget));
    if (params.toReferenceStarts)
        harmony.appendMember("references", std::move(referencesWire));
    else
        harmony.appendMember("gridStepSec", controlJsonSeconds(grid.stepSeconds));

    JsonValue out;
    if (params.dryRun) {
        for (std::size_t i = 0; i < result.plans.size() && i < contentIds.size(); ++i)
            if (result.plans[i].hasChanges())
                controlAddPredictedReRenderQueued(envelope, contentIds[i]);
        out = envelope.predicted(context);
    } else {
        if (result.committed()) {
            const auto undoId = controlUndoId(context.instanceShort(), result.commit.undoEntryId);
            std::vector<std::string> names(result.changedContentCount, "TimeGridEditAction");
            envelope.setUndoable(undoId, options.description.toStdString(), std::move(names));
            finishTimingCommit(context, envelope, beforeWorld);
        }
        out = envelope.committed(context);
    }
    out.appendMember("harmony", std::move(harmony));
    return out;
}

} // namespace

void registerHarmonyOps(ControlMethodTable& table)
{
    table.add(controlWriteMethod<PitchParams>("harmony.shiftScaleDegree", parseShiftScaleDegree, runPitch));
    table.add(controlWriteMethod<PitchParams>("harmony.copyPitchFromReference", parseCopyPitch, runPitch));
    table.add(controlWriteMethod<AlignParams>("harmony.alignTimingToReference", parseAlign, runAlign));
    table.add(controlWriteMethod<QuantizeParams>("harmony.quantizeTiming", parseQuantize, runQuantize));
}

} // namespace OpenTune
