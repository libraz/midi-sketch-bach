#include "composer/countersubject_line.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <utility>
#include <vector>

#include "composer/figuration.h"
#include "composer/form_director.h"
#include "composer/harmonic_plan.h"
#include "composer/harness_fixture.h"
#include "composer/material.h"
#include "composer/texture_helpers.h"
#include "core/basic_types.h"

namespace bach::composer {
namespace {

// A line of quarters in voice 0 over a statement in voice 1, given as (quarters, pitch) pairs.
struct Scene {
  std::vector<int> line;
  std::vector<std::pair<int, int>> source;
  detail::Mode mode = detail::Mode::Minor;
  int third_voice = -1;  // held under the whole line when set.
  bool move_doublings = true;
  int minor_chord_root = -1;  // one minor chord under the line when set.
  bool bass_to_come = false;  // the lowest voice rests here and is written after the line.
};

std::vector<int> settled(const Scene& scene) {
  std::vector<MaterialNote> line;
  std::vector<MaterialNote> source;
  ThemeToneRegistry registry;
  for (const int pitch : scene.line)
    line.push_back({static_cast<Tick>(line.size()) * kTicksPerBeat, kTicksPerBeat,
                    static_cast<std::uint8_t>(pitch)});
  Tick cursor = 0;
  for (const auto& [quarters, pitch] : scene.source) {
    const Tick duration = static_cast<Tick>(quarters) * kTicksPerBeat;
    source.push_back({cursor, duration, static_cast<std::uint8_t>(pitch)});
    registry.record(cursor, /*voice=*/1, pitch, duration);
    cursor += duration;
  }
  if (scene.third_voice >= 0)
    registry.record(0, /*voice=*/2, scene.third_voice, cursor);

  CountersubjectSetting setting;
  setting.source = &source;
  setting.voice = 0;
  setting.registry = &registry;
  setting.mode = scene.mode;
  HarmonicPlan plan;
  ChordEvent chord;
  chord.root_pc = static_cast<std::uint8_t>(std::max(scene.minor_chord_root, 0));
  chord.quality = ChordQuality::Minor;
  plan.chords.push_back(chord);
  plan.is_minor = scene.mode == detail::Mode::Minor;
  if (scene.minor_chord_root >= 0)
    setting.harmony = &plan;
  setting.source_is_lowest = scene.third_voice < 0 && !scene.bass_to_come;
  setting.move_doublings = scene.move_doublings;
  const int moved = settleCountersubjectLine(setting, line);

  std::vector<int> pitches;
  int changed = 0;
  for (std::size_t idx = 0; idx < line.size(); ++idx) {
    pitches.push_back(static_cast<int>(line[idx].pitch));
    changed += pitches.back() != scene.line[idx] ? 1 : 0;
  }
  EXPECT_EQ(moved > 0, changed > 0);
  return pitches;
}

TEST(CountersubjectLineTest, RisingAugmentedSecondRaisesTheSixth) {
  EXPECT_EQ(settled({{67, 68, 71, 72}, {{4, 55}}}), (std::vector<int>{67, 69, 71, 72}));
}

TEST(CountersubjectLineTest, FallingAugmentedSecondRaisesTheSixth) {
  EXPECT_EQ(settled({{72, 71, 68, 67}, {{4, 55}}}), (std::vector<int>{72, 71, 69, 67}));
}

// Over G and A flat held together, A and B flat add a second or stand beside their own inflection.
TEST(CountersubjectLineTest, AugmentedSecondStandsWhenEveryMoveIsWorse) {
  EXPECT_EQ(settled({{68, 71}, {{2, 55}}, detail::Mode::Minor, 56}), (std::vector<int>{68, 71}));
  EXPECT_EQ(settled({{68, 71}, {{2, 55}}}), (std::vector<int>{69, 71}));
}

TEST(CountersubjectLineTest, DoubledRisingLeadingToneMoves) {
  EXPECT_EQ(settled({{72, 71, 69, 67}, {{1, 55}, {1, 59}, {2, 60}}, detail::Mode::Major}),
            (std::vector<int>{72, 67, 69, 67}));
}

TEST(CountersubjectLineTest, DoubledFallingSeventhDegreeStays) {
  EXPECT_EQ(settled({{72, 71, 69, 67}, {{1, 55}, {1, 59}, {2, 57}}, detail::Mode::Major}),
            (std::vector<int>{72, 71, 69, 67}));
}

TEST(CountersubjectLineTest, DoublingsStayWhenOnlySecondsAreBroken) {
  EXPECT_EQ(settled({{72, 71, 69, 67},
                     {{1, 55}, {1, 59}, {2, 60}},
                     detail::Mode::Major,
                     -1,
                     /*move_doublings=*/false}),
            (std::vector<int>{72, 71, 69, 67}));
  EXPECT_EQ(
      settled({{67, 68, 71, 72}, {{4, 55}}, detail::Mode::Minor, -1, /*move_doublings=*/false}),
      (std::vector<int>{67, 69, 71, 72}));
}

// The leading tone lasts through the second and third quarter; the line's B enters on the third.
TEST(CountersubjectLineTest, DoublingEnteringAfterTheLeadingToneStandsInMajorOnly) {
  const std::vector<std::pair<int, int>> source = {{1, 55}, {2, 59}, {1, 60}};
  EXPECT_EQ(settled({{67, 69, 71, 74}, source, detail::Mode::Major}),
            (std::vector<int>{67, 69, 71, 74}));
  EXPECT_EQ(settled({{62, 67, 71, 70}, source, detail::Mode::Minor}),
            (std::vector<int>{62, 67, 68, 70}));
}

TEST(CountersubjectLineTest, OneLeadingToneKeepsOneDoubling) {
  EXPECT_EQ(settled({{67, 71, 69, 71, 74}, {{4, 59}, {1, 60}}, detail::Mode::Major}),
            (std::vector<int>{67, 74, 69, 71, 74}));
  // The one struck with the leading tone goes, and the later one stays.
  EXPECT_EQ(settled({{71, 69, 71, 74}, {{3, 59}, {1, 60}}, detail::Mode::Major}),
            (std::vector<int>{74, 69, 71, 74}));
}

// Over F minor with B in the statement, D is a third and E flat a diminished fourth.
TEST(CountersubjectLineTest, ConsonanceOffTheChordIsReadByItsSpelling) {
  Scene scene;
  scene.source = {{1, 55}, {1, 59}, {2, 60}};
  scene.minor_chord_root = 5;
  scene.line = {75, 71, 79, 74};
  EXPECT_EQ(settled(scene), (std::vector<int>{75, 74, 79, 74}));
}

// Over E minor no chord tone takes the place of B. A stands off the chord beside the B below it and
// is taken where the line steps on from it; D is a third against that B and may be left by leap.
TEST(CountersubjectLineTest, ToneOffTheChordIsTakenByStepOrByConsonantLeap) {
  Scene scene;
  scene.source = {{1, 55}, {1, 59}, {2, 60}};
  scene.mode = detail::Mode::Major;
  scene.minor_chord_root = 4;
  scene.line = {67, 71, 62, 72};
  EXPECT_EQ(settled(scene), (std::vector<int>{67, 69, 67, 72}));
  scene.line = {67, 71, 69, 74};
  EXPECT_EQ(settled(scene), (std::vector<int>{67, 74, 69, 74}));
}

// G in place of B would rise a fifth and then a fourth in one sweep, so D is taken instead; where D
// serves no better, G is taken and the C after it lowered.
TEST(CountersubjectLineTest, MoveOpensNoTwoLeapsInOneDirection) {
  const std::vector<std::pair<int, int>> source = {{1, 55}, {1, 59}, {2, 60}};
  EXPECT_EQ(settled({{60, 71, 72, 67}, source, detail::Mode::Major}),
            (std::vector<int>{60, 62, 72, 67}));
  EXPECT_EQ(settled({{60, 71, 72, 64}, source, detail::Mode::Major}),
            (std::vector<int>{60, 67, 69, 64}));
}

// D for B would repeat the D before it, so that one rises to E flat; the later D could not move.
TEST(CountersubjectLineTest, NeighbourMovesWhereNoSingleToneServes) {
  Scene scene;
  scene.source = {{1, 55}, {1, 59}, {2, 60}};
  scene.minor_chord_root = 5;
  scene.line = {74, 71, 79, 74};
  EXPECT_EQ(settled(scene), (std::vector<int>{75, 74, 79, 74}));
  scene.move_doublings = false;
  EXPECT_EQ(settled(scene), scene.line);
}

// The statement strikes A flat and moves on before the line's A.
// Over the statement's B no other tone of the key serves in place of the doubling, alone or with a
// neighbour moved: the line goes back to the G it left, though that is a second leap of a fifth.
TEST(CountersubjectLineTest, DoublingFallsBackToTheToneBeforeWhereNothingElseServes) {
  Scene scene;
  scene.line = {77, 80, 79, 86, 83, 75};
  scene.source = {{1, 63}, {1, 67}, {3, 59}, {1, 60}};
  scene.third_voice = 55;
  EXPECT_EQ(settled(scene), (std::vector<int>{77, 80, 79, 86, 79, 75}));
}

TEST(CountersubjectLineTest, RaisedSixthBesideALoweredOneStandsOnlyWhereItStepsUp) {
  const std::vector<std::pair<int, int>> source = {{1, 55}, {1, 56}, {1, 60}, {1, 55}};
  EXPECT_EQ(settled({{72, 74, 69, 71}, source}), (std::vector<int>{72, 74, 69, 71}));
  EXPECT_EQ(settled({{79, 72, 69, 67}, source}), (std::vector<int>{79, 72, 68, 67}));
  EXPECT_EQ(settled({{72, 71, 69, 72}, source}), (std::vector<int>{72, 71, 72, 70}));
  // Nothing to answer: no lowered sixth near, one left a full beat before, and a major key.
  EXPECT_EQ(settled({{79, 72, 69, 67}, {{4, 55}}}), (std::vector<int>{79, 72, 69, 67}));
  EXPECT_EQ(settled({{79, 74, 72, 69, 67}, {{1, 55}, {1, 56}, {1, 60}, {2, 55}}}),
            (std::vector<int>{79, 74, 72, 69, 67}));
  EXPECT_EQ(settled({{79, 72, 69, 67}, source, detail::Mode::Major}),
            (std::vector<int>{79, 72, 69, 67}));
}

// Over the statement's B every tone the doubling could move to at the bar head shuts D, F and A to
// a bass still to come: D struck above lets it take only an octave the line moves into.
TEST(CountersubjectLineTest, DoublingStandsWhereMovingItLeavesTheBassNoCleanChordTone) {
  Scene scene;
  scene.line = {67, 74, 72, 67, 71, 72, 64, 65};
  scene.source = {{3, 60}, {1, 62}, {1, 59}, {3, 60}};
  scene.mode = detail::Mode::Major;
  scene.minor_chord_root = 2;
  scene.bass_to_come = true;
  EXPECT_EQ(settled(scene), scene.line);

  // Over E, G and B the line's E leaves the bass a G.
  scene.minor_chord_root = 4;
  EXPECT_EQ(settled(scene), (std::vector<int>{67, 74, 72, 67, 64, 69, 64, 65}));
}

// The bass's tone is this line's concern only at a bar head it has not reached yet.
TEST(CountersubjectLineTest, DoublingMovesWhereNoBassToneIsStillToCome) {
  Scene scene;
  scene.line = {67, 74, 72, 67, 71, 72, 64, 65};
  scene.source = {{3, 60}, {1, 62}, {1, 59}, {3, 60}};
  scene.mode = detail::Mode::Major;
  scene.minor_chord_root = 2;
  scene.third_voice = 50;
  EXPECT_NE(settled(scene)[4], 71);

  scene.third_voice = -1;
  scene.bass_to_come = true;
  scene.line.insert(scene.line.begin(), 65);
  scene.source.front().first = 4;
  EXPECT_NE(settled(scene)[5], 71);
}

TEST(CountersubjectLineTest, LineNeverLeavesTheRangeItSpans) {
  EXPECT_EQ(settled({{71, 71, 71}, {{1, 55}, {1, 59}, {1, 60}}, detail::Mode::Major}),
            (std::vector<int>{71, 71, 71}));
}

TEST(CountersubjectLineTest, EmptyLineIsLeftAlone) {
  EXPECT_TRUE(settled({{}, {{4, 55}}}).empty());
}

// Nothing written after the line, nor the local respelling, puts an augmented second back.
TEST(CountersubjectLineTest, MinorFuguesStateNoAugmentedSecondInTheCountersubject) {
  for (const FormType form : {FormType::Fugue, FormType::PreludeAndFugue, FormType::ToccataAndFugue,
                              FormType::FantasiaAndFugue}) {
    int joins = 0;
    for (const SubjectCharacter character : {SubjectCharacter::Playful, SubjectCharacter::Severe}) {
      for (const std::uint16_t bars : {std::uint16_t{32}, std::uint16_t{64}}) {
        for (std::uint32_t seed = 0; seed < 8; ++seed) {
          ComposeRequest req;
          req.form = form;
          req.seed = seed;
          req.is_minor = true;
          req.character = character;
          req.target_bars = bars;
          HarnessFixture fixture;
          buildFormFixture(req, &fixture);
          const std::vector<MaterialNote>& line = fixture.material.countersubject;
          for (std::size_t idx = 0; idx + 1 < line.size(); ++idx) {
            if (line[idx].start_tick + line[idx].duration != line[idx + 1].start_tick)
              continue;
            ++joins;
            const KeyContext key = localKeyAt(fixture.harmony, line[idx].start_tick);
            EXPECT_FALSE(
                detail::isAugmentedSecond(line[idx].pitch, line[idx + 1].pitch, key.tonic_pc,
                                          key.is_minor ? detail::Mode::Minor : detail::Mode::Major))
                << static_cast<int>(form) << " seed " << seed << " bars " << bars << " tick "
                << line[idx].start_tick;
          }
        }
      }
    }
    EXPECT_GT(joins, 0) << static_cast<int>(form);
  }
}

}  // namespace
}  // namespace bach::composer
