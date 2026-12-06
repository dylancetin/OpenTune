// ARA ghost-track list: pin bookkeeping, placement assembly (roles, de-dup,
// ordering), overview filtering, revision signature and region choice.
// Pure standard library + ContentKey/ContentTimelineProjection; no JUCE.

#include "Plugin/AraTrackListModel.h"
#include "Utils/ContentTimelineProjection.h"

#include <cstdio>
#include <string>
#include <vector>

using namespace OpenTune;
using namespace OpenTune::AraTrackListModel;

namespace {

int failures = 0;

void check(bool ok, const char* message)
{
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++failures;
    }
}

enum class Role : uint8_t { Active, Editable, Reference };

// Same member shape as TimelineContentPlacement (role/trackKey/isValid).
struct FakePlacement
{
    ContentKey contentKey;
    ContentTimelineProjection projection;
    int colour{0};
    Role role{Role::Active};
    std::string trackKey;
    bool sameTrackInactive{false};
    bool isValid() const noexcept { return contentKey.isValid() && projection.isValid(); }
};

ContentKey key(uint64_t id)
{
    ContentKey k;
    k.domainKind = DomainKind::ARAAudioModification;
    k.objectId = id;
    return k;
}

FakePlacement placement(uint64_t id, double start, double duration = 2.0, int colour = 0)
{
    FakePlacement p;
    p.contentKey = key(id);
    p.projection.timelineStartSeconds = start;
    p.projection.timelineDurationSeconds = duration;
    p.projection.contentDurationSeconds = duration;
    p.colour = colour;
    return p;
}

GhostTrackInput<FakePlacement> ghost(const std::string& trackKey, TrackPinState pin,
                                     std::vector<FakePlacement> placements)
{
    GhostTrackInput<FakePlacement> g;
    g.trackKey = trackKey;
    g.pin = pin;
    g.placements = std::move(placements);
    return g;
}

void testActiveFrontAndSameTrackRoles()
{
    const auto out = assembleTimelinePlacements<FakePlacement>(
        { placement(1, 0.0), placement(2, 4.0), placement(3, 8.0) }, "A", {});
    check(out.size() == 3, "active track: all regions kept");
    check(out[0].contentKey == key(1) && out[0].role == Role::Active, "front is the edited content, Active");
    check(out[1].role == Role::Reference && out[2].role == Role::Reference,
          "same-track non-active regions are Reference");
    check(out[0].trackKey == "A" && out[1].trackKey == "A" && out[2].trackKey == "A",
          "same-track placements carry the active track key");
}

void testPinnedTracksAppendedInOrderWithRoles()
{
    const auto out = assembleTimelinePlacements<FakePlacement>(
        { placement(1, 0.0) }, "A",
        { ghost("B", TrackPinState::Visible, { placement(10, 0.0, 2.0, 7), placement(11, 3.0) }),
          ghost("C", TrackPinState::Editable, { placement(20, 1.0) }),
          ghost("D", TrackPinState::None, { placement(30, 1.0) }) });
    check(out.size() == 4, "unpinned ghost input is ignored");
    check(out[0].role == Role::Active, "active stays first");
    check(out[1].contentKey == key(10) && out[1].role == Role::Reference && out[1].trackKey == "B",
          "visible pin gives Reference with its track key");
    check(out[1].colour == 7, "track colour is preserved");
    check(out[2].contentKey == key(11), "pinned regions keep input order");
    check(out[3].contentKey == key(20) && out[3].role == Role::Editable && out[3].trackKey == "C",
          "editable pin gives Editable");
}

void testActiveKeyIsNeverAGhost()
{
    // Shared content: the pinned track uses the same modification as the edited region,
    // and a sibling region on the active track does too.
    const auto out = assembleTimelinePlacements<FakePlacement>(
        { placement(1, 0.0), placement(1, 10.0), placement(2, 4.0) }, "A",
        { ghost("B", TrackPinState::Visible, { placement(1, 0.0), placement(1, 20.0), placement(5, 0.0) }) });
    int activeKeyCount = 0;
    for (const auto& p : out)
        if (p.contentKey == key(1))
            ++activeKeyCount;
    check(activeKeyCount == 1, "edited ContentKey appears exactly once");
    check(out[0].contentKey == key(1) && out[0].role == Role::Active, "and only as the Active placement");
    check(out.size() == 3, "other keys survive");
}

void testExactDuplicatesDropped()
{
    const auto out = assembleTimelinePlacements<FakePlacement>(
        { placement(1, 0.0) }, "A",
        { ghost("B", TrackPinState::Visible, { placement(10, 0.0), placement(10, 0.0), placement(10, 5.0) }),
          ghost("C", TrackPinState::Visible, { placement(10, 0.0) }) });
    check(out.size() == 3, "identical key+span kept once; same key at another position kept");
    check(out[1].trackKey == "B" && out[2].projection.timelineStartSeconds == 5.0,
          "first occurrence wins (host track order)");
}

void testActiveTrackGhostIgnoredAndInvalidSkipped()
{
    auto invalid = placement(40, 0.0);
    invalid.projection.contentDurationSeconds = 0.0;
    const auto out = assembleTimelinePlacements<FakePlacement>(
        { invalid, placement(1, 0.0) }, "A",
        { ghost("A", TrackPinState::Visible, { placement(50, 0.0) }),
          ghost("B", TrackPinState::Visible, { invalid, placement(60, 0.0) }) });
    check(!out.empty() && out[0].contentKey == key(1), "first valid region becomes the edited content");
    check(out.size() == 2 && out[1].contentKey == key(60),
          "a ghost entry for the active track and invalid placements are skipped");
}

void testNoActiveContentGivesEmpty()
{
    const auto out = assembleTimelinePlacements<FakePlacement>(
        {}, "A", { ghost("B", TrackPinState::Visible, { placement(10, 0.0) }) });
    check(out.empty(), "no edited content -> no ghosts either");
}

void testOverviewFilter()
{
    const auto out = assembleTimelinePlacements<FakePlacement>(
        { placement(1, 0.0), placement(2, 4.0) }, "A",
        { ghost("B", TrackPinState::Visible, { placement(10, 0.0) }),
          ghost("C", TrackPinState::Editable, { placement(20, 0.0) }) });
    const auto overview = withoutOtherTrackPlacements(out);
    check(overview.size() == 2 && overview[0].contentKey == key(1) && overview[1].contentKey == key(2),
          "overview keeps the active track (incl. its inactive Reference regions), drops pinned tracks");

    const std::vector<double> rates{ 44100.0, 48000.0, 96000.0, 22050.0 };
    const auto aligned = alignedWithoutOtherTrackPlacements(out, rates);
    check(aligned.size() == 2 && aligned[0] == 44100.0 && aligned[1] == 48000.0,
          "aligned values follow the placement filter");

    // Capture placements carry no track key: inactive segments stay in the overview.
    std::vector<FakePlacement> capture{ placement(100, 0.0), placement(101, 3.0), placement(102, 6.0) };
    assignCaptureSegmentRoles(capture, key(101));
    check(withoutOtherTrackPlacements(capture).size() == 3, "capture segments are never filtered");
    check(alignedWithoutOtherTrackPlacements(capture, std::vector<int>{ 1, 2, 3 }).size() == 3,
          "capture aligned values are never filtered");
}

void testCaptureSegmentRoles()
{
    std::vector<FakePlacement> capture{ placement(100, 0.0), placement(101, 3.0), placement(102, 6.0) };
    assignCaptureSegmentRoles(capture, key(101));
    check(capture[0].role == Role::Editable && capture[1].role == Role::Active
              && capture[2].role == Role::Editable,
          "only the playhead-chosen segment is Active; others get the inactive (non-Active) role");
    check(capture[0].trackKey.empty() && capture[2].trackKey.empty(), "capture segments keep an empty track key");
    check(capture[0].sameTrackInactive && !capture[1].sameTrackInactive && capture[2].sameTrackInactive,
          "inactive segments are marked same-track inactive (never cross-editable)");

    assignCaptureSegmentRoles(capture, key(100));
    check(capture[0].role == Role::Active && capture[1].role == Role::Editable,
          "roles follow the active segment");
    check(!capture[0].sameTrackInactive && capture[1].sameTrackInactive,
          "the same-track inactive mark follows the active segment");

    assignCaptureSegmentRoles(capture, ContentKey{});
    check(capture[0].role == Role::Editable && capture[1].role == Role::Editable
              && capture[2].role == Role::Editable,
          "no active segment: every segment is inactive (click to activate)");
}

void testCaptureActivationOverride()
{
    const std::vector<FakePlacement> capture{ placement(100, 0.0), placement(101, 3.0) };
    CaptureActivationOverride activation;
    check(!activation.resolve(capture, 1.0).isValid(), "no override by default");

    activation.activate(key(101), 1.0);
    check(activation.resolve(capture, 1.0) == key(101), "override wins while the playhead stays put");
    check(activation.resolve(capture, 1.0 + 0.01) == key(101), "small host jitter is tolerated");
    check(activation.resolve(capture, 1.5) == ContentKey{}, "playhead moved: override expires");
    check(!activation.isActive() && !activation.resolve(capture, 1.0).isValid(), "and stays expired");

    activation.activate(key(999), 1.0);
    check(!activation.resolve(capture, 1.0).isValid() && !activation.isActive(),
          "override for a segment that disappeared expires");
}

void testSharesContentWith()
{
    const std::vector<FakePlacement> track{ placement(1, 0.0), placement(5, 3.0) };
    check(sharesContentWith(track, key(1)), "a placement with the active key shares content");
    check(!sharesContentWith(track, key(2)), "different keys do not");
    check(!sharesContentWith(track, ContentKey{}), "no active content: nothing shared");
    check(!sharesContentWith(std::vector<FakePlacement>{}, key(1)), "empty track shares nothing");
}

void testHiddenTracks()
{
    check(isTrackListed(false, false) && isTrackListed(true, true), "visible and active tracks are listed");
    check(!isTrackListed(true, false), "a host-hidden inactive track is omitted");
    check(effectivePin(TrackPinState::Editable, true) == TrackPinState::None, "hidden track: pin suspended");
    check(effectivePin(TrackPinState::Editable, false) == TrackPinState::Editable, "visible track: pin applies");

    // Suspension never deletes the stored pin: reconcile against all live tracks (hidden included).
    int a = 0, b = 0;
    using Id = const void*;
    TrackPinSet<Id> pins;
    pins.setPin(&b, TrackPinState::Visible);
    check(!pins.reconcile({ &a, &b }, &a), "hidden-but-live track keeps its pin");
    check(pins.pinOf(&b) == TrackPinState::Visible, "pin restored when the host shows the track again");
}

void testPinPersistenceRoundTrip()
{
    check(encodePersistedPins({}).empty(), "no pins: nothing written");
    const std::vector<PersistedTrackPin> pins{
        { "Lead", 0, TrackPinState::Visible },
        { "Back\\ing\tvox\nline\r", 2, TrackPinState::Editable },
        { "", 5, TrackPinState::Visible },
        { "\xE4\xB8\xAD\xE6\x96\x87", -1, TrackPinState::Visible },
        { "Unpinned", 3, TrackPinState::None },
    };
    const auto blob = encodePersistedPins(pins);
    const auto decoded = decodePersistedPins(blob);
    check(decoded.size() == 4, "None entries are not persisted");
    check(decoded.size() == 4 && decoded[0] == pins[0] && decoded[1] == pins[1] && decoded[2] == pins[2]
              && decoded[3] == pins[3],
          "names with escapes, empty names, UTF-8 and order indices round-trip");
}

void testPinPersistenceRejectsGarbage()
{
    check(decodePersistedPins("").empty(), "empty blob");
    check(decodePersistedPins("OTPINS 2\n1\t0\tLead\n").empty(), "unknown version is ignored");
    check(decodePersistedPins("garbage\x01\x02").empty(), "random bytes are ignored");
    const auto partial = decodePersistedPins(
        "OTPINS 1\n"
        "1\t0\tLead\n"        // ok
        "0\t1\tNone\n"        // None state
        "7\t1\tBadState\n"    // unknown state
        "1\tx\tBadOrder\n"    // bad order index
        "1\t2\n"              // missing name field
        "1\t3\tBad\\qEscape\n" // bad escape
        "1\t4\tTrailing\\\n"  // dangling escape
        "2\t99999999999\tHuge\n" // overflow
        "2\t4\tKeys\n");      // ok
    check(partial.size() == 2 && partial[0].name == "Lead" && partial[1].name == "Keys"
              && partial[1].pin == TrackPinState::Editable,
          "malformed lines are skipped, valid ones kept");
}

void testPinResolution()
{
    using Live = LiveTrackDescriptor<int>;
    // Exact (name, order) match.
    {
        const auto r = resolvePersistedPins<int>({ { "Lead", 1, TrackPinState::Visible } },
                                                 { Live{ 10, "Drums", 0 }, Live{ 11, "Lead", 1 } });
        check(r.size() == 1 && r[0].first == 11 && r[0].second == TrackPinState::Visible, "exact match");
    }
    // Order drifted (host inserted a track), unique name: resolved by name.
    {
        const auto r = resolvePersistedPins<int>({ { "Lead", 1, TrackPinState::Editable } },
                                                 { Live{ 10, "Drums", 0 }, Live{ 12, "New", 1 }, Live{ 11, "Lead", 2 } });
        check(r.size() == 1 && r[0].first == 11 && r[0].second == TrackPinState::Editable, "name-only match");
    }
    // Ambiguous names: two live "Vox" tracks, saved order matches neither -> dropped, never guessed.
    {
        const auto r = resolvePersistedPins<int>({ { "Vox", 7, TrackPinState::Visible } },
                                                 { Live{ 1, "Vox", 0 }, Live{ 2, "Vox", 1 } });
        check(r.empty(), "ambiguous live names are not guessed");
    }
    // Duplicate names with matching orders resolve exactly.
    {
        const auto r = resolvePersistedPins<int>({ { "Vox", 1, TrackPinState::Visible } },
                                                 { Live{ 1, "Vox", 0 }, Live{ 2, "Vox", 1 } });
        check(r.size() == 1 && r[0].first == 2, "duplicate names disambiguated by order index");
    }
    // Two saved entries with the same name and only one live candidate: no guess.
    {
        const auto r = resolvePersistedPins<int>({ { "Vox", 4, TrackPinState::Visible }, { "Vox", 5, TrackPinState::Editable } },
                                                 { Live{ 1, "Vox", 0 } });
        check(r.empty(), "ambiguous saved names are not guessed");
    }
    // Renamed / deleted track: dropped silently. Empty names only match exactly.
    {
        const auto r = resolvePersistedPins<int>({ { "Gone", 0, TrackPinState::Visible },
                                                   { "", 3, TrackPinState::Visible },
                                                   { "", 1, TrackPinState::Editable } },
                                                 { Live{ 1, "Other", 0 }, Live{ 2, "", 1 }, Live{ 3, "", 2 } });
        check(r.size() == 1 && r[0].first == 2 && r[0].second == TrackPinState::Editable,
              "unresolved pins dropped; unnamed tracks need an exact order match");
    }
    // A live track is claimed at most once.
    {
        const auto r = resolvePersistedPins<int>({ { "Lead", 0, TrackPinState::Visible }, { "Lead", 0, TrackPinState::Editable } },
                                                 { Live{ 1, "Lead", 0 } });
        check(r.size() == 1 && r[0].second == TrackPinState::Visible, "first record wins, no double claim");
    }
    check(resolvePersistedPins<int>({}, { Live{ 1, "Lead", 0 } }).empty(), "no records");
    check(resolvePersistedPins<int>({ { "Lead", 0, TrackPinState::Visible } }, {}).empty(), "no live tracks");
}

void testPinSetBookkeeping()
{
    int a = 0, b = 0, c = 0, d = 0;
    using Id = const void*;
    TrackPinSet<Id> pins;
    check(pins.pinOf(&a) == TrackPinState::None, "unknown track is unpinned");
    check(pins.setPin(&b, TrackPinState::Visible), "pin reports a change");
    check(!pins.setPin(&b, TrackPinState::Visible), "same state is not a change");
    check(pins.setPin(&b, TrackPinState::Editable), "state upgrade is a change");
    check(pins.pinOf(&b) == TrackPinState::Editable, "state stored");
    check(pins.setPin(&c, TrackPinState::Visible) && pins.setPin(&d, TrackPinState::Visible), "more pins");
    check(!pins.setPin(&a, TrackPinState::None), "unpinning an unpinned track is no change");

    // d disappeared from the document, c became active.
    check(pins.reconcile({ &a, &b, &c }, &c), "reconcile reports dropped pins");
    check(pins.pinOf(&d) == TrackPinState::None, "pin dropped when its track disappears");
    check(pins.pinOf(&c) == TrackPinState::None, "pin dropped when its track becomes active");
    check(pins.pinOf(&b) == TrackPinState::Editable, "other pins survive");
    check(!pins.reconcile({ &a, &b, &c }, &c), "second reconcile is a no-op");
    check(pins.remove(&b) && pins.empty(), "explicit removal (sequence destroyed)");
}

void testPinClickCycle()
{
    check(nextPinStateOnClick(TrackPinState::None) == TrackPinState::Visible, "click pins");
    check(nextPinStateOnClick(TrackPinState::Visible) == TrackPinState::None, "click unpins");
    check(nextPinStateOnClick(TrackPinState::Editable) == TrackPinState::None, "click clears editable");
}

void testRevisionTracker()
{
    ContentRevisionTracker tracker;
    std::map<ContentKey, ContentRevisions> sig;
    sig[key(10)] = { 1, 1, 1, true };
    check(tracker.update(sig), "first observation is a change");
    check(!tracker.update(sig), "same signature is no change");
    sig[key(10)].notesRevision = 2;
    check(tracker.update(sig), "notes revision change detected");
    sig[key(10)].pitchRevision = 5;
    check(tracker.update(sig), "pitch revision change detected");
    sig[key(10)].timeGridRevision = 3;
    check(tracker.update(sig), "time grid revision change detected");
    sig[key(11)] = {};
    check(tracker.update(sig), "added ghost key detected");
    sig[key(11)].hasSnapshot = true;
    check(tracker.update(sig), "snapshot appearing (analysis done) detected");
    sig.erase(key(10));
    check(tracker.update(sig), "removed ghost key detected");
}

void testChooseRegionNearestPlayhead()
{
    check(chooseRegionNearestPlayhead({}, 1.0) == -1, "no regions");
    const std::vector<RegionSpan> regions{ { 0.0, 4.0 }, { 10.0, 14.0 }, { 3.0, 6.0 } };
    check(chooseRegionNearestPlayhead(regions, 3.5) == 2, "overlapping regions: latest start covering the playhead");
    check(chooseRegionNearestPlayhead(regions, 1.0) == 0, "region under the playhead");
    check(chooseRegionNearestPlayhead(regions, 8.5) == 1, "nearest region after the playhead");
    check(chooseRegionNearestPlayhead(regions, 7.0) == 2, "nearest region before the playhead");
    const std::vector<RegionSpan> tie{ { 10.0, 12.0 }, { 2.0, 4.0 } };
    check(chooseRegionNearestPlayhead(tie, 7.0) == 1, "equal distance: earlier start wins");
}

} // namespace

int main()
{
    testActiveFrontAndSameTrackRoles();
    testPinnedTracksAppendedInOrderWithRoles();
    testActiveKeyIsNeverAGhost();
    testExactDuplicatesDropped();
    testActiveTrackGhostIgnoredAndInvalidSkipped();
    testNoActiveContentGivesEmpty();
    testOverviewFilter();
    testCaptureSegmentRoles();
    testCaptureActivationOverride();
    testSharesContentWith();
    testHiddenTracks();
    testPinPersistenceRoundTrip();
    testPinPersistenceRejectsGarbage();
    testPinResolution();
    testPinSetBookkeeping();
    testPinClickCycle();
    testRevisionTracker();
    testChooseRegionNearestPlayhead();

    if (failures != 0) {
        std::fprintf(stderr, "%d ARA track list model checks failed\n", failures);
        return 1;
    }
    std::printf("AraTrackListModelTests passed\n");
    return 0;
}
