#include "composer/texture_helpers.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "composer/bar_material.h"
#include "composer/figuration.h"
#include "composer/harmonic_plan.h"
#include "composer/leading_tone_exits.h"
#include "composer/material.h"
#include "composer/subject_catalog.h"
#include "core/basic_types.h"
#include "core/pitch_utils.h"

namespace bach::composer {
namespace {

// Consonant interval-class set the form builders share: unison/octave, m3/M3,
// P4, P5, m6/M6 -> {0,3,4,5,7,8,9}; dissonant complement {1,2,6,10,11}.
TEST(TextureHelpersTest, IsConsonantIcTruthTable) {
  const bool expected[12] = {
      true,   // 0  unison/octave
      false,  // 1  m2
      false,  // 2  M2
      true,   // 3  m3
      true,   // 4  M3
      true,   // 5  P4
      false,  // 6  TT
      true,   // 7  P5
      true,   // 8  m6
      true,   // 9  M6
      false,  // 10 m7
      false,  // 11 M7
  };
  for (int ic = 0; ic < 12; ++ic) {
    EXPECT_EQ(isConsonantIc(ic), expected[ic]) << "interval class " << ic;
  }
}

TEST(TextureHelpersTest, IsConsonantIcFoldsLargeAndNegativeIntervals) {
  // The classification is closed under the x -> 12-x complement, so an interval
  // and its negation (or any octave displacement) classify identically.
  for (int ic = 0; ic < 12; ++ic) {
    EXPECT_EQ(isConsonantIc(ic), isConsonantIc(-ic)) << "interval class " << ic;
    EXPECT_EQ(isConsonantIc(ic), isConsonantIc(ic + 12)) << "interval class " << ic;
    EXPECT_EQ(isConsonantIc(ic), isConsonantIc(ic - 24)) << "interval class " << ic;
  }
}

TEST(TextureHelpersTest, OctaveFitUsesTheActualRealAnswerTransposition) {
  const std::array<std::uint8_t, 16> subject = {
      70, 72, 74, 75, 77, 79, 81, 82, 81, 79, 77, 75, 74, 72, 70, 72,
  };
  constexpr std::array<int, 3> band_lo = {70, 53, 33};
  constexpr std::array<int, 3> band_hi = {88, 71, 52};

  const int answer_offset = octaveOffsetForBand(subject, -5, /*voice=*/1, band_lo, band_hi);
  EXPECT_EQ(answer_offset, -12);
  for (std::uint8_t pitch : subject) {
    const int realized = static_cast<int>(pitch) - 5 + answer_offset;
    EXPECT_GE(realized, band_lo[1]);
    EXPECT_LE(realized, band_hi[1]);
  }
}

TEST(TextureHelpersTest, LineNoOctaveFitsTakesTheNearerOctaveBelowTheVoiceAbove) {
  constexpr std::array<int, 3> band_lo = {67, 51, 33};
  constexpr std::array<int, 3> band_hi = {84, 66, 50};
  const auto offset_of = [&](std::uint8_t low, std::uint8_t high, int voice) {
    std::array<std::uint8_t, 16> line{};
    line.fill(low);
    line[7] = high;
    return nearestOctaveOffsetForBand(line, voice, band_lo, band_hi);
  };
  // One semitone over the bass ceiling beats six under its floor.
  EXPECT_EQ(offset_of(39, 51, 2), 0);
  EXPECT_EQ(offset_of(27, 39, 2), 12);
  // As far out either way: the lower octave stays.
  EXPECT_EQ(offset_of(44, 51, 2), -12);
  // Nearer above, but past the floor of the voice above.
  EXPECT_EQ(offset_of(39, 52, 2), -12);
  EXPECT_EQ(offset_of(58, 69, 1), -12);
  // The top voice never passes its ceiling.
  EXPECT_EQ(offset_of(72, 85, 0), -12);
  EXPECT_EQ(offset_of(38, 50, 2), 0) << "it fits";
  EXPECT_EQ(offset_of(33, 35, 2), 0) << "it fits, and would an octave higher";
}

TEST(TextureHelpersTest, SectionalBandsFitEveryQualifiedSubjectAndRealAnswer) {
  constexpr std::array<int, 3> band_lo = {70, 53, 33};
  constexpr std::array<int, 3> band_hi = {88, 71, 52};
  const auto assert_fits = [&](const std::array<std::uint8_t, 16>& subject, int base_semis,
                               int voice) {
    const int offset = octaveOffsetForBand(subject, base_semis, voice, band_lo, band_hi);
    for (std::uint8_t pitch : subject) {
      const int realized = static_cast<int>(pitch) + base_semis + offset;
      EXPECT_GE(realized, band_lo[static_cast<std::size_t>(voice)]);
      EXPECT_LE(realized, band_hi[static_cast<std::size_t>(voice)]);
    }
  };
  for (const auto& subject : tables::kSubjectCatalogMajor) {
    assert_fits(subject, /*base_semis=*/0, /*voice=*/0);
    assert_fits(subject, /*base_semis=*/-5, /*voice=*/1);
    assert_fits(subject, /*base_semis=*/0, /*voice=*/2);
  }
  for (const auto& subject : tables::kSubjectCatalogMinor) {
    assert_fits(subject, /*base_semis=*/0, /*voice=*/0);
    assert_fits(subject, /*base_semis=*/-5, /*voice=*/1);
    assert_fits(subject, /*base_semis=*/0, /*voice=*/2);
  }
}

TEST(TextureHelpersTest, TonalAnswerAndRepeatingHarmonyAreSharedFormPrimitives) {
  const std::array<std::uint8_t, 16> tonic_to_dominant = {
      60, 62, 67, 69, 67, 65, 64, 62, 60, 62, 64, 65, 67, 69, 71, 72,
  };
  const std::array<std::uint8_t, 16> mediant_subject = {
      64, 65, 67, 69, 67, 65, 64, 62, 60, 62, 64, 65, 67, 69, 71, 72,
  };
  EXPECT_TRUE(shouldUseTonalAnswer(tonic_to_dominant, /*tonic_pc=*/0));
  EXPECT_FALSE(shouldUseTonalAnswer(mediant_subject, /*tonic_pc=*/0));

  const auto major = buildRepeatingChordPlan(/*total_bars=*/5, detail::Mode::Major,
                                             /*harmony_index=*/1);
  ASSERT_EQ(major.size(), 5u);
  EXPECT_EQ(major[0].root_pc, 0u);
  EXPECT_TRUE(major[1].minor);
  EXPECT_EQ(major[1].root_pc, 9u);
  EXPECT_EQ(major[4].root_pc, 0u) << "the next four-bar block selects the next catalog row";

  const auto minor = buildRepeatingChordPlan(/*total_bars=*/4, detail::Mode::Minor,
                                             /*harmony_index=*/0);
  ASSERT_EQ(minor.size(), 4u);
  EXPECT_TRUE(minor[0].minor);
  EXPECT_TRUE(minor[1].minor);
  EXPECT_FALSE(minor[2].minor) << "minor mode retains its harmonic dominant";
  EXPECT_EQ(minor[2].root_pc, 7u);
}

TEST(TextureHelpersTest, SharedCountersubjectUsesScoredAnchorsAndPassTwoRhythm) {
  const std::vector<MaterialNote> source = {
      {0, kTicksPerBeat, 67},
      {kTicksPerBeat, kTicksPerBeat, 69},
      {2 * kTicksPerBeat, kTicksPerBeat, 71},
      {3 * kTicksPerBeat, kTicksPerBeat, 72},
  };
  std::vector<MaterialNote> countersubject;
  ThemeToneRegistry registry;
  appendScoredCountersubject(source, /*voice=*/0, /*start=*/0,
                             /*end=*/4 * kTicksPerBeat, /*band_lo=*/60,
                             /*band_hi=*/84, detail::Mode::Major, countersubject, registry,
                             /*harmony=*/nullptr);

  ASSERT_GT(countersubject.size(), source.size())
      << "pass-two realization merely copied the source rhythm";
  Tick total_duration = 0;
  for (const MaterialNote& note : countersubject) {
    total_duration += note.duration;
    EXPECT_GE(note.pitch, 60);
    EXPECT_LE(note.pitch, 84);
  }
  EXPECT_EQ(total_duration, 4 * kTicksPerBeat);
  for (const MaterialNote& note : source) {
    const int counter_pitch = registry.soundingPitchInVoice(0, note.start_tick);
    ASSERT_GE(counter_pitch, 0);
    EXPECT_TRUE(isConsonantPair(counter_pitch, note.pitch));
  }
}

// The line stops with its source a beat before the bar line, and what follows it sets out from
// there.
TEST(TextureHelpersTest, MovedCountersubjectReachesToTheEndOfItsPassage) {
  const std::vector<MaterialNote> source = {
      {0, kTicksPerBeat, 56},
      {kTicksPerBeat, kTicksPerBeat, 55},
      {2 * kTicksPerBeat, kTicksPerBeat, 58},
  };
  HarmonicPlan plan;
  ChordEvent dominant;
  dominant.root_pc = 7;
  dominant.quality = ChordQuality::Dominant7;
  plan.chords.push_back(dominant);
  plan.is_minor = true;
  std::vector<MaterialNote> countersubject;
  ThemeToneRegistry registry;
  for (const MaterialNote& note : source)
    registry.record(note.start_tick, /*voice=*/1, note.pitch, note.duration);
  LeadingToneExits exits;
  appendScoredCountersubject(source, /*voice=*/0, /*start=*/0, /*end=*/kTicksPerBar,
                             /*band_lo=*/62, /*band_hi=*/79, detail::Mode::Minor, countersubject,
                             registry, &plan, /*avoid_battuta=*/true, /*source_is_lowest=*/true,
                             &exits);
  EXPECT_EQ(countersubject.back().start_tick + countersubject.back().duration, 3 * kTicksPerBeat);
  ASSERT_EQ(exits.moved.size(), 1U);
  EXPECT_EQ(exits.moved.front().voice, 0);
  EXPECT_EQ(exits.moved.front().start, 0U);
  EXPECT_EQ(exits.moved.front().end, kTicksPerBar);
}

TEST(TextureHelpersTest, CompactCadentialLandingInTripleMeterResolvesOnSecondBeat) {
  constexpr Tick kThreeFourBar = 3 * kTicksPerBeat;
  std::vector<MaterialNote> line = {
      MaterialNote{0, kTicksPerBeat, 60},
      MaterialNote{kThreeFourBar, kTicksPerBeat, 62},
  };
  appendCompactCadentialLanding(line, kThreeFourBar, kThreeFourBar, /*prefinal=*/67,
                                /*final_pitch=*/60, /*ts_numerator=*/3);

  ASSERT_EQ(line.size(), 3u);
  EXPECT_EQ(line[0].start_tick, 0);
  EXPECT_EQ(line[1].start_tick, kThreeFourBar);
  EXPECT_EQ(line[1].duration, kTicksPerBeat);
  EXPECT_EQ(line[1].pitch, 67);
  EXPECT_EQ(line[2].start_tick, kThreeFourBar + kTicksPerBeat);
  EXPECT_EQ(line[2].duration, 2 * kTicksPerBeat);
  EXPECT_EQ(line[2].pitch, 60);
}

TEST(TextureHelpersTest, CadentialLandingInTripleMeterUsesOnlyFirstBeatForApproach) {
  constexpr Tick kThreeFourBar = 3 * kTicksPerBeat;
  std::vector<MaterialNote> line;
  appendCadentialLanding(line, /*penult_bar_start=*/0, kThreeFourBar, /*prefinal=*/71,
                         /*final_pitch=*/72, detail::Mode::Major, /*band_lo=*/60,
                         /*downbeat_chord=*/nullptr, /*prefer_descending=*/false,
                         /*lift_ceiling=*/0, /*ts_numerator=*/3);

  ASSERT_EQ(line.size(), 4u);
  EXPECT_EQ(line[0].start_tick, 0);
  EXPECT_EQ(line[1].start_tick, duration::kEighthNote);
  EXPECT_EQ(line[2].start_tick, kTicksPerBeat);
  EXPECT_EQ(line[2].duration, 2 * kTicksPerBeat);
  EXPECT_EQ(line[3].start_tick, kThreeFourBar);
}

TEST(TextureHelpersTest, ScaleDownWalksDiatonicDegrees) {
  // C major descent from C5: C-B-A-G-F-E-D-C, one degree per step.
  const int expected_major[] = {72, 71, 69, 67, 65, 64, 62, 60};
  for (int i = 0; i + 1 < 8; ++i) {
    EXPECT_EQ(detail::scaleDown(expected_major[i], 1, detail::Mode::Major), expected_major[i + 1]);
  }
  // Multi-step walk matches repeated single steps.
  EXPECT_EQ(detail::scaleDown(72, 7, detail::Mode::Major), 60);
  // C natural-minor descent from C5: C-Bb-Ab-G-F-Eb-D-C.
  const int expected_minor[] = {72, 70, 68, 67, 65, 63, 62, 60};
  for (int i = 0; i + 1 < 8; ++i) {
    EXPECT_EQ(detail::scaleDown(expected_minor[i], 1, detail::Mode::Minor), expected_minor[i + 1]);
  }
}

TEST(TextureHelpersTest, MelodicScaleStepRaisesLeadingToneOnlyOverMinorDominant) {
  const detail::ChordSpec tonic{0, true};
  const detail::ChordSpec dominant{7, false};
  // In C minor, natural minor remains in force away from V.
  EXPECT_EQ(detail::melodicScaleStep(68, 1, detail::Mode::Minor, &tonic), 70);
  // Over V, the same upper tetrachord uses A natural then B natural, in both
  // directions, and a step always reaches the next letter: A-flat rises to B,
  // never to A natural, and B falls to A, never to B-flat.
  EXPECT_EQ(detail::melodicScaleStep(67, 1, detail::Mode::Minor, &dominant), 69);
  EXPECT_EQ(detail::melodicScaleStep(69, 1, detail::Mode::Minor, &dominant), 71);
  EXPECT_EQ(detail::melodicScaleStep(68, 1, detail::Mode::Minor, &dominant), 71);
  EXPECT_EQ(detail::melodicScaleStep(71, -1, detail::Mode::Minor, &dominant), 69);
}

TEST(TextureHelpersTest, ScaleDownIsNotNegatedScaleUp) {
  // The diatonic sets are not symmetric under pitch-class negation, so the
  // -scaleUp(-midi) trick walks a different (chromatic-producing) set. F5 down
  // one C-major degree is E5; the negation trick lands D#5.
  EXPECT_EQ(detail::scaleDown(77, 1, detail::Mode::Major), 76);
  EXPECT_EQ(-detail::scaleUp(-77, 1, detail::Mode::Major), 75);
}

TEST(TextureHelpersTest, ScaleDownInvertsScaleUp) {
  // Down-then-up returns to the start from any in-scale pitch.
  for (int midi = 48; midi <= 84; ++midi) {
    for (detail::Mode mode : {detail::Mode::Major, detail::Mode::Minor}) {
      if (!detail::inScale(midi, mode)) {
        continue;
      }
      EXPECT_EQ(detail::scaleUp(detail::scaleDown(midi, 1, mode), 1, mode), midi)
          << "midi " << midi << " mode " << static_cast<int>(mode);
    }
  }
}

TEST(TextureHelpersTest, IsConsonantPairMatchesIc) {
  // A perfect fifth (7 semitones) is consonant; a tritone (6) is not. The pair
  // form is order-independent.
  EXPECT_TRUE(isConsonantPair(60, 67));   // P5
  EXPECT_TRUE(isConsonantPair(67, 60));   // P5, swapped
  EXPECT_TRUE(isConsonantPair(60, 64));   // M3
  EXPECT_FALSE(isConsonantPair(60, 66));  // TT
  EXPECT_FALSE(isConsonantPair(60, 61));  // m2
  EXPECT_TRUE(isConsonantPair(60, 60));   // unison
}

TEST(TextureHelpersTest, FormsPerfectParallelDetectsParallelFifth) {
  // Both voices rise a step into a fifth, from a fifth -> parallel fifths.
  // line: 60 -> 62, other: 67 -> 69 (a fifth above at both onsets).
  EXPECT_TRUE(formsPerfectParallel(/*line_prev=*/60, /*cand=*/62, /*other_prev=*/67,
                                   /*other_curr=*/69));
}

TEST(TextureHelpersTest, FormsPerfectParallelDetectsParallelOctave) {
  // Both voices rise a step into an octave, from an octave -> parallel octaves.
  EXPECT_TRUE(formsPerfectParallel(/*line_prev=*/60, /*cand=*/62, /*other_prev=*/72,
                                   /*other_curr=*/74));
}

TEST(TextureHelpersTest, FormsPerfectParallelAllowsContraryMotion) {
  // Contrary motion into a fifth is always allowed.
  EXPECT_FALSE(formsPerfectParallel(/*line_prev=*/60, /*cand=*/62, /*other_prev=*/71,
                                    /*other_curr=*/69));
}

TEST(TextureHelpersTest, FormsPerfectParallelAllowsObliqueMotion) {
  // One voice holds (oblique motion) -> never a parallel.
  EXPECT_FALSE(formsPerfectParallel(/*line_prev=*/60, /*cand=*/60, /*other_prev=*/67,
                                    /*other_curr=*/69));
  EXPECT_FALSE(formsPerfectParallel(/*line_prev=*/60, /*cand=*/62, /*other_prev=*/67,
                                    /*other_curr=*/67));
}

TEST(TextureHelpersTest, FormsPerfectParallelAllowsArrivalOnImperfect) {
  // Same-direction step arriving on a third (not a perfect) is allowed.
  EXPECT_FALSE(formsPerfectParallel(/*line_prev=*/60, /*cand=*/62, /*other_prev=*/64,
                                    /*other_curr=*/66));
}

TEST(TextureHelpersTest, FormsPerfectParallelHiddenPerfectOnLeap) {
  // Same-direction arrival on a fifth from a different interval, with the upper
  // voice (the other voice, 64 -> 69) leaping (> 2 semitones) -> hidden perfect.
  EXPECT_TRUE(formsPerfectParallel(/*line_prev=*/60, /*cand=*/62, /*other_prev=*/64,
                                   /*other_curr=*/69));
  // The same arrival reached by a step in the upper voice (<= 2) is allowed.
  EXPECT_FALSE(formsPerfectParallel(/*line_prev=*/60, /*cand=*/62, /*other_prev=*/68,
                                    /*other_curr=*/69));
}

TEST(TextureHelpersTest, FormsPerfectParallelNeedsBothVoicesTwoOnsets) {
  // A missing previous onset (sentinel -1) cannot judge motion.
  EXPECT_FALSE(formsPerfectParallel(/*line_prev=*/-1, /*cand=*/62, /*other_prev=*/67,
                                    /*other_curr=*/69));
  EXPECT_FALSE(formsPerfectParallel(/*line_prev=*/60, /*cand=*/62, /*other_prev=*/-1,
                                    /*other_curr=*/69));
  EXPECT_FALSE(formsPerfectParallel(/*line_prev=*/60, /*cand=*/62, /*other_prev=*/67,
                                    /*other_curr=*/-1));
}

// One example per class, written as (line_prev, cand, other_prev, other_curr).
TEST(TextureHelpersTest, PerfectMotionRankNamesEachClass) {
  // Both rise a step from a fifth into a fifth.
  EXPECT_EQ(perfectMotionRank(60, 62, 67, 69), kMotionRankParallel);
  // Contrary motion from a fifth onto a compound fifth.
  EXPECT_EQ(perfectMotionRank(60, 53, 67, 72), kMotionRankAntiParallel);
  // Same direction from a major third into a fifth, the upper voice leaping.
  EXPECT_EQ(perfectMotionRank(60, 62, 64, 69), kMotionRankHidden);
  // Contrary motion from a twelfth onto an octave, the upper voice leaping down.
  EXPECT_EQ(perfectMotionRank(57, 60, 76, 72), kMotionRankBattuta);
  // The same octave reached by a step down in the upper voice.
  EXPECT_EQ(perfectMotionRank(57, 60, 74, 72), kMotionRankClean);
  // Same direction onto a third.
  EXPECT_EQ(perfectMotionRank(60, 62, 64, 66), kMotionRankClean);
}

TEST(TextureHelpersTest, PerfectMotionRankIsCleanWhenEitherVoiceIsSilent) {
  EXPECT_EQ(perfectMotionRank(-1, 62, 67, 69), kMotionRankClean);
  EXPECT_EQ(perfectMotionRank(60, 62, -1, 69), kMotionRankClean);
  EXPECT_EQ(perfectMotionRank(60, 62, 67, -1), kMotionRankClean);
}

TEST(TextureHelpersTest, PerfectMotionRankReadsThePairNotTheArgumentOrder) {
  EXPECT_EQ(perfectMotionRank(67, 69, 60, 62), kMotionRankParallel);
  EXPECT_EQ(perfectMotionRank(67, 72, 60, 53), kMotionRankAntiParallel);
  EXPECT_EQ(perfectMotionRank(64, 69, 60, 62), kMotionRankHidden);
  EXPECT_EQ(perfectMotionRank(76, 72, 57, 60), kMotionRankBattuta);
}

// At a unison either line may be the upper one in voice order, so the arrival from above counts
// whichever line is the candidate.
TEST(TextureHelpersTest, FormsBattutaReadsAUnisonInEitherOrder) {
  EXPECT_TRUE(formsBattuta(60, 62, 67, 62));
  EXPECT_TRUE(formsBattuta(67, 62, 60, 62));
}

TEST(TextureHelpersTest, PerfectMotionRanksAscendFromCleanToParallel) {
  EXPECT_LT(kMotionRankClean, kMotionRankBattuta);
  EXPECT_LT(kMotionRankBattuta, kMotionRankHidden);
  EXPECT_LT(kMotionRankHidden, kMotionRankAntiParallel);
  EXPECT_LT(kMotionRankAntiParallel, kMotionRankParallel);
}

TEST(TextureHelpersTest, WorstPerfectMotionRankTakesTheWorstOtherVoice) {
  const auto motion = [](VoiceId voice, int prev, int curr) {
    ConcurrentMotion out;
    out.voice = voice;
    out.prev = prev;
    out.curr = curr;
    return out;
  };
  EXPECT_EQ(worstPerfectMotionRank(60, 62, {}), kMotionRankClean);
  // From 60 to 62: a third (clean), a leap onto a fifth (hidden), a step-wise fifth (parallel).
  EXPECT_EQ(worstPerfectMotionRank(60, 62, {motion(1, 64, 66), motion(2, 64, 69)}),
            kMotionRankHidden);
  EXPECT_EQ(worstPerfectMotionRank(60, 62, {motion(1, 64, 69), motion(2, 67, 69)}),
            kMotionRankParallel);
  EXPECT_EQ(worstPerfectMotionRank(60, 62, {motion(1, 67, 69), motion(2, 64, 69)}),
            kMotionRankParallel);
}

TEST(TextureHelpersTest, ThemeToneRegistryRecordAndLookup) {
  ThemeToneRegistry registry;
  registry.record(/*tick=*/480, /*voice=*/0, /*pitch=*/72, /*duration=*/480);
  registry.record(/*tick=*/960, /*voice=*/0, /*pitch=*/74, /*duration=*/480);
  registry.record(/*tick=*/480, /*voice=*/1, /*pitch=*/60, /*duration=*/480);

  // Inside the [start, start+dur) window the recorded pitch is returned.
  EXPECT_EQ(registry.soundingPitchInVoice(0, 480), 72);
  EXPECT_EQ(registry.soundingPitchInVoice(0, 700), 72);
  EXPECT_EQ(registry.soundingPitchInVoice(0, 960), 74);
  EXPECT_EQ(registry.soundingPitchInVoice(1, 480), 60);

  // The window is half-open: the end tick belongs to the next note's window.
  EXPECT_EQ(registry.soundingPitchInVoice(0, 959), 72);

  // A different voice with no note at the tick is silent.
  EXPECT_EQ(registry.soundingPitchInVoice(2, 480), -1);
}

TEST(TextureHelpersTest, OnsetPitchBeforeReadsAcrossARest) {
  ThemeToneRegistry registry;
  // An eighth and an eighth rest, then the next beat.
  registry.record(/*tick=*/0, /*voice=*/0, /*pitch=*/81, /*duration=*/240);
  registry.record(/*tick=*/480, /*voice=*/0, /*pitch=*/79, /*duration=*/240);

  // One tick back lands in the rest; the latest onset still names the tone.
  EXPECT_EQ(registry.soundingPitchInVoice(0, 479), -1);
  EXPECT_EQ(registry.onsetPitchBefore(0, 480), 81);
  // Strictly before: an onset at the tick itself is not its own "from" tone.
  EXPECT_EQ(registry.onsetPitchBefore(0, 481), 79);
  EXPECT_EQ(registry.onsetPitchBefore(0, 0), -1);
  EXPECT_EQ(registry.onsetPitchBefore(1, 480), -1);
  // A V1 step 62 -> 60 against that pair is a parallel twelfth.
  EXPECT_TRUE(formsStrictPerfectParallel(62, 60, registry.onsetPitchBefore(0, 480),
                                         registry.soundingPitchInVoice(0, 480)));
}

TEST(TextureHelpersTest, MotionsIntoOnsetPairTheLastTripletTone) {
  ThemeToneRegistry registry;
  // A triplet-sixteenth run 81 78 74 78 into a bar head on 79, over a held 42.
  const int run[4] = {81, 78, 74, 78};
  for (int idx = 0; idx < 4; ++idx)
    registry.record(/*tick=*/1600 + 80 * idx, /*voice=*/0, run[idx], /*duration=*/80);
  registry.record(/*tick=*/1920, /*voice=*/0, /*pitch=*/79, /*duration=*/960);
  registry.record(/*tick=*/0, /*voice=*/2, /*pitch=*/42, /*duration=*/1920);

  std::vector<ConcurrentMotion> motions;
  registry.motionsIntoOnset(/*tick=*/1920, /*voice=*/2, /*num_voices=*/3, motions);
  ASSERT_EQ(motions.size(), 1u);
  EXPECT_EQ(motions[0].prev, 78);
  EXPECT_EQ(motions[0].curr, 79);
  // The pedal stepping from 42 to 43 under it is the parallel octave the validator refuses.
  EXPECT_TRUE(formsStrictPerfectParallel(42, 43, motions[0].prev, motions[0].curr));

  // A rest into the onset leaves no "from" tone.
  ThemeToneRegistry rested;
  rested.record(/*tick=*/1600, /*voice=*/0, /*pitch=*/78, /*duration=*/120);
  rested.record(/*tick=*/1920, /*voice=*/0, /*pitch=*/79, /*duration=*/960);
  rested.motionsIntoOnset(/*tick=*/1920, /*voice=*/2, /*num_voices=*/3, motions);
  ASSERT_EQ(motions.size(), 1u);
  EXPECT_EQ(motions[0].prev, -1);
}

TEST(TextureHelpersTest, BestArrivalRankIntoAFixedCadencePitchClass) {
  // A pedal on F# 42 a semitone under a G cadence, V0 stepping F# 78 to G 79 the same way:
  // both G octaves of the band 40..55 answer with a parallel octave.
  const std::vector<ConcurrentMotion> motions = {ConcurrentMotion{0, 78, 79}};
  EXPECT_EQ(bestArrivalRankIntoPitchClass(42, 7, 40, 55, motions), kMotionRankParallel);
  // The same pedal under a V0 that falls to the cadence leaves the near G free.
  EXPECT_EQ(bestArrivalRankIntoPitchClass(42, 7, 40, 55, {ConcurrentMotion{0, 78, 74}}),
            kMotionRankClean);
  // A pedal away from the leading tone reaches G without the parallel.
  EXPECT_EQ(bestArrivalRankIntoPitchClass(45, 7, 40, 55, motions), kMotionRankClean);
  // V0 leaping 71 to 79 into the cadence: from B 47 the near G arrives on the octave by contrary
  // motion and the far one in parallel, while from D 50 the near G is clean.
  const std::vector<ConcurrentMotion> leap = {ConcurrentMotion{0, 71, 79}};
  EXPECT_EQ(bestArrivalRankIntoPitchClass(47, 7, 40, 55, leap), kMotionRankAntiParallel);
  EXPECT_EQ(bestArrivalRankIntoPitchClass(50, 7, 40, 55, leap), kMotionRankClean);
  // No octave of the pitch class in the band leaves nothing to rank.
  EXPECT_EQ(bestArrivalRankIntoPitchClass(42, 7, 44, 54, motions), kMotionRankClean);
}

TEST(TextureHelpersTest, ThemeToneRegistryUnsignedSentinelEdge) {
  ThemeToneRegistry registry;
  // No record yet: any lookup is silent.
  EXPECT_EQ(registry.soundingPitchInVoice(0, 0), -1);

  // A note that starts at tick 0 must still be found at tick 0. The internal
  // best-start sentinel is signed (-1), so a zero start does not lose to it.
  registry.record(/*tick=*/0, /*voice=*/0, /*pitch=*/64, /*duration=*/480);
  EXPECT_EQ(registry.soundingPitchInVoice(0, 0), 64);

  // Before any onset of the queried voice there is no sounding pitch.
  registry.record(/*tick=*/960, /*voice=*/1, /*pitch=*/55, /*duration=*/480);
  EXPECT_EQ(registry.soundingPitchInVoice(1, 0), -1);
  EXPECT_EQ(registry.soundingPitchInVoice(1, 959), -1);
  EXPECT_EQ(registry.soundingPitchInVoice(1, 960), 55);
}

TEST(TextureHelpersTest, ThemeToneRegistryLatestOnsetWins) {
  ThemeToneRegistry registry;
  // Two overlapping notes in one voice: the later-starting one wins inside the
  // overlap (it is the most recent onset whose window contains the tick).
  registry.record(/*tick=*/0, /*voice=*/0, /*pitch=*/60, /*duration=*/960);
  registry.record(/*tick=*/480, /*voice=*/0, /*pitch=*/67, /*duration=*/480);
  EXPECT_EQ(registry.soundingPitchInVoice(0, 240), 60);
  EXPECT_EQ(registry.soundingPitchInVoice(0, 480), 67);
  EXPECT_EQ(registry.soundingPitchInVoice(0, 700), 67);
}

// The range over a span of voices is the one a walk over every tone gives, whichever of the tones
// sharing an onset was recorded first.
TEST(TextureHelpersTest, ThemeToneRegistryRangeAtATickMatchesAWalkOverEveryTone) {
  struct Tone {
    Tick tick;
    Tick duration;
    VoiceId voice;
    int pitch;
  };
  const std::vector<Tone> written = {
      {0, 1920, 0, 72},  {480, 240, 1, 60},  {480, 960, 1, 64},  {480, 480, 2, 67},
      {960, 240, 1, 55}, {960, 480, 3, 40},  {960, 480, 3, 52},  {1440, 240, 2, 50},
      {1680, 0, 1, 90},  {1680, 240, 0, 76}, {1680, 240, 3, 43},
  };
  constexpr VoiceId kVoices = 4;
  int sounding = 0;
  int silent = 0;
  int shared_onsets = 0;
  for (const bool reversed : {false, true}) {
    std::vector<Tone> tones = written;
    if (reversed)
      std::reverse(tones.begin(), tones.end());
    ThemeToneRegistry registry;
    for (const Tone& tone : tones)
      registry.record(tone.tick, tone.voice, tone.pitch, tone.duration);
    for (Tick tick = 0; tick <= 1920; tick += 120) {
      for (VoiceId first = 0; first <= kVoices; ++first) {
        for (VoiceId end = first; end <= kVoices; ++end) {
          int lowest = -1;
          int highest = -1;
          int struck = 0;
          for (const Tone& tone : tones) {
            if (tone.voice < first || tone.voice >= end || tone.tick > tick ||
                tick >= tone.tick + tone.duration)
              continue;
            lowest = lowest < 0 ? tone.pitch : std::min(lowest, tone.pitch);
            highest = std::max(highest, tone.pitch);
            struck += tone.tick == tick ? 1 : 0;
          }
          int read_lowest = 0;
          int read_highest = 0;
          registry.pitchRangeAt(tick, first, end, read_lowest, read_highest);
          const std::string where = "tick " + std::to_string(tick) + " voices " +
                                    std::to_string(first) + "-" + std::to_string(end);
          EXPECT_EQ(read_lowest, lowest) << where;
          EXPECT_EQ(read_highest, highest) << where;
          ++(lowest < 0 ? silent : sounding);
          shared_onsets += struck > 1 ? 1 : 0;
        }
      }
    }
  }
  EXPECT_GT(sounding, 0);
  EXPECT_GT(silent, 0);
  EXPECT_GT(shared_onsets, 0);
}

TEST(TextureHelpersTest, ThemeToneRegistryConcurrentThemePitches) {
  ThemeToneRegistry registry;
  registry.record(/*tick=*/0, /*voice=*/0, /*pitch=*/72, /*duration=*/480);
  registry.record(/*tick=*/0, /*voice=*/1, /*pitch=*/60, /*duration=*/480);
  registry.record(/*tick=*/0, /*voice=*/2, /*pitch=*/48, /*duration=*/480);

  std::vector<int> pitches;
  // Exclude voice 1: voices 0 and 2 sound concurrently at tick 0.
  registry.concurrentThemePitches(/*tick=*/0, /*voice=*/1, pitches);
  ASSERT_EQ(pitches.size(), 2u);
  EXPECT_EQ(pitches[0], 72);
  EXPECT_EQ(pitches[1], 48);
}

TEST(TextureHelpersTest, ThemeToneRegistryConcurrentMotions) {
  ThemeToneRegistry registry;
  // Voice 0 moves 72 -> 74 across two beats; voice 1 holds 60.
  registry.record(/*tick=*/0, /*voice=*/0, /*pitch=*/72, /*duration=*/480);
  registry.record(/*tick=*/480, /*voice=*/0, /*pitch=*/74, /*duration=*/480);
  registry.record(/*tick=*/0, /*voice=*/1, /*pitch=*/60, /*duration=*/960);

  std::vector<ConcurrentMotion> motions;
  // From the line on voice 2, gather motions of voices 0 and 1 around tick 480.
  registry.concurrentMotions(/*prev_tick=*/0, /*tick=*/480, /*voice=*/2, /*num_voices=*/3, motions);
  ASSERT_EQ(motions.size(), 2u);
  EXPECT_EQ(motions[0].voice, 0);
  EXPECT_EQ(motions[0].prev, 72);
  EXPECT_EQ(motions[0].curr, 74);
  EXPECT_EQ(motions[1].voice, 1);
  EXPECT_EQ(motions[1].prev, 60);
  EXPECT_EQ(motions[1].curr, 60);
}

// --- strikesOutsideChord / chordKeepsSpelling ---------------------------------

TEST(StrikesOutsideChord, FiresOnlyOnAStruckDissonanceNoSeventhChordHolds) {
  const auto strikes = [](int cand, int line_prev, const std::vector<ConcurrentMotion>& motions) {
    return strikesOutsideChord(cand, line_prev, motions.data(), motions.data() + motions.size());
  };
  // D under a held G and a struck C: no seventh chord holds D-G-C.
  EXPECT_TRUE(strikes(50, 47, {{0, 74, 72}, {1, 55, 55}}));
  // The upper voice of the pair, over a struck lowest tone.
  EXPECT_TRUE(strikes(72, 74, {{1, 55, 55}, {2, 47, 50}}));
  // The C was already sounding, so nothing is struck against it.
  EXPECT_FALSE(strikes(50, 47, {{0, 72, 72}, {1, 55, 55}}));
  // The tone itself is only repeated.
  EXPECT_FALSE(strikes(50, 50, {{0, 74, 72}, {1, 55, 55}}));
  // B-F under G is a dominant seventh.
  EXPECT_FALSE(strikes(47, 48, {{0, 76, 77}, {1, 55, 55}}));
  // Every pair with the lowest tone is consonant.
  EXPECT_FALSE(strikes(48, 47, {{0, 74, 76}, {1, 57, 57}}));
  // The tone clashes with an upper voice, not with the lowest.
  EXPECT_FALSE(strikes(62, 64, {{1, 59, 60}, {2, 41, 43}}));
  EXPECT_FALSE(strikes(50, 47, {{0, -1, -1}, {1, 55, -1}}));
  EXPECT_FALSE(strikes(50, 47, {}));
}

TEST(ChordKeepsSpelling, HoldsAChordToneAndRefusesABendAgainstAForeignOne) {
  const KeyContext g_major{7, false};
  HarmonicPlan plan;
  // No chord sounds, so nothing keeps the tone.
  EXPECT_FALSE(chordKeepsSpelling(plan, 0, 65, 66, g_major));

  ChordEvent chord;
  chord.start_tick = 0;
  chord.root_pc = 5;
  chord.quality = ChordQuality::Major;
  plan.chords = {chord};
  EXPECT_TRUE(chordKeepsSpelling(plan, 0, 65, 66, g_major)) << "F is the chord's root";
  chord.root_pc = 2;
  plan.chords = {chord};
  EXPECT_FALSE(chordKeepsSpelling(plan, 0, 65, 66, g_major)) << "F sharp is the chord's third";
  // B flat is foreign to G major and a semitone above the A the bend would sound.
  chord.root_pc = 3;
  plan.chords = {chord};
  EXPECT_TRUE(chordKeepsSpelling(plan, 0, 68, 69, g_major));
}

TEST(TextureHelpersTest, ConsonantChordToneReturnsChordToneOnDownbeat) {
  // C major triad chord; an empty texture; the downbeat anchor must be a genuine
  // chord tone (pitch class in {0,4,7}) nearest the target.
  detail::ChordSpec chord{0, false};
  std::vector<int> theme_pitches;
  std::vector<ConcurrentMotion> motions;
  const int anchor = consonantChordTone(chord, /*voice=*/0, /*band_lo=*/60, /*band_hi=*/84,
                                        /*target=*/72, theme_pitches, /*line_prev=*/-1, motions,
                                        detail::Mode::Major, /*downbeat=*/true);
  const int pc = anchor % 12;
  EXPECT_TRUE(pc == 0 || pc == 4 || pc == 7) << "anchor " << anchor;
  EXPECT_GE(anchor, 60);
  EXPECT_LE(anchor, 84);
}

TEST(TextureHelpersTest, ConsonantChordToneWindowEmptyKeepsNearestConsonant) {
  // With an empty window the tie-breaker is inert: the selector returns the
  // nearest onset-consonant chord tone to the target, exactly as before the
  // window_pitches parameter was added. C major triad, target G5 (67): G is a
  // chord tone in band and nearest, so it is chosen.
  detail::ChordSpec chord{0, false};
  const std::vector<int> theme_pitches;
  const std::vector<ConcurrentMotion> motions;
  const std::vector<int> empty_window;
  const int anchor = consonantChordTone(chord, /*voice=*/0, /*band_lo=*/60, /*band_hi=*/84,
                                        /*target=*/67, theme_pitches, /*line_prev=*/-1, motions,
                                        detail::Mode::Major, /*downbeat=*/true, empty_window);
  EXPECT_EQ(anchor, 67);
}

TEST(TextureHelpersTest, ConsonantChordToneWindowAvoidsMidBeatClash) {
  // Same chord/target, but a sustained-window pitch (F5 = 65) is dissonant with
  // the nearest chord tone G5 (67, a M2) yet consonant with C6 (72, a P5).
  // Among equally onset-consonant chord tones the window tie-breaker prefers the
  // one with no mid-window clash, so the anchor moves off G to C.
  detail::ChordSpec chord{0, false};
  const std::vector<int> theme_pitches;
  const std::vector<ConcurrentMotion> motions;

  // Confirm the premise: the empty-window choice (67) clashes with the window
  // pitch while the alternative chord tone (72) does not.
  EXPECT_FALSE(isConsonantPair(67, 65));  // G vs F -> M2, dissonant.
  EXPECT_TRUE(isConsonantPair(72, 65));   // C vs F -> P5, consonant.

  const std::vector<int> window = {65};
  const int anchor = consonantChordTone(chord, /*voice=*/0, /*band_lo=*/60, /*band_hi=*/84,
                                        /*target=*/67, theme_pitches, /*line_prev=*/-1, motions,
                                        detail::Mode::Major, /*downbeat=*/true, window);
  // Still a genuine chord tone, but the window-consonant one rather than 67.
  const int pc = anchor % 12;
  EXPECT_TRUE(pc == 0 || pc == 4 || pc == 7) << "anchor " << anchor;
  EXPECT_NE(anchor, 67) << "window clash with G5 not avoided";
  EXPECT_TRUE(isConsonantPair(anchor, 65)) << "chosen anchor still clashes with the window pitch";
}

// A conjunct anchor within a fifth of the running target outranks a clash-free
// chord tone a sixth or more away: the far candidate is demoted below every
// near admissible candidate regardless of its mid-window clash count, so the
// per-beat anchor chain stays conjunct instead of lurching a tenth away to
// dodge a passing clash near the line.
TEST(TextureHelpersTest, ConsonantChordToneDemotesFarClashFreeTone) {
  detail::ChordSpec chord{0, false};  // C major triad, pitch classes {0,4,7}.
  const std::vector<int> theme_pitches;
  const std::vector<ConcurrentMotion> motions;
  // Band [37,49] admits exactly E2=40, G2=43, C3=48 on the downbeat. Target 48
  // makes E2 the sole far tone (dist 8 > a fifth); G2 (dist 5) and C3 (dist 0)
  // are near. The window pitch C#3=49 is dissonant with G (tritone) and with C
  // (m2) yet consonant with E (M6), so the FAR tone is the only clash-free
  // candidate -- the pre-demotion ordering (window clashes * 128 + dist) would
  // pick it (key 8) over the near clashing tones (keys 128 and 133).
  EXPECT_FALSE(isConsonantPair(43, 49));  // G vs C# -> tritone clash.
  EXPECT_FALSE(isConsonantPair(48, 49));  // C vs C# -> m2 clash.
  EXPECT_TRUE(isConsonantPair(40, 49));   // E vs C# -> M6, clash-free.
  const std::vector<int> window = {49};

  const int anchor = consonantChordTone(chord, /*voice=*/2, /*band_lo=*/37, /*band_hi=*/49,
                                        /*target=*/48, theme_pitches, /*line_prev=*/-1, motions,
                                        detail::Mode::Major, /*downbeat=*/true, window);
  // A near chord tone wins over the far clash-free E2 despite E2's cleaner
  // window profile: the returned anchor stays within a fifth of the target.
  const int pc = anchor % 12;
  EXPECT_TRUE(pc == 0 || pc == 4 || pc == 7) << "anchor " << anchor;
  EXPECT_LE(std::abs(anchor - 48), 7)
      << "anchor " << anchor << " fled beyond a fifth of the target";
}

// The far-anchor demotion is a preference, never an admissibility override:
// when the near chord tones are excluded by the voice-ordering window (a
// concurrent lower-index voice sounding just above the far tone), the far tone
// is still returned rather than crashing or clamping to the target.
TEST(TextureHelpersTest, ConsonantChordToneKeepsFarToneWhenNearOnesCrossVoiceOrder) {
  detail::ChordSpec chord{0, false};
  const std::vector<int> theme_pitches;
  // A lower-index voice (voice 1) sounds at F#2=42, so voice 2's anchor must
  // stay at or below 42 to preserve the V1 >= V2 register order. G2=43 and
  // C3=48 are now inadmissible, leaving only the far tone E2=40.
  const std::vector<ConcurrentMotion> motions = {
      ConcurrentMotion{/*voice=*/1, /*prev=*/42, /*curr=*/42}};
  const std::vector<int> window = {49};

  const int anchor = consonantChordTone(chord, /*voice=*/2, /*band_lo=*/37, /*band_hi=*/49,
                                        /*target=*/48, theme_pitches, /*line_prev=*/-1, motions,
                                        detail::Mode::Major, /*downbeat=*/true, window);
  EXPECT_EQ(anchor, 40) << "far tone not returned when the near tones cross the voice order";
}

// A strike after the line's own rest pairs with nothing, but the step to it is still heard. In
// G minor over D, the line last on E-flat 63 and the top voice stepping 79 to 74, D 62 (a hidden
// octave from E-flat) ranks above F-sharp 66 (an augmented second) and A 57 / 69 (tritones).
TEST(TextureHelpersTest, LineRankOrdersATierWithoutCrossingIt) {
  ThemeToneRegistry registry;
  registry.record(/*tick=*/0, /*voice=*/1, /*pitch=*/63, /*duration=*/960);
  registry.record(/*tick=*/1800, /*voice=*/0, /*pitch=*/79, /*duration=*/120);
  registry.record(/*tick=*/1920, /*voice=*/0, /*pitch=*/74, /*duration=*/120);
  registry.record(/*tick=*/0, /*voice=*/2, /*pitch=*/43, /*duration=*/1920);
  registry.record(/*tick=*/1920, /*voice=*/2, /*pitch=*/42, /*duration=*/1920);
  HarmonicPlan plan;
  plan.tonic_pc = 7;
  plan.is_minor = true;
  ChordEvent flat_six;
  flat_six.start_tick = 0;
  flat_six.root_pc = 3;
  ChordEvent dominant;
  dominant.start_tick = 1920;
  dominant.root_pc = 2;
  plan.chords = {flat_six, dominant};
  std::vector<int> theme_pitches;
  registry.concurrentThemePitches(1920, /*voice=*/1, theme_pitches);
  std::vector<ConcurrentMotion> motions;
  registry.motionsIntoOnset(1920, /*voice=*/1, /*num_voices=*/3, motions);
  constexpr int kLo = 56;
  const std::vector<int> ranks = lineRankFromLastTone(63, 1920, kLo, /*band_hi=*/71, motions, plan);
  ASSERT_EQ(ranks.size(), 16U);
  EXPECT_EQ(ranks[57 - kLo], 4);
  EXPECT_EQ(ranks[62 - kLo], 3);
  EXPECT_EQ(ranks[66 - kLo], 4);
  EXPECT_EQ(ranks[69 - kLo], 4);
  const detail::ChordSpec chord{2, false};
  const auto strike = [&](int line_prev, const std::vector<int>& line_rank) {
    return consonantChordTone(chord, /*voice=*/1, kLo, /*band_hi=*/71, /*target=*/63, theme_pitches,
                              line_prev, motions, detail::Mode::Minor,
                              /*downbeat=*/true, /*window_pitches=*/{},
                              /*parallel_free_over_consonant=*/true, /*sustained_bass=*/false,
                              line_rank);
  };
  EXPECT_EQ(strike(/*line_prev=*/-1, ranks), 62);
  std::vector<int> only_d_demoted(16, 0);
  only_d_demoted[62 - kLo] = 1;
  EXPECT_EQ(strike(/*line_prev=*/-1, only_d_demoted), 66) << "the rank leads distance in a tier";
  std::vector<int> all_but_d_demoted(16, 7);
  all_but_d_demoted[62 - kLo] = 0;
  EXPECT_EQ(strike(/*line_prev=*/63, all_but_d_demoted), 66)
      << "a hidden octave paired by the validator stays below every clean tone";
}

// A strike that sounds as the bass, under a top voice falling 77 to 74 over D in G minor, after
// the line's C 60 and a rest: A 57 and A 69 step cleanly but sound a fourth under D 74, so the
// rank yields to the second inversion and D 62 is taken, a battuta across the rest.
TEST(TextureHelpersTest, BassFourthLeadsTheLineRank) {
  ThemeToneRegistry registry;
  registry.record(/*tick=*/0, /*voice=*/1, /*pitch=*/60, /*duration=*/960);
  registry.record(/*tick=*/1800, /*voice=*/0, /*pitch=*/77, /*duration=*/120);
  registry.record(/*tick=*/1920, /*voice=*/0, /*pitch=*/74, /*duration=*/240);
  HarmonicPlan plan;
  plan.tonic_pc = 7;
  plan.is_minor = true;
  ChordEvent subdominant;
  subdominant.start_tick = 0;
  subdominant.root_pc = 0;
  subdominant.quality = ChordQuality::Minor;
  ChordEvent dominant;
  dominant.start_tick = 1920;
  dominant.root_pc = 2;
  plan.chords = {subdominant, dominant};
  std::vector<int> theme_pitches;
  registry.concurrentThemePitches(1920, /*voice=*/1, theme_pitches);
  std::vector<ConcurrentMotion> motions;
  registry.motionsIntoOnset(1920, /*voice=*/1, /*num_voices=*/3, motions);
  constexpr int kLo = 56;
  const std::vector<int> ranks = lineRankFromLastTone(60, 1920, kLo, /*band_hi=*/71, motions, plan);
  ASSERT_EQ(ranks.size(), 16U);
  EXPECT_EQ(ranks[57 - kLo], 0);
  EXPECT_EQ(ranks[62 - kLo], 1);
  EXPECT_EQ(ranks[66 - kLo], 4);
  EXPECT_EQ(ranks[69 - kLo], 0);
  EXPECT_EQ(
      consonantChordTone(detail::ChordSpec{2, false}, /*voice=*/1, kLo, /*band_hi=*/71,
                         /*target=*/63, theme_pitches, /*line_prev=*/-1, motions,
                         detail::Mode::Minor, /*downbeat=*/true, /*window_pitches=*/{},
                         /*parallel_free_over_consonant=*/true, /*sustained_bass=*/false, ranks),
      62);
}

// At a unison neither line is above the other, so a leap in the other voice hides the arrival just
// as a leap in this one does: a line stepping 62 to 63 as the top voice leaps 60 to 63.
TEST(TextureHelpersTest, LineRankReadsAUnisonFromEitherLine) {
  HarmonicPlan plan;
  plan.is_minor = true;
  constexpr int kLo = 56;
  const auto ranks_against = [&](int other_prev) {
    const std::vector<ConcurrentMotion> motions = {{/*voice=*/0, other_prev, /*curr=*/63}};
    return lineRankFromLastTone(62, 1920, kLo, /*band_hi=*/71, motions, plan);
  };
  EXPECT_EQ(ranks_against(60)[63 - kLo], 3);
  EXPECT_EQ(ranks_against(60)[60 - kLo], 0);
  EXPECT_EQ(ranks_against(63)[63 - kLo], 0) << "a held tone is met by oblique motion";
  EXPECT_EQ(ranks_against(64)[63 - kLo], 0) << "contrary steps hide nothing";
}

TEST(TextureHelpersTest, ReplacedToneSoundsAsItsFigure) {
  ThemeToneRegistry registry;
  registry.record(0, /*voice=*/0, 72, 480);
  registry.record(0, /*voice=*/1, 48, 480);
  NoteEvent upper;
  upper.start_tick = 0;
  upper.duration = 120;
  upper.pitch = 74;
  NoteEvent written = upper;
  written.start_tick = 120;
  written.duration = 360;
  written.pitch = 72;
  registry.replaceTone(/*voice=*/0, /*tick=*/0, {upper, written});
  EXPECT_EQ(registry.soundingPitchInVoice(0, 0), 74);
  EXPECT_EQ(registry.soundingPitchInVoice(0, 120), 72);
  EXPECT_EQ(registry.soundingPitchInVoice(1, 0), 48);
  // No tone of voice 0 is struck at 240, and an empty figure replaces nothing.
  registry.replaceTone(/*voice=*/0, /*tick=*/240, {upper});
  registry.replaceTone(/*voice=*/1, /*tick=*/0, {});
  EXPECT_EQ(registry.soundingPitchInVoice(0, 240), 72);
  EXPECT_EQ(registry.soundingPitchInVoice(1, 0), 48);
}

TEST(TextureHelpersTest, HearAcrossRestsReadsOnlyVoicesInsideTheRest) {
  ThemeToneRegistry registry;
  registry.record(/*tick=*/0, /*voice=*/0, /*pitch=*/77, /*duration=*/480);
  registry.record(/*tick=*/1920, /*voice=*/0, /*pitch=*/74, /*duration=*/480);
  registry.record(/*tick=*/0, /*voice=*/2, /*pitch=*/43, /*duration=*/1920);
  registry.record(/*tick=*/1920, /*voice=*/2, /*pitch=*/50, /*duration=*/480);
  std::vector<ConcurrentMotion> motions;
  registry.motionsIntoOnset(1920, /*voice=*/1, /*num_voices=*/3, motions);
  const auto prev_of = [&](VoiceId voice) {
    for (const ConcurrentMotion& motion : motions) {
      if (motion.voice == voice)
        return motion.prev;
    }
    return -2;
  };
  registry.hearAcrossRests(1920, /*longest_rest=*/1440, motions);
  EXPECT_EQ(prev_of(0), -1) << "the voice rested the whole reach";
  registry.hearAcrossRests(1920, /*longest_rest=*/1441, motions);
  EXPECT_EQ(prev_of(0), 77);
  EXPECT_EQ(prev_of(2), 43) << "a sounding voice keeps its own tone";
}

// In G minor the top voice leaves F 77 for D 74 at the bar line and strikes F-sharp 78 a beat
// later: a tone struck at the bar line is heard against each it follows, holds under, or meets at
// its end.
TEST(TextureHelpersTest, CrossRelationIsHeardAcrossTheBarLineAndUnderTheHeldTone) {
  ThemeToneRegistry registry;
  registry.record(/*tick=*/1680, /*voice=*/0, /*pitch=*/79, /*duration=*/120);
  registry.record(/*tick=*/1800, /*voice=*/0, /*pitch=*/77, /*duration=*/120);
  registry.record(/*tick=*/1920, /*voice=*/0, /*pitch=*/74, /*duration=*/480);
  registry.record(/*tick=*/2400, /*voice=*/0, /*pitch=*/78, /*duration=*/480);
  registry.record(/*tick=*/2880, /*voice=*/0, /*pitch=*/79, /*duration=*/480);
  HarmonicPlan plan;
  plan.tonic_pc = 7;
  plan.is_minor = true;
  std::vector<HeardTone> heard;
  const auto pitches = [&] {
    std::vector<int> out;
    for (const HeardTone& tone : heard)
      out.push_back(tone.pitch);
    return out;
  };
  registry.tonesHeardAgainst(1920, /*duration=*/240, /*voice=*/1, /*num_voices=*/3, heard);
  EXPECT_EQ(pitches(), (std::vector<int>{77, 74}));
  EXPECT_TRUE(formsCrossRelation(66, heard, plan)) << "F-sharp after the other voice's F";
  EXPECT_FALSE(formsCrossRelation(65, heard, plan));
  EXPECT_FALSE(formsCrossRelation(62, heard, plan));
  registry.tonesHeardAgainst(1920, /*duration=*/480, /*voice=*/1, /*num_voices=*/3, heard);
  EXPECT_EQ(pitches(), (std::vector<int>{77, 74, 78}));
  EXPECT_TRUE(formsCrossRelation(65, heard, plan)) << "F under the other voice's F-sharp";
  registry.record(/*tick=*/1860, /*voice=*/1, /*pitch=*/62, /*duration=*/60);
  registry.tonesHeardAgainst(1920, /*duration=*/240, /*voice=*/1, /*num_voices=*/3, heard);
  EXPECT_EQ(pitches(), (std::vector<int>{74})) << "its own strike stands between it and the F";
}

// D and E-flat are two letters of C minor and one raised letter of F major: the later onset names
// the key.
TEST(TextureHelpersTest, CrossRelationIsReadInTheKeyOfTheLaterOnset) {
  HarmonicPlan plan;
  plan.is_minor = true;
  ModulationEvent modulation;
  modulation.tick = 1920;
  modulation.to_tonic_pc = 5;
  modulation.to_is_minor = false;
  plan.modulations = {modulation};
  const int mi_flat = 63;
  const int re_tone = 62;
  EXPECT_FALSE(formsCrossRelation(re_tone, {{mi_flat, /*judged_at=*/1919}}, plan));
  EXPECT_TRUE(formsCrossRelation(re_tone, {{mi_flat, /*judged_at=*/1920}}, plan));
}

// A fourth over the bass stands when the bass holds into the next beat and the upper voice does not
// fall by step over it.
TEST(TextureHelpersTest, BassFourthStandsUnlessResolvedOrPassing) {
  constexpr VoiceId kUpper = 0;
  const auto stands = [&](const std::vector<int>& upper, const std::vector<int>& bass) {
    const auto pitch_at = [&](VoiceId voice, Tick tick) {
      const std::vector<int>& line = voice == kUpper ? upper : bass;
      const std::size_t slot = tick / (kTicksPerBeat / 2);
      return slot < line.size() ? line[slot] : -1;
    };
    return standsOnBassFourth(pitch_at, kUpper, /*num_voices=*/2, /*beat=*/0);
  };
  EXPECT_TRUE(stands({60, 60, 60}, {43, 43, 43}));
  EXPECT_TRUE(stands({60, 64, 64}, {43, 43, 43})) << "left by leap";
  EXPECT_FALSE(stands({60, 59, 59}, {43, 43, 43})) << "resolves by step";
  EXPECT_FALSE(stands({60, 60, 60}, {43, 43, 45})) << "the bass moves on";
  EXPECT_FALSE(stands({59, 59, 59}, {43, 43, 43})) << "a third";
  EXPECT_FALSE(stands({60, 60, 60}, {-1, -1, -1})) << "no bass sounds";
}

// The third or the sixth of a diminished sixth chord, with every sounding voice in the chord and
// its root in one voice only.
TEST(TextureHelpersTest, DiminishedSixthChordReadsEverySoundingVoice) {
  const auto stands = [](const std::vector<int>& chord, VoiceId line) {
    const auto pitch_at = [&](VoiceId voice, Tick) { return chord[voice]; };
    return standsInDiminishedSixthChord(pitch_at, line, static_cast<VoiceId>(chord.size()),
                                        /*tick=*/0);
  };
  EXPECT_TRUE(stands({74, 56, 41}, 1)) << "the third";
  EXPECT_TRUE(stands({74, 56, 41}, 0)) << "the sixth";
  EXPECT_FALSE(stands({74, 56, 41}, 2)) << "the bass";
  EXPECT_FALSE(stands({74, 56, -1}, 0)) << "no bass under the pair";
  EXPECT_FALSE(stands({74, 56, 39}, 1)) << "another bass";
  EXPECT_FALSE(stands({72, 56, 41}, 1)) << "no tritone";
  EXPECT_FALSE(stands({-1, 56, 41}, 1)) << "no sixth";
  EXPECT_TRUE(stands({77, 74, 56, 41}, 2)) << "the bass doubled";
  EXPECT_TRUE(stands({80, 74, 56, 41}, 1)) << "the third doubled";
  EXPECT_FALSE(stands({74, 62, 56, 41}, 2)) << "the root doubled";
  EXPECT_FALSE(stands({74, 60, 56, 41}, 2)) << "a tone foreign to the chord";
}

// On a shared onset a voice answers with the tone recorded first among those that qualify, and the
// tones sounding together come in the order they were recorded, whatever their onsets.
TEST(TextureHelpersTest, RegistryKeepsRecordingOrderOnASharedOnset) {
  struct Tone {
    Tick duration;
    int pitch;
  };
  int cases = 0;
  std::array<Tone, 3> tones = {{{240, 60}, {960, 64}, {480, 67}}};
  std::sort(tones.begin(), tones.end(),
            [](const Tone& left, const Tone& right) { return left.pitch < right.pitch; });
  do {
    ThemeToneRegistry registry;
    registry.record(/*tick=*/960, /*voice=*/1, 55, 240);
    for (const Tone& tone : tones)
      registry.record(/*tick=*/480, /*voice=*/1, tone.pitch, tone.duration);
    registry.record(/*tick=*/0, /*voice=*/0, 72, 1920);
    for (Tick tick : {Tick{480}, Tick{720}, Tick{959}}) {
      std::vector<int> sounding;
      for (const Tone& tone : tones) {
        if (tick < 480 + tone.duration)
          sounding.push_back(tone.pitch);
      }
      EXPECT_EQ(registry.soundingPitchInVoice(1, tick), sounding.front()) << "tick " << tick;
      sounding.push_back(72);
      std::vector<int> read;
      registry.concurrentThemePitches(tick, /*voice=*/2, read);
      EXPECT_EQ(read, sounding) << "tick " << tick;
      EXPECT_EQ(registry.onsetPitchBefore(1, tick + 1), tones.front().pitch) << "tick " << tick;
      ++cases;
    }
    registry.replaceTone(/*voice=*/1, /*tick=*/480, {{480, 960, 50, 80, 1}});
    EXPECT_EQ(registry.onsetPitchBefore(1, 960), 50) << "the first recorded is the one replaced";
  } while (std::next_permutation(
      tones.begin(), tones.end(),
      [](const Tone& left, const Tone& right) { return left.pitch < right.pitch; }));
  EXPECT_EQ(cases, 18);
}

// Every lookup reads the tones as a walk over all of them in recording order would, for lines
// recorded out of order, with shared onsets, overlaps, rests and replaced tones.
TEST(TextureHelpersTest, RegistryLookupsMatchAWalkOverEveryTone) {
  struct Tone {
    Tick tick;
    Tick duration;
    VoiceId voice;
    int pitch;
  };
  constexpr VoiceId kVoices = 3;
  constexpr Tick kSpan = 40 * 120;
  std::mt19937 rng(7);
  const auto draw = [&](unsigned bound) { return static_cast<unsigned>(rng() % bound); };
  int sounding_cases = 0;
  int shared_onsets = 0;
  for (int round = 0; round < 20; ++round) {
    ThemeToneRegistry registry;
    std::vector<Tone> tones;
    const auto add = [&](const Tone& tone) {
      shared_onsets += std::any_of(tones.begin(), tones.end(), [&](const Tone& other) {
        return other.voice == tone.voice && other.tick == tone.tick;
      });
      tones.push_back(tone);
      registry.record(tone.tick, tone.voice, tone.pitch, tone.duration);
    };
    for (int idx = 0; idx < 60; ++idx) {
      add({120 * draw(40), 120 * (1 + draw(idx % 10 == 0 ? 16 : 4)),
           static_cast<VoiceId>(draw(kVoices)), 40 + static_cast<int>(draw(40))});
    }
    for (int idx = 0; idx < 5; ++idx) {
      const Tone picked = tones[draw(60)];
      const auto struck = std::find_if(tones.begin(), tones.end(), [&](const Tone& tone) {
        return tone.voice == picked.voice && tone.tick == picked.tick;
      });
      const Tick moved = picked.tick + 60;
      registry.replaceTone(picked.voice, picked.tick,
                           {{moved, 120, 90, 80, picked.voice}, {moved + 120, 60, 91, 80, 0}});
      *struck = {moved, 120, picked.voice, 90};
      tones.push_back({moved + 120, 60, picked.voice, 91});
    }
    for (Tick tick = 0; tick <= kSpan; tick += 60) {
      for (VoiceId voice = 0; voice < kVoices; ++voice) {
        const Tone* sounding = nullptr;
        const Tone* before = nullptr;
        int lowest = -1;
        int highest = -1;
        std::vector<int> others;
        for (const Tone& tone : tones) {
          const bool sounds = tick >= tone.tick && tick < tone.tick + tone.duration;
          if (tone.voice != voice) {
            if (sounds)
              others.push_back(tone.pitch);
            continue;
          }
          if (sounds && (sounding == nullptr || tone.tick > sounding->tick))
            sounding = &tone;
          if (tone.tick < tick && (before == nullptr || tone.tick > before->tick))
            before = &tone;
          if (tone.tick < tick + 480 && tone.tick + tone.duration > tick) {
            lowest = lowest < 0 ? tone.pitch : std::min(lowest, tone.pitch);
            highest = std::max(highest, tone.pitch);
          }
        }
        std::vector<std::pair<int, Tick>> against;
        for (VoiceId other = 0; other < kVoices; ++other) {
          if (other == voice)
            continue;
          const Tone* last = nullptr;
          for (const Tone& tone : tones) {
            if (tone.voice == other && tone.tick < tick &&
                (last == nullptr || tone.tick > last->tick))
              last = &tone;
          }
          for (const Tone& tone : tones) {
            if (tone.voice != other || tone.tick > tick + 480)
              continue;
            const bool released = tone.tick < tick && tone.tick + tone.duration <= tick;
            if (!released || (&tone == last && (before == nullptr || before->tick <= tone.tick)))
              against.emplace_back(tone.pitch, std::max(tone.tick, tick));
          }
        }
        const std::string where = "round " + std::to_string(round) + " tick " +
                                  std::to_string(tick) + " voice " + std::to_string(voice);
        sounding_cases += sounding != nullptr ? 1 : 0;
        EXPECT_EQ(registry.soundingPitchInVoice(voice, tick), sounding ? sounding->pitch : -1)
            << where;
        EXPECT_EQ(registry.onsetPitchBefore(voice, tick), before ? before->pitch : -1) << where;
        int read_lowest = 0;
        int read_highest = 0;
        registry.pitchRangeDuring(voice, tick, tick + 480, read_lowest, read_highest);
        EXPECT_EQ(std::make_pair(read_lowest, read_highest), std::make_pair(lowest, highest))
            << where;
        std::vector<int> read;
        registry.concurrentThemePitches(tick, voice, read);
        EXPECT_EQ(read, others) << where;
        std::vector<HeardTone> heard;
        registry.tonesHeardAgainst(tick, /*duration=*/480, voice, kVoices, heard);
        std::vector<std::pair<int, Tick>> heard_pairs;
        for (const HeardTone& tone : heard)
          heard_pairs.emplace_back(tone.pitch, tone.judged_at);
        EXPECT_EQ(heard_pairs, against) << where;
      }
    }
  }
  EXPECT_GT(sounding_cases, 0);
  EXPECT_GT(shared_onsets, 0);
}

/// A figure struck a beat before the bar at `bar_start`, resolving a beat after it.
SuspensionPattern figureInto(Tick bar_start, Tick release, std::uint8_t held,
                             std::uint8_t resolution) {
  SuspensionPattern figure;
  figure.preparation_tick = bar_start - kTicksPerBeat;
  figure.suspension_tick = bar_start;
  figure.resolution_tick = bar_start + kTicksPerBeat;
  figure.release_tick = release;
  figure.resume_tick = release;
  figure.preparation_pitch = held;
  figure.suspension_pitch = held;
  figure.resolution_pitch = resolution;
  return figure;
}

// Proves what the shared reader returns when figures stand on neighbouring bars. It does not
// prove that the chorale prelude, which places such figures, asks this reader.
TEST(SoundingTopPitchTest, AFigureOnTheNextBarIsReadAgainstTheToneItsNeighbourSounds) {
  constexpr std::uint8_t kFigurationPitch = 67;
  std::vector<MaterialNote> figuration;
  for (Tick tick = 0; tick < 8 * kTicksPerBar; tick += kTicksPerBeat)
    figuration.push_back(materialNote(tick, kTicksPerBeat, kFigurationPitch));
  // The first resolution sounds up to the second figure's preparation; the third stands apart.
  const std::vector<SuspensionPattern> figures = {
      figureInto(2 * kTicksPerBar, 3 * kTicksPerBar - kTicksPerBeat, 67, 65),
      figureInto(3 * kTicksPerBar, 3 * kTicksPerBar + 2 * kTicksPerBeat, 71, 69),
      figureInto(6 * kTicksPerBar, 6 * kTicksPerBar + 2 * kTicksPerBeat, 71, 69)};
  const auto isTritone = [](int from, int to) {
    return std::abs(to - from) % interval::kOctave == interval::kTritone;
  };

  int neighbours = 0;
  int apart = 0;
  for (std::size_t idx = 1; idx < figures.size(); ++idx) {
    const SuspensionPattern& earlier = figures[idx - 1];
    const SuspensionPattern& figure = figures[idx];
    const std::vector<MaterialNote> carried = carriedTones({earlier});
    const Tick before = figure.preparation_tick - 1;
    const int sounding = soundingTopPitch(carried, figuration, before);
    const int preparation = static_cast<int>(figure.preparation_pitch);
    if (before < earlier.release_tick) {
      ++neighbours;
      EXPECT_EQ(sounding, static_cast<int>(earlier.resolution_pitch));
      EXPECT_TRUE(isTritone(sounding, preparation));
      // The figuration covered there would have let the tritone pass.
      EXPECT_FALSE(isTritone(soundingTopPitch({}, figuration, before), preparation));
    } else {
      ++apart;
      EXPECT_EQ(sounding, static_cast<int>(kFigurationPitch));
    }
    EXPECT_EQ(soundingTopPitch(carried, figuration, figure.preparation_tick),
              static_cast<int>(kFigurationPitch));
  }
  EXPECT_GT(neighbours, 0);
  EXPECT_GT(apart, 0);
}

TEST(SoundingTopPitchTest, ACarriedToneSoundsFromPreparationToRelease) {
  const std::vector<MaterialNote> figuration = {materialNote(0, 4 * kTicksPerBar, 60)};
  const SuspensionPattern figure =
      figureInto(2 * kTicksPerBar, 2 * kTicksPerBar + 2 * kTicksPerBeat, 67, 65);
  const std::vector<MaterialNote> carried = carriedTones({figure});
  EXPECT_EQ(soundingTopPitch(carried, figuration, figure.preparation_tick - 1), 60);
  EXPECT_EQ(soundingTopPitch(carried, figuration, figure.preparation_tick), 67);
  EXPECT_EQ(soundingTopPitch(carried, figuration, figure.resolution_tick - 1), 67);
  EXPECT_EQ(soundingTopPitch(carried, figuration, figure.resolution_tick), 65);
  EXPECT_EQ(soundingTopPitch(carried, figuration, figure.release_tick - 1), 65);
  EXPECT_EQ(soundingTopPitch(carried, figuration, figure.release_tick), 60);
}

}  // namespace
}  // namespace bach::composer
