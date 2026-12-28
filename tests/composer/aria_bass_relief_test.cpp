#include "composer/aria_bass_relief.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "composer/figuration.h"
#include "composer/material.h"
#include "core/basic_types.h"

namespace bach::composer {
namespace {

using detail::Mode;

constexpr int kBar = 1;
constexpr Tick kEighth = kTicksPerBeat / 2;
constexpr Tick kSixteenth = kTicksPerBeat / 4;

MaterialNote tone(int start, int duration, int pitch) {
  MaterialNote note;
  note.start_tick = static_cast<Tick>(start);
  note.duration = static_cast<Tick>(duration);
  note.pitch = static_cast<std::uint8_t>(pitch);
  return note;
}

// One bar over a dominant or a mediant, with what stands on either side of it.
struct Scene {
  Mode mode = Mode::Major;
  std::vector<MaterialNote> top;
  std::vector<MaterialNote> middle;
  std::vector<MaterialNote> bass;
};

std::vector<AriaBassLine> admitted(const Scene& scene) {
  return admittedAriaBassLines({&scene.top, &scene.middle}, scene.bass, scene.mode, kBar);
}

// The bass after the pass over the scene's one bar.
std::vector<MaterialNote> relieved(const Scene& scene) {
  std::vector<MaterialNote> bass = scene.bass;
  relieveStruckLeadingTones({&scene.top, &scene.middle}, scene.mode, kBar, kBar + 1, &bass);
  return bass;
}

// The same, the scene standing `bars` bars later; the bass is given back at its own place.
std::vector<MaterialNote> relievedLater(Scene scene, int bars) {
  const Tick shift = static_cast<Tick>(bars) * kTicksPerBar;
  for (std::vector<MaterialNote>* line : {&scene.top, &scene.middle, &scene.bass}) {
    for (MaterialNote& note : *line)
      note.start_tick += shift;
  }
  const int bar = kBar + bars;
  relieveStruckLeadingTones({&scene.top, &scene.middle}, scene.mode, bar, bar + 1, &scene.bass);
  for (MaterialNote& note : scene.bass)
    note.start_tick -= shift;
  return scene.bass;
}

using Line = std::array<int, 8>;

// The bar's eight tones, a tone struck twice in a row read once.
std::vector<int> barTones(const std::vector<MaterialNote>& bass) {
  std::vector<int> tones;
  for (const MaterialNote& note : bass) {
    if (note.start_tick / kTicksPerBar == kBar && (tones.empty() || tones.back() != note.pitch))
      tones.push_back(note.pitch);
  }
  return tones;
}

std::vector<int> asTones(const Line& line) {
  return {line.begin(), line.end()};
}

bool admits(const std::vector<AriaBassLine>& lines, const Line& line) {
  return std::any_of(lines.begin(), lines.end(), [&](const AriaBassLine& other) {
    return std::equal(line.begin(), line.end(), other.tones.begin(), other.tones.end());
  });
}

// A dotted bar on E under a B struck again in the top voice.
Scene mediantUnderALeadingTone() {
  return {Mode::Major,
          {tone(1440, 480, 72), tone(1920, 480, 83), tone(2400, 480, 76), tone(2880, 480, 83),
           tone(3360, 480, 76), tone(3840, 480, 81)},
          {tone(1440, 480, 67), tone(1920, 1920, 67), tone(3840, 2160, 60)},
          {tone(1800, 120, 36), tone(1920, 360, 40), tone(2280, 120, 41), tone(2400, 360, 43),
           tone(2760, 120, 41), tone(2880, 360, 40), tone(3240, 120, 47), tone(3360, 360, 43),
           tone(3720, 120, 40), tone(3840, 360, 41)}};
}

// A dotted bar on G under a middle voice that holds B from its second eighth on.
Scene dominantUnderAHeldLeadingTone() {
  return {Mode::Major,
          {tone(1440, 480, 76), tone(1920, 480, 74), tone(2400, 480, 79), tone(2880, 480, 83),
           tone(3360, 480, 79), tone(3840, 240, 76)},
          {tone(1440, 720, 60), tone(2160, 1680, 59)},
          {tone(1800, 120, 41), tone(1920, 360, 43), tone(2280, 120, 45), tone(2400, 360, 47),
           tone(2760, 120, 45), tone(2880, 360, 43), tone(3240, 120, 47), tone(3360, 360, 50),
           tone(3720, 120, 43), tone(3840, 120, 36)}};
}

// A bar on G in minor under two canon lines that both stand on B.
Scene minorDominantUnderACanon() {
  return {Mode::Minor,
          {tone(1440, 480, 82), tone(1920, 240, 83), tone(2160, 240, 81), tone(2400, 480, 83),
           tone(2880, 240, 83), tone(3120, 240, 84), tone(3360, 480, 83), tone(3840, 240, 80)},
          {tone(1440, 480, 60), tone(1920, 240, 59), tone(2160, 240, 60), tone(2400, 480, 59),
           tone(2880, 240, 59), tone(3120, 240, 57), tone(3360, 480, 59), tone(3840, 240, 60)},
          {tone(1800, 120, 41), tone(1920, 480, 43), tone(2400, 240, 45), tone(2640, 120, 47),
           tone(2760, 120, 45), tone(2880, 480, 43), tone(3360, 240, 47), tone(3600, 120, 50),
           tone(3720, 120, 43), tone(3840, 480, 36)}};
}

// A dotted bar on A whose bass strikes B under the top's B on its fourth and its sixth tone.
Scene submediantUnderAPassingLeadingTone() {
  return {Mode::Major,
          {tone(1440, 240, 79), tone(1680, 240, 77), tone(1920, 240, 76), tone(2160, 240, 77),
           tone(2400, 240, 81), tone(2640, 240, 83), tone(2880, 240, 84), tone(3120, 240, 83),
           tone(3360, 240, 81), tone(3600, 240, 79), tone(3840, 240, 76)},
          {tone(1440, 480, 62), tone(1920, 1440, 60), tone(3360, 480, 64)},
          {tone(1440, 360, 47), tone(1800, 120, 43), tone(1920, 360, 45), tone(2280, 120, 52),
           tone(2400, 360, 48), tone(2760, 120, 47), tone(2880, 360, 45), tone(3240, 120, 47),
           tone(3360, 360, 48), tone(3720, 120, 45), tone(3840, 120, 36)}};
}

// An even bar on E whose sixth tone strikes B under the top's B; its first half leaves B free.
Scene mediantUnderALateLeadingTone() {
  return {Mode::Major,
          {tone(1440, 480, 72), tone(1920, 960, 76), tone(2880, 480, 83), tone(3360, 960, 81)},
          {tone(1440, 1920, 67), tone(3360, 960, 69)},
          {tone(1680, 240, 36), tone(1920, 240, 40), tone(2160, 240, 47), tone(2400, 240, 43),
           tone(2640, 240, 41), tone(2880, 240, 40), tone(3120, 240, 47), tone(3360, 240, 43),
           tone(3600, 240, 40), tone(3840, 240, 41)}};
}

// Each line is the one the bar would take, or would take a turn on, but for the reason named.
TEST(AriaBassReliefTest, ALineIsRefusedForEachOfItsFaults) {
  struct Refusal {
    const char* reason;
    Scene scene;
    Line line;
  };
  const Scene mediant = mediantUnderALeadingTone();
  const Scene dominant = dominantUnderAHeldLeadingTone();
  const Scene minor = minorDominantUnderACanon();
  const Scene late = mediantUnderALateLeadingTone();
  EXPECT_TRUE(admits(admitted(late), {{40, 47, 43, 41, 40, 43, 41, 40}}));
  const std::vector<Refusal> refusals = {
      {"a tone under C2", late, {{40, 35, 36, 43, 40, 43, 41, 40}}},
      {"a leading tone with another voice's", mediant, {{40, 47, 43, 41, 40, 41, 43, 40}}},
      {"a hidden fifth from tone to tone", mediant, {{40, 41, 43, 36, 40, 41, 43, 40}}},
      {"a seventh struck on a beat", mediant, {{40, 41, 43, 41, 40, 43, 41, 40}}},
      {"a fourth struck on a beat", mediant, {{40, 41, 43, 41, 40, 43, 47, 40}}},
      {"a tone repeated", mediant, {{40, 41, 43, 41, 40, 43, 43, 40}}},
      {"a leap over a fifth", mediant, {{40, 41, 43, 48, 40, 41, 43, 40}}},
      {"a contrary fifth from beat to beat", mediant, {{40, 41, 43, 41, 40, 43, 36, 40}}},
      {"more dissonances off the beat", mediant, {{40, 41, 43, 41, 40, 41, 43, 40}}},
      {"more fourths off the beat", mediant, {{40, 38, 36, 43, 40, 41, 43, 40}}},
      {"more leaps", mediant, {{40, 43, 48, 43, 40, 41, 43, 40}}},
      {"the root on another tone", dominant, {{43, 45, 43, 45, 43, 40, 38, 43}}},
      {"a new dissonance off the beat by leap", dominant, {{43, 41, 40, 38, 43, 41, 40, 43}}},
      {"the flat third against the leading tone", minor, {{43, 39, 38, 39, 43, 47, 45, 43}}},
      {"the two sixths of the minor side by side", minor, {{43, 45, 44, 45, 43, 38, 39, 43}}},
      {"dissonant over the root by leap", minor, {{43, 45, 38, 44, 43, 47, 45, 43}}},
  };
  for (const Refusal& refusal : refusals)
    EXPECT_FALSE(admits(admitted(refusal.scene), refusal.line)) << refusal.reason;
}

TEST(AriaBassReliefTest, ABarThatAdmitsNoLineStaysAsItIs) {
  const Scene scene = mediantUnderALeadingTone();
  EXPECT_TRUE(admitted(scene).empty());
  EXPECT_EQ(barTones(relieved(scene)), barTones(scene.bass));
}

// Both strokes go: the bar walks down from its root and out through its sixth.
TEST(AriaBassReliefTest, TheBarTakesALineWithoutTheStroke) {
  const std::vector<int> walk = {43, 41, 40, 41, 43, 40, 38, 43};
  EXPECT_EQ(barTones(relieved(dominantUnderAHeldLeadingTone())), walk);
}

// The fewest leaps come first, then the fewest changed tones.
TEST(AriaBassReliefTest, StepsAreTakenBeforeLeapsAndFewChangesBeforeMany) {
  const Scene dominant = dominantUnderAHeldLeadingTone();
  const Line leaping = {{43, 38, 40, 41, 43, 40, 38, 43}};
  EXPECT_TRUE(admits(admitted(dominant), leaping));
  EXPECT_NE(barTones(relieved(dominant)), asTones(leaping));

  const Scene minor = minorDominantUnderACanon();
  const Line rewritten = {{43, 38, 39, 41, 43, 38, 39, 43}};
  EXPECT_TRUE(admits(admitted(minor), rewritten));
  EXPECT_EQ(barTones(relieved(minor)), (std::vector<int>{43, 50, 51, 50, 43, 47, 45, 43}));
}

// Lines that weigh the same take turns, so a bar that comes back is not always answered alike.
TEST(AriaBassReliefTest, LinesThatWeighTheSameTakeTurnsByBar) {
  const Scene scene = minorDominantUnderACanon();
  const std::vector<int> next = barTones(relievedLater(scene, 1));
  EXPECT_NE(next, barTones(relieved(scene)));
  EXPECT_NE(next, barTones(scene.bass));
}

// The bar strikes B twice under the top's B and can lose either stroke, not both. Whatever turn it
// takes, the earlier goes and the later stays.
TEST(AriaBassReliefTest, OfTwoStrokesWhereOneCanGoTheEarlierGoes) {
  constexpr std::size_t kEarlier = 3;
  constexpr std::size_t kLater = 5;
  const Scene scene = submediantUnderAPassingLeadingTone();
  const auto keeps = [](const auto& tones, std::size_t place) { return tones[place] == 47; };
  const std::vector<AriaBassLine> lines = admitted(scene);
  for (const std::size_t place : {kEarlier, kLater}) {
    EXPECT_TRUE(std::any_of(lines.begin(), lines.end(), [&](const AriaBassLine& line) {
      return line.strokes == 1 && keeps(line.tones, place);
    })) << place;
  }
  for (int bars = 0; bars < 6; ++bars) {
    const std::vector<int> tones = barTones(relievedLater(scene, bars));
    ASSERT_EQ(tones.size(), 8u);
    EXPECT_FALSE(keeps(tones, kEarlier)) << bars;
    EXPECT_TRUE(keeps(tones, kLater)) << bars;
  }
}

// Without a voice that holds the leading tone the bass may state it.
TEST(AriaBassReliefTest, ABarWithNoHeldLeadingToneIsNotRead) {
  Scene scene = dominantUnderAHeldLeadingTone();
  scene.middle = {tone(1440, 720, 60), tone(2160, 1680, 62)};
  scene.top[3] = tone(2880, 480, 79);
  EXPECT_TRUE(admitted(scene).empty());
  EXPECT_EQ(barTones(relieved(scene)), barTones(scene.bass));
}

// A beat-head tone struck twice stays one tone of the line, and no onset or duration moves.
TEST(AriaBassReliefTest, ATonePulsedOnItsBeatMovesAsOne) {
  Scene scene = dominantUnderAHeldLeadingTone();
  const std::vector<int> tones = barTones(scene.bass);
  ASSERT_EQ(tones.size(), 8u);
  std::vector<MaterialNote> pulsed = {scene.bass.front()};
  for (std::size_t beat = 0; beat < 4; ++beat) {
    const int head = static_cast<int>(kTicksPerBar + beat * kTicksPerBeat);
    pulsed.push_back(tone(head, kSixteenth, tones[beat * 2]));
    pulsed.push_back(tone(head + static_cast<int>(kSixteenth), kSixteenth, tones[beat * 2]));
    pulsed.push_back(tone(head + static_cast<int>(kEighth), kEighth, tones[beat * 2 + 1]));
  }
  pulsed.push_back(scene.bass.back());
  scene.bass = pulsed;
  const std::vector<MaterialNote> after = relieved(scene);
  EXPECT_EQ(barTones(after), (std::vector<int>{43, 41, 40, 41, 43, 40, 38, 43}));
  ASSERT_EQ(after.size(), pulsed.size());
  for (std::size_t idx = 0; idx < after.size(); ++idx) {
    EXPECT_EQ(after[idx].start_tick, pulsed[idx].start_tick);
    EXPECT_EQ(after[idx].duration, pulsed[idx].duration);
  }
  for (std::size_t beat = 0; beat < 4; ++beat)
    EXPECT_EQ(after[1 + beat * 3].pitch, after[2 + beat * 3].pitch);
}

}  // namespace
}  // namespace bach::composer
