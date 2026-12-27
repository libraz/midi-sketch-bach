#include "composer/leading_tone_exits.h"

#include <gtest/gtest.h>

#include <array>
#include <optional>
#include <utility>
#include <vector>

#include "composer/harmonic_plan.h"
#include "composer/harness_fixture.h"
#include "composer/material.h"
#include "composer/voice_intent.h"
#include "core/basic_types.h"

namespace bach::composer {
namespace {

constexpr Tick kEighth = kTicksPerBeat / 2;

// Three voices from the first bar on, given as (eighths, pitch) pairs; every tick is in eighths. A
// negative pitch is a rest.
struct Scene {
  std::array<std::vector<std::pair<int, int>>, 3> voices;
  std::size_t figured = 0;  // the voice whose tones are figuration; it may move.
  std::optional<VoiceStretch> statement;
  std::optional<VoiceStretch> moved;
  bool sets_out_from_moved = false;  // a figure of the figured voice starts where `moved` ends.
  int suspension = -1;               // prepared here in another voice and resolved a beat later.
  int highest = 84;                  // of every voice.
  bool is_minor = true;
  bool in_relative_major = false;  // E flat major is the key in force from the first bar.
  std::vector<std::pair<int, ChordQuality>> chords;  // one a bar, C minor after them.
};

std::vector<int> settled(const Scene& scene) {
  constexpr int kBars = 4;
  constexpr int kLowest = 36;
  HarnessFixture piece;
  piece.harmony.is_minor = scene.is_minor;
  for (std::size_t bar = 0; bar < kBars; ++bar) {
    const auto [root, quality] =
        bar < scene.chords.size() ? scene.chords[bar] : std::pair{0, ChordQuality::Minor};
    ChordEvent chord;
    chord.start_tick = static_cast<Tick>(bar) * kTicksPerBar;
    chord.root_pc = static_cast<std::uint8_t>(root);
    chord.quality = quality;
    chord.degree = root == 7 ? RomanNumeral::V : RomanNumeral::I;
    piece.harmony.chords.push_back(chord);
  }
  if (scene.in_relative_major) {
    ModulationEvent modulation;
    modulation.to_tonic_pc = 3;
    modulation.from_is_minor = true;
    piece.harmony.modulations.push_back(modulation);
  }
  const auto add_span = [&](VoiceIntent intent, VoiceId voice, Tick start, Tick end) {
    Span span;
    span.voice = voice;
    span.start_tick = start;
    span.end_tick = end;
    span.intent = intent;
    piece.voice_plan.spans.push_back(span);
  };
  const auto in_ticks = [](const VoiceStretch& stretch) {
    return VoiceStretch{stretch.start * kEighth, stretch.end * kEighth, stretch.voice};
  };
  if (scene.statement) {
    const VoiceStretch statement = in_ticks(*scene.statement);
    add_span(VoiceIntent::SubjectCarrier, statement.voice, statement.start, statement.end);
  }
  std::vector<VoiceStretch> moved;
  if (scene.moved)
    moved.push_back(in_ticks(*scene.moved));
  if (scene.sets_out_from_moved)
    add_span(VoiceIntent::FigurationCarrier, static_cast<VoiceId>(scene.figured), moved.front().end,
             kBars * kTicksPerBar);
  if (scene.suspension >= 0) {
    SuspensionPattern pattern;
    pattern.voice = static_cast<VoiceId>((scene.figured + 1) % 3);
    pattern.preparation_tick = static_cast<Tick>(scene.suspension) * kEighth;
    pattern.suspension_tick = pattern.preparation_tick + kEighth;
    pattern.resolution_tick = pattern.suspension_tick + kEighth;
    piece.material.suspension_patterns.push_back(pattern);
  }

  std::vector<MaterialNote> figure(scene.voices[scene.figured].size());
  FinishedLines lines;
  for (std::size_t voice = 0; voice < lines.size(); ++voice) {
    Tick start = 0;
    for (const auto& [eighths, pitch] : scene.voices[voice]) {
      const Tick begin = start;
      start += static_cast<Tick>(eighths) * kEighth;
      if (pitch < 0)
        continue;
      FinishedTone tone{begin, start, pitch};
      if (voice == scene.figured) {
        MaterialNote& note = figure[lines[voice].size()];
        note = {begin, start - begin, static_cast<std::uint8_t>(pitch)};
        tone.figure = &note;
        tone.movable = true;
      }
      lines[voice].push_back(tone);
    }
  }
  settleFigurationExits(piece, {kLowest, kLowest, kLowest},
                        {scene.highest, scene.highest, scene.highest}, lines, moved);
  std::vector<int> pitches;
  for (std::size_t index = 0; index < lines[scene.figured].size(); ++index) {
    pitches.push_back(static_cast<int>(figure[index].pitch));
    EXPECT_EQ(lines[scene.figured][index].pitch, pitches.back());
  }
  return pitches;
}

// Tones are read from the given tick on, a repeated pitch outside the figuration as one tone.
TEST(LeadingToneExitsTest, FinishedLinesStartAtTheGivenTick) {
  HarnessFixture piece;
  Span span;
  span.end_tick = 2 * kTicksPerBar;
  piece.voice_plan.spans.push_back(span);
  FigurationSection section;
  section.voice = 1;
  section.notes = {{0, kTicksPerBar, 60}, {kTicksPerBar, kTicksPerBeat, 62}};
  piece.material.figuration_sections.push_back(section);
  const FinishedLines lines = readFinishedLines(
      piece, kTicksPerBar, [](VoiceId voice, Tick) { return voice == 0 ? 72 : -1; });
  ASSERT_EQ(lines[0].size(), 1U);
  EXPECT_EQ(lines[0].front().start, kTicksPerBar);
  EXPECT_EQ(lines[0].front().end, 2 * kTicksPerBar);
  EXPECT_EQ(lines[0].front().figure, nullptr);
  ASSERT_EQ(lines[1].size(), 1U);
  EXPECT_EQ(lines[1].front().pitch, 62);
  EXPECT_EQ(lines[1].front().figure, &piece.material.figuration_sections.front().notes[1]);
  EXPECT_TRUE(lines[2].empty());
}

// C over C goes up to F over F, a parallel octave.
TEST(LeadingToneExitsTest, PerfectMotionBesideAMovedLineIsCleared) {
  Scene scene;
  scene.voices[0] = {{12, 72}, {8, 77}};
  scene.voices[2] = {{12, 48}, {8, 53}};
  scene.figured = 2;
  scene.moved = VoiceStretch{8, 16, 1};
  EXPECT_EQ(settled(scene), (std::vector<int>{48, 50}));
}

TEST(LeadingToneExitsTest, DoubledLeadingToneBesideAMovedLineIsCleared) {
  Scene scene;
  scene.voices[1] = {{2, 62}, {4, 71}};
  scene.voices[2] = {{3, 59}};
  scene.figured = 1;
  scene.moved = VoiceStretch{0, 8, 0};
  EXPECT_EQ(settled(scene), (std::vector<int>{62, 67}));
}

// B leaps past an octave to F.
TEST(LeadingToneExitsTest, AwkwardLeapBesideAMovedLineIsCleared) {
  Scene scene;
  scene.voices[0] = {{1, 59}, {2, 77}};
  scene.moved = VoiceStretch{0, 16, 1};
  EXPECT_EQ(settled(scene), (std::vector<int>{59, 63}));
}

// D, G, B falls by a fifth and then by a sixth.
TEST(LeadingToneExitsTest, TwoLeapsOneWayBesideAMovedLineAreCleared) {
  Scene scene;
  scene.voices[1] = {{8, 74}, {4, 67}, {2, 47}};
  scene.figured = 1;
  scene.moved = VoiceStretch{8, 16, 2};
  EXPECT_EQ(settled(scene), (std::vector<int>{74, 51, 47}));
}

// F is a fourth over the bass on the beat, and the line's last tone before its rest falls from it.
TEST(LeadingToneExitsTest, DissonanceHeldToALinesEndIsResolved) {
  Scene scene;
  scene.voices[0] = {{1, 75}, {2, 77}, {1, 79}, {4, -1}, {4, 72}};
  scene.voices[1] = {{8, 60}};
  scene.voices[2] = {{12, 36}};
  scene.moved = VoiceStretch{0, 8, 1};
  EXPECT_EQ(settled(scene), (std::vector<int>{75, 77, 75, 72}));
}

// E flat leaps past an octave onto the tone struck as the moved line ends.
TEST(LeadingToneExitsTest, ToneOnTheMovedLinesEndIsCleared) {
  Scene scene;
  scene.voices[1] = {{8, 63}, {3, 47}};
  scene.figured = 1;
  scene.moved = VoiceStretch{0, 8, 2};
  EXPECT_EQ(settled(scene), (std::vector<int>{63, 56}));
}

// The figure's second tone comes after the moved line is over.
TEST(LeadingToneExitsTest, FigureSettingOutFromAMovedLineIsCleared) {
  Scene scene;
  scene.voices[2] = {{12, 45}, {4, 51}};
  scene.figured = 2;
  scene.moved = VoiceStretch{0, 8, 1};
  scene.sets_out_from_moved = true;
  EXPECT_EQ(settled(scene), (std::vector<int>{45, 48}));
}

// B down to F is a tritone, but the statement sounds with it.
TEST(LeadingToneExitsTest, FigureSettingOutFromAMovedLineStandsBesideAStatement) {
  Scene scene;
  scene.voices[2] = {{12, 47}, {1, 41}};
  scene.figured = 2;
  scene.statement = VoiceStretch{0, 16, 0};
  scene.moved = VoiceStretch{0, 8, 0};
  scene.sets_out_from_moved = true;
  EXPECT_EQ(settled(scene), (std::vector<int>{47, 41}));
}

TEST(LeadingToneExitsTest, LeadingToneBesideAStatementIsAnswered) {
  Scene scene;
  scene.voices[1] = {{6, 47}, {8, 46}};
  scene.figured = 1;
  scene.statement = VoiceStretch{0, 24, 2};
  scene.chords = {{7, ChordQuality::Dominant7}};
  EXPECT_EQ(settled(scene), (std::vector<int>{47, 48}));
}

TEST(LeadingToneExitsTest, LeadingToneAwayFromAStatementStands) {
  Scene scene;
  scene.voices[0] = {{8, 59}, {8, 58}};
  scene.chords = {{7, ChordQuality::Dominant7}};
  EXPECT_EQ(settled(scene), (std::vector<int>{59, 58}));
}

// B leaps past an octave to F.
TEST(LeadingToneExitsTest, MajorFigurationStands) {
  Scene scene;
  scene.voices[0] = {{1, 59}, {4, 77}};
  scene.moved = VoiceStretch{0, 16, 1};
  scene.is_minor = false;
  EXPECT_EQ(settled(scene), (std::vector<int>{59, 77}));
}

// The first B is not answered in the place of the second.
TEST(LeadingToneExitsTest, RepeatedLeadingToneWaitsForItsLast) {
  Scene scene;
  scene.voices[2] = {{1, 47}, {4, 47}};
  scene.figured = 2;
  scene.statement = VoiceStretch{0, 16, 0};
  scene.chords = {{7, ChordQuality::Major}};
  EXPECT_EQ(settled(scene), (std::vector<int>{47, 47}));
}

// C comes three beats after the B ends.
TEST(LeadingToneExitsTest, TonicWithinAWholeNoteAnswersTheLeadingTone) {
  Scene scene;
  scene.voices[2] = {{1, 47}, {6, 55}, {4, 48}};
  scene.figured = 2;
  scene.statement = VoiceStretch{0, 24, 0};
  scene.chords = {{7, ChordQuality::Major}};
  EXPECT_EQ(settled(scene), (std::vector<int>{47, 55, 48}));
}

// B, B flat, A: nothing answers the B.
TEST(LeadingToneExitsTest, PlainSeventhBeforeTheTonicLeavesTheLeadingToneUnanswered) {
  Scene scene;
  scene.voices[0] = {{2, 59}, {2, 58}, {8, 69}};
  scene.statement = VoiceStretch{0, 24, 2};
  scene.chords = {{7, ChordQuality::Dominant7}};
  EXPECT_EQ(settled(scene), (std::vector<int>{59, 60, 69}));
}

// B flat parts the two Bs, so the first is answered by itself.
TEST(LeadingToneExitsTest, PlainSeventhEndsTheWaitForTheNextLeadingTone) {
  Scene scene;
  scene.voices[1] = {{6, 47}, {8, 46}, {4, 47}};
  scene.figured = 1;
  scene.statement = VoiceStretch{0, 24, 2};
  scene.chords = {{7, ChordQuality::Dominant7}};
  EXPECT_EQ(settled(scene), (std::vector<int>{47, 48, 47}));
}

// C alone would leap a tritone from the D.
TEST(LeadingToneExitsTest, OneOtherToneMayMoveWithTheTonic) {
  Scene scene;
  scene.voices[1] = {{2, 59}, {2, 50}, {2, 56}};
  scene.figured = 1;
  scene.statement = VoiceStretch{0, 8, 2};
  scene.chords = {{7, ChordQuality::Major}};
  EXPECT_EQ(settled(scene), (std::vector<int>{59, 55, 60}));
}

// C answers the first B, and G stands for the second, which would wait in its turn.
TEST(LeadingToneExitsTest, ToneAfterTheTonicMayMoveWithIt) {
  Scene scene;
  scene.voices[1] = {{2, 59}, {2, 53}, {2, 47}};
  scene.figured = 1;
  scene.statement = VoiceStretch{0, 24, 0};
  scene.chords = {{7, ChordQuality::Major}};
  EXPECT_EQ(settled(scene), (std::vector<int>{59, 60, 55}));
}

// C answers the B, and the A after it would lie more than an octave below.
TEST(LeadingToneExitsTest, ToneAfterAnAnswerIsCleared) {
  Scene scene;
  scene.voices[2] = {{1, 59}, {2, 44}, {4, 45}};
  scene.figured = 2;
  scene.statement = VoiceStretch{0, 16, 1};
  scene.chords = {{7, ChordQuality::Major}};
  EXPECT_EQ(settled(scene), (std::vector<int>{59, 60, 53}));
}

// E flat leaps past an octave onto a B struck with the suspension.
TEST(LeadingToneExitsTest, ToneSoundingWithASuspensionStands) {
  Scene scene;
  scene.voices[1] = {{8, 63}, {8, 47}};
  scene.figured = 1;
  scene.moved = VoiceStretch{0, 16, 0};
  scene.suspension = 8;
  EXPECT_EQ(settled(scene), (std::vector<int>{63, 47}));
}

// G under the held C would be a fourth on the beat.
TEST(LeadingToneExitsTest, CurePutsNoNewDissonanceOnABeat) {
  Scene scene;
  scene.voices[0] = {{9, 60}, {3, 58}};
  scene.voices[2] = {{8, 47}, {4, 53}};
  scene.figured = 2;
  scene.moved = VoiceStretch{8, 16, 0};
  scene.chords = {{0, ChordQuality::Minor}, {7, ChordQuality::Dominant7}};
  EXPECT_EQ(settled(scene), (std::vector<int>{46, 53}));
}

// The G held into the third beat is a fourth over D; C would be a seventh.
TEST(LeadingToneExitsTest, CurePutsNoClashOnABeatForAFourth) {
  Scene scene;
  scene.voices[0] = {{2, 69}, {1, 77}, {3, 79}};
  scene.voices[1] = {{4, 60}, {2, 60}};
  scene.voices[2] = {{6, 50}};
  scene.moved = VoiceStretch{0, 12, 1};
  scene.chords = {{7, ChordQuality::Dominant7}};
  EXPECT_EQ(settled(scene), (std::vector<int>{69, 77, 79}));
}

// G under the held C is a fourth, which counts beside the seconds of that beat.
TEST(LeadingToneExitsTest, FourthOnABeatCountsAmongItsDissonances) {
  Scene scene;
  scene.voices[0] = {{9, 60}, {3, 58}};
  scene.voices[2] = {{8, 47}, {4, 53}};
  scene.figured = 2;
  scene.moved = VoiceStretch{8, 16, 0};
  scene.chords = {{0, ChordQuality::Minor}, {7, ChordQuality::Dominant7}};
  EXPECT_EQ(settled(scene), (std::vector<int>{46, 53}));
}

// C over the D would be a seventh.
TEST(LeadingToneExitsTest, CureAddsNoDissonance) {
  Scene scene;
  scene.voices[1] = {{1, 59}, {2, 53}};
  scene.voices[2] = {{12, 50}};
  scene.figured = 1;
  scene.moved = VoiceStretch{0, 8, 0};
  EXPECT_EQ(settled(scene), (std::vector<int>{59, 62}));
}

// Against the A, B was a major second; B flat would be a minor one.
TEST(LeadingToneExitsTest, CureAddsNoHarsherDissonance) {
  Scene scene;
  scene.voices[0] = {{8, 65}, {4, 59}};
  scene.voices[2] = {{12, 57}};
  scene.moved = VoiceStretch{8, 16, 1};
  EXPECT_EQ(settled(scene), (std::vector<int>{65, 60}));
}

// D over the A would be a fourth.
TEST(LeadingToneExitsTest, CureAddsNoFourthOverTheLowestVoice) {
  Scene scene;
  scene.voices[0] = {{4, 69}, {2, 59}};
  scene.voices[1] = {{16, 57}};
  scene.moved = VoiceStretch{0, 16, 1};
  EXPECT_EQ(settled(scene), (std::vector<int>{69, 65}));
}

// A cure may not be paid for with a doubled leading tone, which the shipped requests are not known
// to reach. The bass's F, a leap of a seventh, would become the D of E flat major under a held D.
TEST(LeadingToneExitsTest, CureDoublesNoLeadingTone) {
  Scene scene;
  scene.in_relative_major = true;
  scene.voices[0] = {{16, 74}};
  scene.voices[2] = {{1, 43}, {2, 53}, {8, 43}};
  scene.figured = 2;
  scene.moved = VoiceStretch{0, 16, 0};
  EXPECT_EQ(settled(scene), (std::vector<int>{43, 46, 43}));
}

// A cure may not be paid for with a dissonance left open before a rest, which the shipped requests
// are not known to reach. For the A flat, a tritone over the D, G would be a ninth over the bass.
TEST(LeadingToneExitsTest, CureLeavesNoDissonanceOpenBeforeARest) {
  Scene scene;
  scene.voices[0] = {{2, 68}, {4, 62}, {4, -1}, {2, 79}};
  scene.voices[1] = {{16, 55}};
  scene.voices[2] = {{16, 41}};
  scene.moved = VoiceStretch{0, 16, 1};
  EXPECT_EQ(settled(scene), (std::vector<int>{65, 62, 79}));
}

// D is no tone of the C minor chord.
TEST(LeadingToneExitsTest, CureKeepsAToneOfTheChordOnABeat) {
  Scene scene;
  scene.voices[1] = {{12, 45}, {4, 51}};
  scene.figured = 1;
  scene.moved = VoiceStretch{8, 16, 2};
  EXPECT_EQ(settled(scene), (std::vector<int>{45, 48}));
}

// C is no tone of the E flat chord the second bar opens on.
TEST(LeadingToneExitsTest, AnswerLeavesTheBarOpenOnItsChord) {
  Scene scene;
  scene.voices[1] = {{8, 59}, {4, 58}, {2, 74}};
  scene.figured = 1;
  scene.statement = VoiceStretch{0, 24, 2};
  scene.chords = {{7, ChordQuality::Dominant7}, {3, ChordQuality::Major}};
  EXPECT_EQ(settled(scene), (std::vector<int>{59, 55, 60}));
}

// B flat would contradict the dominant's B.
TEST(LeadingToneExitsTest, CurePutsNoPlainSeventhOverTheDominant) {
  Scene scene;
  scene.voices[2] = {{1, 41}, {1, 47}};
  scene.figured = 2;
  scene.moved = VoiceStretch{0, 16, 0};
  scene.chords = {{7, ChordQuality::Dominant7}};
  EXPECT_EQ(settled(scene), (std::vector<int>{41, 48}));
}

// B flat would follow the B the other voice has just sounded.
TEST(LeadingToneExitsTest, CureFormsNoCrossRelation) {
  Scene scene;
  scene.voices[1] = {{12, 71}};
  scene.voices[2] = {{12, 41}, {2, 47}};
  scene.figured = 2;
  scene.moved = VoiceStretch{0, 16, 1};
  EXPECT_EQ(settled(scene), (std::vector<int>{41, 48}));
}

// C under the upper voice's fall to C would close an octave from both sides.
TEST(LeadingToneExitsTest, CureClosesNoBattuta) {
  Scene scene;
  scene.voices[1] = {{8, 69}, {1, 60}};
  scene.voices[2] = {{8, 47}, {8, 41}};
  scene.figured = 2;
  scene.moved = VoiceStretch{8, 16, 0};
  EXPECT_EQ(settled(scene), (std::vector<int>{47, 51}));
}

// C under the upper voice's rise to C would be a hidden octave, so the B stands.
TEST(LeadingToneExitsTest, AnswerHidesNoPerfect) {
  Scene scene;
  scene.voices[0] = {{6, 59}, {4, 41}};
  scene.voices[1] = {{6, 65}, {4, 72}};
  scene.statement = VoiceStretch{0, 8, 2};
  scene.chords = {{7, ChordQuality::Major}};
  EXPECT_EQ(settled(scene), (std::vector<int>{59, 41}));
}

// C would rise with the upper voice's B to C, an octave under it, so the B stands.
TEST(LeadingToneExitsTest, CureOpensNoParallelPerfect) {
  Scene scene;
  scene.voices[0] = {{4, 71}, {8, 72}};
  scene.voices[1] = {{4, 47}, {6, 45}};
  scene.figured = 1;
  scene.statement = VoiceStretch{0, 24, 2};
  scene.chords = {{7, ChordQuality::Dominant7}};
  EXPECT_EQ(settled(scene), (std::vector<int>{47, 45}));
}

TEST(LeadingToneExitsTest, AnswerOpensNoAwkwardLeap) {
  Scene scene;
  scene.voices[1] = {{6, 59}, {3, 47}, {4, 56}};
  scene.figured = 1;
  scene.statement = VoiceStretch{0, 24, 0};
  scene.chords = {{7, ChordQuality::Major}};
  EXPECT_EQ(settled(scene), (std::vector<int>{59, 55, 60}));
}

TEST(LeadingToneExitsTest, CureLeapsNoFurtherThanAMinorSixth) {
  Scene scene;
  scene.voices[1] = {{8, 74}, {2, 67}, {4, 60}};
  scene.figured = 1;
  scene.moved = VoiceStretch{8, 16, 2};
  EXPECT_EQ(settled(scene), (std::vector<int>{70, 67, 60}));
}

// B down to A flat is an augmented second.
TEST(LeadingToneExitsTest, CureOpensNoAugmentedSecond) {
  Scene scene;
  scene.voices[0] = {{4, 71}, {2, 65}};
  scene.moved = VoiceStretch{0, 8, 2};
  scene.chords = {{5, ChordQuality::Minor}};
  EXPECT_EQ(settled(scene), (std::vector<int>{71, 72}));
}

// A to A flat is one letter in two inflections.
TEST(LeadingToneExitsTest, CureInflectsNoLetterByStep) {
  Scene scene;
  scene.voices[2] = {{2, 45}, {1, 39}};
  scene.figured = 2;
  scene.moved = VoiceStretch{0, 8, 0};
  scene.chords = {{8, ChordQuality::Major}};
  EXPECT_EQ(settled(scene), (std::vector<int>{45, 48}));
}

// G for the B would be struck twice.
TEST(LeadingToneExitsTest, CureRepeatsNoTone) {
  Scene scene;
  scene.voices[1] = {{8, 62}, {1, 47}, {1, 55}};
  scene.figured = 1;
  scene.moved = VoiceStretch{8, 16, 0};
  EXPECT_EQ(settled(scene), (std::vector<int>{62, 58, 55}));
}

TEST(LeadingToneExitsTest, CureOpensNoTwoWideLeapsInTouch) {
  Scene scene;
  scene.voices[1] = {{8, 50}, {1, 57}, {4, 51}};
  scene.figured = 1;
  scene.moved = VoiceStretch{8, 24, 0};
  EXPECT_EQ(settled(scene), (std::vector<int>{50, 57, 53}));
}

TEST(LeadingToneExitsTest, CureOpensNoTwoLeapsOneWay) {
  Scene scene;
  scene.voices[0] = {{8, 72}, {4, 41}, {4, 55}};
  scene.moved = VoiceStretch{8, 16, 1};
  EXPECT_EQ(settled(scene), (std::vector<int>{72, 68, 63}));
}

// B flat for the last B would leave the first one unanswered.
TEST(LeadingToneExitsTest, CureLeavesNoLeadingToneUnanswered) {
  Scene scene;
  scene.voices[2] = {{6, 47}, {2, 41}, {4, 47}};
  scene.figured = 2;
  scene.moved = VoiceStretch{8, 24, 0};
  scene.chords = {{7, ChordQuality::Dominant7}};
  EXPECT_EQ(settled(scene), (std::vector<int>{47, 41, 48}));
}

// F sharp is nearer the F than E flat is, but not of the key.
TEST(LeadingToneExitsTest, CureKeepsToTheKey) {
  Scene scene;
  scene.voices[0] = {{1, 59}, {4, 77}};
  scene.moved = VoiceStretch{0, 16, 1};
  EXPECT_EQ(settled(scene), (std::vector<int>{59, 63}));
}

TEST(LeadingToneExitsTest, CureLeapsLeastPastAFifth) {
  Scene scene;
  scene.voices[1] = {{8, 65}, {4, 47}};
  scene.figured = 1;
  scene.moved = VoiceStretch{8, 24, 0};
  EXPECT_EQ(settled(scene), (std::vector<int>{65, 58}));
}

// B flat is a semitone from the B.
TEST(LeadingToneExitsTest, CureMovesTheToneLeast) {
  Scene scene;
  scene.voices[2] = {{2, 41}, {4, 47}};
  scene.figured = 2;
  scene.moved = VoiceStretch{0, 16, 1};
  EXPECT_EQ(settled(scene), (std::vector<int>{41, 46}));
}

// Below the A flat only a second F serves for the B.
TEST(LeadingToneExitsTest, BassMayStrikeItsToneAgain) {
  Scene scene;
  scene.voices[1] = {{8, 56}};
  scene.voices[2] = {{6, 47}, {8, 41}};
  scene.figured = 2;
  scene.moved = VoiceStretch{0, 16, 1};
  scene.highest = 48;
  scene.chords = {{7, ChordQuality::Dominant7}};
  EXPECT_EQ(settled(scene), (std::vector<int>{41, 41}));
}

// The bass's B doubles the leading tone over it and closes an octave with it from both sides. Its D
// ends both, for a hidden octave with the middle voice.
TEST(LeadingToneExitsTest, BassMayCloseAHiddenPerfectWhereTwoFaultsEnd) {
  Scene scene;
  scene.voices[0] = {{2, 77}, {2, 71}, {2, 72}, {1, 67}, {1, 74}, {2, 71}, {2, 72}};
  scene.voices[1] = {{2, 58}, {2, 56}, {2, 55}, {2, 58}, {2, 50}, {2, 51}};
  scene.voices[2] = {{2, 38}, {6, 39}, {2, 47}, {2, 43}};
  scene.figured = 2;
  scene.moved = VoiceStretch{0, 12, 0};
  scene.chords = {{7, ChordQuality::Major}, {7, ChordQuality::Major}};
  EXPECT_EQ(settled(scene), (std::vector<int>{38, 39, 38, 43}));
}

// E flat between B and C fits no chord with them; G does.
TEST(LeadingToneExitsTest, SoundOfNoChordOnABeatBesideAMovedLineIsCleared) {
  Scene scene;
  scene.voices[0] = {{8, 72}};
  scene.voices[1] = {{4, 62}, {4, 63}, {4, 62}};
  scene.voices[2] = {{12, 47}};
  scene.figured = 1;
  scene.moved = VoiceStretch{0, 8, 2};
  scene.chords = {{7, ChordQuality::Dominant7}};
  EXPECT_EQ(settled(scene), (std::vector<int>{62, 67, 62}));
}

// G for the leading tone would fit no chord with B and B flat.
TEST(LeadingToneExitsTest, CureOpensNoSoundOfNoChordOnABeat) {
  Scene scene;
  scene.voices[0] = {{2, 72}, {10, 83}};
  scene.voices[1] = {{12, 59}};
  scene.voices[2] = {{12, 46}};
  scene.moved = VoiceStretch{0, 12, 1};
  scene.chords = {{7, ChordQuality::Major}};
  EXPECT_EQ(settled(scene), (std::vector<int>{79, 83}));
}

// D would strike a ninth over C where A flat keeps the tritone with the middle voice.
TEST(LeadingToneExitsTest, CureStrikesNoSeventhOnABeatWhereAnotherToneServes) {
  Scene scene;
  scene.voices[0] = {{4, 80}, {4, 67}, {2, 69}};
  scene.voices[1] = {{10, 62}};
  scene.voices[2] = {{10, 48}};
  scene.moved = VoiceStretch{0, 12, 1};
  scene.chords = {{7, ChordQuality::Dominant7}, {7, ChordQuality::Dominant7}};
  EXPECT_EQ(settled(scene), (std::vector<int>{68, 67, 69}));
}

// F strikes a second with E flat, for the tritone B makes with the bass and its leap to A.
TEST(LeadingToneExitsTest, TritoneOnABeatMayBecomeASecondWhereNothingElseServes) {
  Scene scene;
  scene.voices[0] = {{2, 83}, {3, 69}, {2, 67}};
  scene.voices[1] = {{4, 63}, {3, 62}};
  scene.voices[2] = {{7, 41}};
  scene.moved = VoiceStretch{0, 12, 1};
  scene.chords = {{7, ChordQuality::Dominant7}, {7, ChordQuality::Dominant7}};
  EXPECT_EQ(settled(scene), (std::vector<int>{65, 69, 67}));
}

TEST(LeadingToneExitsTest, BassMayLeapAnOctave) {
  Scene scene;
  scene.voices[2] = {{3, 47}, {2, 55}, {4, 63}};
  scene.figured = 2;
  scene.moved = VoiceStretch{0, 16, 0};
  EXPECT_EQ(settled(scene), (std::vector<int>{47, 51, 63}));
}

// C for the B leaps a sixth down and then a fifth.
TEST(LeadingToneExitsTest, BassMayLeapWideTwice) {
  Scene scene;
  scene.voices[2] = {{2, 57}, {2, 47}, {2, 41}};
  scene.figured = 2;
  scene.moved = VoiceStretch{0, 16, 1};
  EXPECT_EQ(settled(scene), (std::vector<int>{57, 48, 41}));
}

TEST(LeadingToneExitsTest, ToneBeforeMayMoveInItsPlace) {
  Scene scene;
  scene.voices[1] = {{8, 75}, {4, 59}};
  scene.figured = 1;
  scene.moved = VoiceStretch{0, 16, 2};
  scene.suspension = 12;
  EXPECT_EQ(settled(scene), (std::vector<int>{63, 59}));
}

TEST(LeadingToneExitsTest, ToneBeforeMayMoveWithIt) {
  Scene scene;
  scene.voices[0] = {{6, 52}, {6, 57}, {4, 71}, {4, 71}};
  scene.moved = VoiceStretch{0, 16, 2};
  EXPECT_EQ(settled(scene), (std::vector<int>{52, 60, 63, 71}));
}

TEST(LeadingToneExitsTest, ToneAfterMayMoveWithIt) {
  Scene scene;
  scene.voices[0] = {{16, 45}, {2, 59}, {4, 59}};
  scene.moved = VoiceStretch{0, 16, 1};
  scene.suspension = 10;
  EXPECT_EQ(settled(scene), (std::vector<int>{45, 48, 55}));
}

TEST(LeadingToneExitsTest, TwoTonesBeforeMayMoveInItsPlace) {
  Scene scene;
  scene.voices[0] = {{4, 58}, {4, 59}, {8, 77}};
  scene.moved = VoiceStretch{8, 24, 1};
  scene.suspension = 10;
  EXPECT_EQ(settled(scene), (std::vector<int>{67, 70, 77}));
}

TEST(LeadingToneExitsTest, TonesOnBothSidesMayMoveWithIt) {
  Scene scene;
  scene.voices[0] = {{4, 47}, {2, 52}, {2, 57}, {8, 65}};
  scene.voices[2] = {{12, 56}};
  scene.moved = VoiceStretch{0, 16, 2};
  scene.chords = {{7, ChordQuality::Major}};
  EXPECT_EQ(settled(scene), (std::vector<int>{50, 53, 56, 63}));
}

TEST(LeadingToneExitsTest, TwoTonesAfterMayMoveWithIt) {
  Scene scene;
  scene.voices[0] = {{3, 65}, {1, 71}, {1, 79}, {2, 83}, {8, 70}};
  scene.moved = VoiceStretch{0, 16, 1};
  scene.suspension = 0;
  EXPECT_EQ(settled(scene), (std::vector<int>{65, 70, 75, 77, 70}));
}

TEST(LeadingToneExitsTest, TwoTonesBeforeMayMoveWithIt) {
  Scene scene;
  scene.voices[0] = {{2, 67}, {2, 59}, {2, 59}};
  scene.voices[1] = {{8, 50}};
  scene.voices[2] = {{8, 59}};
  scene.moved = VoiceStretch{0, 16, 1};
  EXPECT_EQ(settled(scene), (std::vector<int>{43, 38, 43}));
}

TEST(LeadingToneExitsTest, ThreeTonesBeforeMayMoveInItsPlace) {
  Scene scene;
  scene.voices[0] = {{16, 80}};
  scene.voices[1] = {{8, 45}, {2, 47}, {2, 47}, {4, 53}};
  scene.figured = 1;
  scene.moved = VoiceStretch{0, 16, 2};
  scene.chords = {{0, ChordQuality::Minor}, {7, ChordQuality::Dominant7}};
  EXPECT_EQ(settled(scene), (std::vector<int>{48, 48, 50, 53}));
}
}  // namespace
}  // namespace bach::composer
