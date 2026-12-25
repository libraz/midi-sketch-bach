#include "composer/arrival_relief.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

#include "composer/harmonic_plan.h"
#include "composer/material.h"
#include "composer/texture_helpers.h"
#include "core/basic_types.h"

namespace bach::composer {
namespace {

constexpr Tick kBeat = kTicksPerBeat;
constexpr Tick kBar = kTicksPerBar;

MaterialNote tone(Tick start, Tick duration, int pitch) {
  MaterialNote note;
  note.start_tick = start;
  note.duration = duration;
  note.pitch = static_cast<std::uint8_t>(pitch);
  return note;
}

// G major under the first bar, C major after it.
HarmonicPlan dominantToTonic() {
  HarmonicPlan plan;
  ChordEvent dominant;
  dominant.start_tick = 0;
  dominant.root_pc = 7;
  dominant.quality = ChordQuality::Major;
  ChordEvent tonic;
  tonic.start_tick = kBar;
  tonic.root_pc = 0;
  tonic.quality = ChordQuality::Major;
  plan.chords = {dominant, tonic};
  return plan;
}

// One bar of figuration ending on D6 over G2.
std::vector<MaterialNote> openingBar() {
  return {tone(0, kBeat, 79), tone(kBeat, kBeat, 74), tone(2 * kBeat, kBeat, 83),
          tone(3 * kBeat, kBeat, 86)};
}

void relieve(std::vector<MaterialNote>& line, const ThemeToneRegistry& registry, int bars,
             const std::vector<ReliefFixedWindow>& fixed) {
  relieveArrivals(lineInTickOrder({&line}), registry, /*voice=*/0, /*num_voices=*/3, bars,
                  dominantToTonic(), ReliefLineBounds{}, kTicksPerBeat, fixed);
}

// D6 over G2 into G5 over C2 is a parallel fifth: the free tone moves, the fixed head stays.
TEST(ArrivalReliefTest, ToneBeforeAFixedStretchAnswersForItsHead) {
  ThemeToneRegistry registry;
  registry.record(0, /*voice=*/2, 43, kBar);
  registry.record(kBar, /*voice=*/2, 36, kBar);
  std::vector<MaterialNote> line = openingBar();
  line.push_back(tone(kBar, kBar, 79));
  relieve(line, registry, /*bars=*/2, {{kBar, 2 * kBar}});
  EXPECT_NE(line[3].pitch, 86);
  EXPECT_EQ(line[4].pitch, 79);
  const std::vector<ConcurrentMotion> into_head = {{/*voice=*/2, 43, 36}};
  EXPECT_EQ(perfectFaultRank(line[3].pitch, line[4].pitch, into_head), 0);
}

// The parallel stands between the fixed stretch and the head after it. Neither tone may
// move, and the last free tone before the stretch is not part of it.
TEST(ArrivalReliefTest, FaultLeavingAFixedStretchMovesNothing) {
  ThemeToneRegistry registry;
  registry.record(0, /*voice=*/2, 43, 2 * kBar);
  registry.record(2 * kBar, /*voice=*/2, 36, kBar);
  std::vector<MaterialNote> line = openingBar();
  line.push_back(tone(kBar, kBar, 86));
  line.push_back(tone(2 * kBar, kBar, 79));
  relieve(line, registry, /*bars=*/3, {{kBar, 2 * kBar}});
  const std::vector<int> expected = {79, 74, 83, 86, 86, 79};
  ASSERT_EQ(line.size(), expected.size());
  for (std::size_t idx = 0; idx < line.size(); ++idx)
    EXPECT_EQ(static_cast<int>(line[idx].pitch), expected[idx]) << "note " << idx;
}

TEST(ArrivalReliefTest, ToneBeforeARestAnswersForNothing) {
  ThemeToneRegistry registry;
  registry.record(0, /*voice=*/2, 43, 2 * kBar);
  registry.record(2 * kBar, /*voice=*/2, 36, kBar);
  std::vector<MaterialNote> line = openingBar();
  line.push_back(tone(2 * kBar, kBar, 79));
  relieve(line, registry, /*bars=*/3, {});
  EXPECT_EQ(line[3].pitch, 86);
}

// The same arrival heard directly is relieved, so the rest is what spares it above.
TEST(ArrivalReliefTest, ToneRunningIntoAnArrivalIsRelieved) {
  ThemeToneRegistry registry;
  registry.record(0, /*voice=*/2, 43, kBar);
  registry.record(kBar, /*voice=*/2, 36, kBar);
  std::vector<MaterialNote> line = openingBar();
  line.push_back(tone(kBar, kBar, 79));
  relieve(line, registry, /*bars=*/2, {});
  EXPECT_NE(line[3].pitch, 86);
}

}  // namespace
}  // namespace bach::composer
