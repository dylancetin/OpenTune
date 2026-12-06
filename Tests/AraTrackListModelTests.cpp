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
    const auto overview = withoutGhostPlacements(out);
    check(overview.size() == 1 && overview[0].contentKey == key(1), "overview keeps only the Active placement");

    const std::vector<double> rates{ 44100.0, 48000.0, 96000.0, 22050.0 };
    const auto aligned = alignedWithoutGhostPlacements(out, rates);
    check(aligned.size() == 1 && aligned[0] == 44100.0, "aligned values follow the placement filter");

    // Capture placements default to Active and pass through unchanged.
    std::vector<FakePlacement> capture{ placement(100, 0.0), placement(101, 3.0) };
    check(withoutGhostPlacements(capture).size() == 2, "default-role placements are not filtered");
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
