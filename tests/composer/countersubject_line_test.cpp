#include "composer/countersubject_line.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdlib>
#include <utility>
#include <vector>

#include "composer/figuration.h"
#include "composer/form_director.h"
#include "composer/harmonic_plan.h"
#include "composer/harness_fixture.h"
#include "composer/leading_tone_exits.h"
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
  int local_tonic = 0;        // the minor or major key the whole passage has moved to.
  int tone_before = -1;  // the line voice's tone just before the line, which then starts later.
  Tick unit = kTicksPerBeat;  // the length of each line tone.
  int exits_drawn_by = -1;    // seed; leading tones take their exits over a dominant when set.
};

std::vector<int> settled(const Scene& scene) {
  std::vector<MaterialNote> line;
  std::vector<MaterialNote> source;
  ThemeToneRegistry registry;
  const Tick start = scene.tone_before >= 0 ? kTicksPerBar : 0;
  if (scene.tone_before >= 0)
    registry.record(start - kTicksPerBeat, /*voice=*/0, scene.tone_before, kTicksPerBeat);
  for (const int pitch : scene.line)
    line.push_back({start + static_cast<Tick>(line.size()) * scene.unit, scene.unit,
                    static_cast<std::uint8_t>(pitch)});
  Tick cursor = start;
  for (const auto& [quarters, pitch] : scene.source) {
    const Tick duration = static_cast<Tick>(quarters) * kTicksPerBeat;
    source.push_back({cursor, duration, static_cast<std::uint8_t>(pitch)});
    registry.record(cursor, /*voice=*/1, pitch, duration);
    cursor += duration;
  }
  if (scene.third_voice >= 0)
    registry.record(start, /*voice=*/2, scene.third_voice, cursor - start);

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
  if (scene.local_tonic != 0) {
    ModulationEvent modulation;
    modulation.to_tonic_pc = static_cast<std::uint8_t>(scene.local_tonic);
    modulation.to_is_minor = plan.is_minor;
    plan.modulations.push_back(modulation);
  }
  LeadingToneExits exits;
  if (scene.exits_drawn_by >= 0) {
    exits.seed = static_cast<std::uint32_t>(scene.exits_drawn_by);
    plan.chords.front().root_pc = 7;
    plan.chords.front().quality = ChordQuality::Dominant7;
    setting.exits = &exits;
  }
  if (scene.minor_chord_root >= 0 || scene.exits_drawn_by >= 0)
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
  EXPECT_EQ(moved > 0 || !exits.moved.empty(), changed > 0);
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

// The statement's tone sounding at each quarter of the line, from the line's first tone.
int statementAt(const Scene& scene, std::size_t quarter) {
  std::size_t end = 0;
  for (const auto& [quarters, pitch] : scene.source) {
    end += static_cast<std::size_t>(quarters);
    if (quarter < end)
      return pitch;
  }
  return -1;
}

bool hasAugmentedSecond(const std::vector<int>& line) {
  for (std::size_t idx = 1; idx < line.size(); ++idx) {
    if (detail::isAugmentedSecond(line[idx - 1], line[idx], 0, detail::Mode::Minor))
      return true;
  }
  return false;
}

// Whether any tone takes the leading tone's B while the statement holds it over the first half bar.
bool doublesStatementB(const std::vector<int>& line) {
  return line[0] % 12 == 11 || line[1] % 12 == 11;
}

// The augmented second is broken from above: raising the sixth to A would rub against the held B
// flat, so B gives way to B flat.
TEST(CountersubjectLineTest, BrokenSecondAddsNoSemitoneAgainstTheStatement) {
  const Scene scene{{65, 68, 71}, {{3, 58}}};
  const std::vector<int> line = settled(scene);
  EXPECT_FALSE(hasAugmentedSecond(line));
  for (std::size_t idx = 0; idx < line.size(); ++idx) {
    const int interval = std::abs(line[idx] - statementAt(scene, idx)) % 12;
    EXPECT_TRUE(interval != 1 && interval != 11) << "tone " << idx;
  }
}

TEST(CountersubjectLineTest, MoveOpensNoParallelFifthOrOctaveWithTheStatement) {
  const Scene scene{{71, 68, 67}, {{2, 62}, {1, 60}}};
  const std::vector<int> line = settled(scene);
  EXPECT_FALSE(hasAugmentedSecond(line));
  for (std::size_t idx = 1; idx < line.size(); ++idx) {
    const int before = (line[idx - 1] - statementAt(scene, idx - 1)) % 12;
    const int after = (line[idx] - statementAt(scene, idx)) % 12;
    const bool both_move = statementAt(scene, idx) != statementAt(scene, idx - 1);
    EXPECT_FALSE(both_move && before == after && (after == 0 || after == 7)) << "tone " << idx;
  }
}

// The doubled B moves, but not so that the line leaps into an octave with the rising statement.
TEST(CountersubjectLineTest, MoveOpensNoHiddenOctaveWithTheStatement) {
  const Scene scene{{67, 71, 72}, {{2, 59}, {1, 60}}};
  const std::vector<int> line = settled(scene);
  EXPECT_FALSE(doublesStatementB(line));
  EXPECT_FALSE(line[2] % 12 == 0 && line[2] - line[1] > 2)
      << line[1] << " leaps to " << line[2] << " as B rises to C below";
}

TEST(CountersubjectLineTest, BrokenSecondOpensNoTritoneOrSeventhLeap) {
  const std::vector<int> line = settled({{68, 71, 75}, {{3, 59}}});
  EXPECT_FALSE(hasAugmentedSecond(line));
  for (std::size_t idx = 1; idx < line.size(); ++idx) {
    const int size = std::abs(line[idx] - line[idx - 1]);
    EXPECT_TRUE(size != 6 && size != 10 && size != 11) << "into tone " << idx;
  }
}

TEST(CountersubjectLineTest, BrokenSecondOpensNoLeapOfASixth) {
  Scene scene{{68, 71, 79}, {{1, 59}, {2, 60}}};
  scene.bass_to_come = true;
  const std::vector<int> line = settled(scene);
  EXPECT_FALSE(hasAugmentedSecond(line));
  for (std::size_t idx = 1; idx < line.size(); ++idx)
    EXPECT_LT(std::abs(line[idx] - line[idx - 1]), 9) << "into tone " << idx;
}

// The voice's last tone before the line counts: no leap of a sixth from it into the new opening.
TEST(CountersubjectLineTest, MoveReadsTheToneTheVoiceSoundedBeforeTheLine) {
  Scene scene{{71, 68, 69}, {{3, 62}}};
  scene.tone_before = 79;
  const std::vector<int> line = settled(scene);
  EXPECT_FALSE(hasAugmentedSecond(line));
  EXPECT_LT(std::abs(line.front() - scene.tone_before), 9);
}

// A natural belongs to the minor key only where the chord has it, and there it breaks the second.
TEST(CountersubjectLineTest, ToneOfTheChordOutsideTheScaleBreaksTheSecond) {
  Scene scene{{68, 71, 70}, {{3, 58}}};
  scene.minor_chord_root = 9;
  EXPECT_FALSE(hasAugmentedSecond(settled(scene)));
}

// The key of the passage is F minor, yet the statement's B still rises to the home tonic.
TEST(CountersubjectLineTest, LeadingToneOfTheHomeKeyIsNotDoubledInAnotherKey) {
  Scene scene{{68, 71, 75}, {{2, 59}, {1, 60}}};
  scene.minor_chord_root = 2;
  scene.local_tonic = 5;
  EXPECT_FALSE(doublesStatementB(settled(scene)));
}

// Over the lowest voice's statement no bass is still to come, so the bar head asks nothing of it.
TEST(CountersubjectLineTest, DoublingMovesAtABarHeadOverTheStatementInTheBass) {
  Scene scene{{67, 71, 68}, {{2, 59}, {1, 60}}};
  scene.minor_chord_root = 9;
  EXPECT_FALSE(doublesStatementB(settled(scene)));
}

// An opening tone has nothing to move from, so a bass may still take the fifth under it.
TEST(CountersubjectLineTest, OpeningToneMayStandAFifthOverTheBassToCome) {
  Scene scene{{68, 71, 75}, {{2, 59}, {1, 60}}};
  scene.minor_chord_root = 5;
  scene.bass_to_come = true;
  EXPECT_FALSE(doublesStatementB(settled(scene)));
}

// G at the bar head would leave D, F and A only a fourth under it for the bass to come.
TEST(CountersubjectLineTest, BarHeadToneLeavesTheBassMoreThanAFourth) {
  Scene scene{{71, 67, 62}, {{1, 59}, {2, 60}}, detail::Mode::Major};
  scene.minor_chord_root = 2;
  scene.bass_to_come = true;
  const std::vector<int> line = settled(scene);
  EXPECT_FALSE(doublesStatementB(line));
  EXPECT_NE(line.front(), 67);
}

// The line keeps the chord's F on the bar head and breaks the second further on.
TEST(CountersubjectLineTest, MoveKeepsTheChordToneOnABeat) {
  Scene scene{{65, 68, 64}, {{2, 59}}, detail::Mode::Major};
  scene.minor_chord_root = 2;
  const std::vector<int> line = settled(scene);
  EXPECT_EQ(line.front() % 12, 5);
}

// The eighth between the beats leaps on to B, so it stays A flat, the third of the chord.
TEST(CountersubjectLineTest, MoveKeepsTheChordToneBesideALeapBetweenBeats) {
  Scene scene{{65, 68, 71}, {{2, 59}}};
  scene.minor_chord_root = 5;
  scene.unit = kTicksPerBeat / 2;
  EXPECT_EQ(settled(scene)[1], 68);
}

// B flat is dissonant over the held C, but taken by step it needs no consonance to excuse it.
TEST(CountersubjectLineTest, DissonanceTakenByStepNeedsNoPreparation) {
  Scene scene{{68, 68, 71}, {{3, 60}}};
  scene.minor_chord_root = 8;
  EXPECT_FALSE(hasAugmentedSecond(settled(scene)));
}

// The line over a dominant with its leading tones settled.
std::vector<int> answered(Scene scene, int seed = 0) {
  scene.exits_drawn_by = seed;
  return settled(scene);
}

TEST(CountersubjectLineTest, LeadingToneIsAnsweredByTheTonicAboveIt) {
  EXPECT_EQ(answered({{75, 71, 65}, {{5, 53}}}), (std::vector<int>{74, 71, 72}));
  EXPECT_EQ(settled({{75, 71, 65}, {{5, 53}}}), (std::vector<int>{75, 71, 65}));
}

TEST(CountersubjectLineTest, MajorLeadingToneKeepsTheExitItHas) {
  EXPECT_EQ(answered({{59, 63}, {{4, 48}}, detail::Mode::Major}), (std::vector<int>{59, 63}));
  EXPECT_EQ(answered({{59, 63}, {{4, 48}}}), (std::vector<int>{59, 60}));
}

TEST(CountersubjectLineTest, RepeatedLeadingToneWaitsForItsLast) {
  EXPECT_EQ(answered({{59, 63, 59}, {{1, 59}}}), (std::vector<int>{59, 63, 59}));
}

// B, B flat, C: the plain seventh takes the leading tone down, so the later C does not answer it.
TEST(CountersubjectLineTest, PlainSeventhBeforeTheTonicLeavesTheLeadingToneUnanswered) {
  EXPECT_EQ(answered({{59, 58, 60}, {{5, 60}}}), (std::vector<int>{59, 60, 58}));
}

TEST(CountersubjectLineTest, TonicWithinAWholeNoteAnswersTheLeadingTone) {
  EXPECT_EQ(answered({{71, 68, 62, 68, 72}, {{6, 51}}}), (std::vector<int>{71, 67, 62, 68, 72}));
}

// C on the second beat would strike a second with the B flat under it.
TEST(CountersubjectLineTest, ExitStrikesNoNewDissonanceOnABeat) {
  Scene scene{{75, 71, 65, 60, 65}, {{3, 58}}};
  scene.unit = kTicksPerBeat / 2;
  EXPECT_EQ(answered(scene), (std::vector<int>{75, 71, 67, 72, 65}));
}

// E flat down to C against B flat up to C is an octave closed in contrary motion.
TEST(CountersubjectLineTest, ExitClosesNoBattuta) {
  EXPECT_EQ(answered({{71, 75, 68}, {{2, 58}, {3, 60}}}), (std::vector<int>{71, 74, 72}));
}

// Only a line of two neighbouring leaps brings the tonic, and it is taken.
TEST(CountersubjectLineTest, ExitMayLeapAFifthTwiceWhereNoOtherLineServes) {
  EXPECT_EQ(answered({{67, 60, 58, 59, 65}, {{4, 51}}}), (std::vector<int>{67, 60, 67, 59, 60}));
}

// Among such lines are those with a third tone moved, and the piece's seed draws from them all.
TEST(CountersubjectLineTest, ExitOfTwoLeapsIsDrawnFromLinesOfUpToThreeOtherTones) {
  const Scene scene{{59, 63, 68, 75, 77, 75}, {{9, 51}}};
  EXPECT_EQ(answered(scene), (std::vector<int>{59, 67, 59, 60, 67, 75}));
  EXPECT_NE(answered(scene, 1), answered(scene, 0));
}

// With the bass still to be written the exit keeps to tones of the chord.
TEST(CountersubjectLineTest, ExitOverAnOpenBassStaysInTheChord) {
  Scene scene{{71, 71, 75}, {{8, 60}}};
  scene.third_voice = 46;
  EXPECT_EQ(answered(scene), (std::vector<int>{71, 71, 75}));
}

// B, C, B would answer the first leading tone and leave another behind it.
TEST(CountersubjectLineTest, ExitLeavesNoOtherLeadingToneWaiting) {
  EXPECT_EQ(answered({{71, 70, 72}, {{5, 59}}}), (std::vector<int>{71, 72, 70}));
}

TEST(CountersubjectLineTest, ExitMovesTheLineLeast) {
  EXPECT_EQ(answered({{75, 71, 65}, {{5, 53}}}).front(), 74);
}

TEST(CountersubjectLineTest, ExitStaysWithinTheCompassOfTheLine) {
  EXPECT_EQ(answered({{71, 68}, {{1, 55}}}), (std::vector<int>{71, 69}));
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
