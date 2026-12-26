// Form-director foundation tests.
//
// Covers the form-driven entry layer for the composer:
//   1. FormSpec table sanity for all 10 forms (voices, bar ordering, meter).
//   2. resolveBars: scale multipliers, snap rounding, clamp, target_bars
//      override.
//   3. isFormCharacterCompatible: the three forbidden pairs.
//   4. arcPoint: monotone rise to a single climax, exactly-one-climax for
//      representative cycle counts, determinism.
//   5. buildFormFixture end-to-end for all 10 forms x seed 1 (the placeholder
//      builders replay proven phase fixtures, so the full Composer must pass).

#include "composer/form_director.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "composer/arc.h"
#include "composer/cadenced_progression.h"
#include "composer/composer.h"
#include "composer/form_builders.h"
#include "composer/rule_helpers.h"
#include "composer/texture_helpers.h"
#include "composer/validator.h"
#include "core/basic_types.h"
#include "core/pitch_utils.h"
#include "declared_suspension_test_util.h"
#include "product_gate_test_util.h"

namespace bach::composer {
namespace {

constexpr std::array<FormType, 10> kAllForms = {{
    FormType::Fugue,
    FormType::PreludeAndFugue,
    FormType::TrioSonata,
    FormType::ChoralePrelude,
    FormType::ToccataAndFugue,
    FormType::Passacaglia,
    FormType::FantasiaAndFugue,
    FormType::CelloPrelude,
    FormType::Chaconne,
    FormType::GoldbergVariations,
}};

using test::latestPitchBefore;

// --- 1. FormSpec table sanity ----------------------------------------------

TEST(FormDirectorSpec, EveryFormHasSaneLayoutLimits) {
  for (FormType form : kAllForms) {
    const FormSpec& spec = formSpec(form);
    EXPECT_GE(spec.num_voices, 1) << "form " << static_cast<int>(form);
    EXPECT_LE(spec.num_voices, 3) << "form " << static_cast<int>(form);
    EXPECT_GT(spec.snap_bars, 0) << "form " << static_cast<int>(form);
    EXPECT_LE(spec.min_bars, spec.natural_bars) << "form " << static_cast<int>(form);
    EXPECT_LE(spec.natural_bars, spec.max_bars) << "form " << static_cast<int>(form);
    EXPECT_LE(spec.max_bars, 128) << "form " << static_cast<int>(form);
    EXPECT_EQ(spec.ts_denominator, 4) << "form " << static_cast<int>(form);
    EXPECT_TRUE(spec.ts_numerator == 3 || spec.ts_numerator == 4)
        << "form " << static_cast<int>(form);
  }
}

TEST(FormDirectorSpec, TripleMeterFormsAreChaconneAndPassacaglia) {
  EXPECT_EQ(formSpec(FormType::Passacaglia).ts_numerator, 3);
  EXPECT_EQ(formSpec(FormType::Chaconne).ts_numerator, 3);
  EXPECT_EQ(formSpec(FormType::Fugue).ts_numerator, 4);
  EXPECT_EQ(formSpec(FormType::TrioSonata).ts_numerator, 4);
  EXPECT_EQ(formSpec(FormType::Passacaglia).meter_profile, MeterProfile::StandardTriple);
  EXPECT_EQ(formSpec(FormType::Chaconne).meter_profile, MeterProfile::SarabandeTriple);
}

TEST(FormDirectorHarmony, ShippedFormsDeclareDiatonicChordMetadata) {
  for (FormType form : kAllForms) {
    ComposeRequest request;
    request.form = form;
    request.character = SubjectCharacter::Severe;
    request.target_bars = resolveBars(form, DurationScale::Short, 0);
    request.seed = 1;
    HarnessFixture fixture;
    ASSERT_EQ(buildFormFixture(request, &fixture), FormDirectorStatus::Ok);
    ASSERT_FALSE(fixture.harmony.chords.empty()) << static_cast<int>(form);
    for (const ChordEvent& chord : fixture.harmony.chords) {
      EXPECT_TRUE(chord.has_degree) << static_cast<int>(form) << " tick=" << chord.start_tick;
    }
  }
}

// Every minor-key form stamps the elected Picardy close on its final tonic, the
// composed close sounds the raised third under the PicardyThird bit, and the
// validator holds the result to the flag. The cello closes on a bare held
// tonic, so it never elects one.
TEST(FormDirectorHarmony, ElectedPicardyCloseIsStampedSoundedAndValidated) {
  for (FormType form : kAllForms) {
    for (std::uint32_t seed = 1; seed <= 6; ++seed) {
      ComposeRequest request;
      request.form = form;
      request.is_minor = true;
      request.seed = seed;
      request.target_bars = resolveBars(form, DurationScale::Short, 0);
      HarnessFixture fixture;
      ASSERT_EQ(buildFormFixture(request, &fixture), FormDirectorStatus::Ok);
      const ChordEvent& final_chord = fixture.harmony.chords.back();
      const bool elected =
          form != FormType::CelloPrelude && electsPicardy(detail::Mode::Minor, seed);
      EXPECT_EQ(final_chord.root_pc % 12, fixture.harmony.tonic_pc % 12);
      EXPECT_EQ(final_chord.is_picardy, elected) << static_cast<int>(form) << " seed " << seed;

      const ComposeResult result =
          Composer{}.run(fixture.material, fixture.harmony, fixture.voice_plan);
      for (const ValidationFailure& failure : result.validation.failures) {
        EXPECT_NE(failure.rule_id, "picardy_third") << static_cast<int>(form) << " seed " << seed;
        EXPECT_NE(failure.rule_id, "cadence_voice_leading")
            << static_cast<int>(form) << " seed " << seed;
      }
      if (!elected)
        continue;
      bool third_with_bit = false;
      for (std::size_t idx = 0; idx < result.notes.size(); ++idx) {
        const NoteEvent& note = result.notes[idx];
        if (note.start_tick + note.duration > final_chord.start_tick &&
            note.pitch % 12 == (final_chord.root_pc + 4) % 12 &&
            (result.provenance[idx].satisfied_rules & ruleBitMask(RuleBit::PicardyThird)))
          third_with_bit = true;
      }
      EXPECT_TRUE(third_with_bit) << static_cast<int>(form) << " seed " << seed;
    }
  }
}

TEST(FormDirectorSpec, VoiceCountsMatchDesign) {
  EXPECT_EQ(formSpec(FormType::CelloPrelude).num_voices, 1);
  EXPECT_EQ(formSpec(FormType::ChoralePrelude).num_voices, 3);
  EXPECT_EQ(formSpec(FormType::Passacaglia).num_voices, 3);
  EXPECT_EQ(formSpec(FormType::Fugue).num_voices, 3);
  EXPECT_EQ(formSpec(FormType::ToccataAndFugue).num_voices, 3);
  EXPECT_EQ(formSpec(FormType::Passacaglia).snap_bars, 8);
}

// --- 2. resolveBars --------------------------------------------------------

TEST(FormDirectorResolveBars, ShortScaleYieldsSnappedNaturalLength) {
  for (FormType form : kAllForms) {
    const FormSpec& spec = formSpec(form);
    const std::uint16_t resolved = resolveBars(form, DurationScale::Short, 0);
    // Short resolves to the natural length after the form's snap/clamp pass.
    // It must be a snap multiple, within [min, max], and adjacent to natural.
    EXPECT_EQ(resolved % spec.snap_bars, 0) << "form " << static_cast<int>(form);
    EXPECT_GE(resolved, spec.min_bars) << "form " << static_cast<int>(form);
    EXPECT_LE(resolved, spec.max_bars) << "form " << static_cast<int>(form);
    const int diff = static_cast<int>(resolved) - static_cast<int>(spec.natural_bars);
    EXPECT_LT(diff < 0 ? -diff : diff, spec.snap_bars) << "form " << static_cast<int>(form);
  }
}

TEST(FormDirectorResolveBars, ScaleMultipliersApplyThenSnapAndClamp) {
  // Fugue: natural 44, snap 4, max 128.
  EXPECT_EQ(resolveBars(FormType::Fugue, DurationScale::Short, 0), 44);
  // Medium 2x -> 88.
  EXPECT_EQ(resolveBars(FormType::Fugue, DurationScale::Medium, 0), 88);
  // Long 3x -> 132 -> clamps to 128, then yields one snap step so it stays below Full.
  EXPECT_EQ(resolveBars(FormType::Fugue, DurationScale::Long, 0), 124);
  // Full 4x -> 176 -> clamps to 128.
  EXPECT_EQ(resolveBars(FormType::Fugue, DurationScale::Full, 0), 128);
  EXPECT_EQ(resolveBars(FormType::GoldbergVariations, DurationScale::Full, 0), 128);
}

TEST(FormDirectorResolveBars, SnapRoundsToNearestMultiple) {
  // Passacaglia snap is 8. target_bars 21 -> nearest multiple of 8 = 24.
  EXPECT_EQ(resolveBars(FormType::Passacaglia, DurationScale::Short, 21), 24);
  // target_bars 19 -> nearest multiple of 8 = 16, but min is 16 so 16.
  EXPECT_EQ(resolveBars(FormType::Passacaglia, DurationScale::Short, 19), 16);
  // target_bars 20 -> midpoint between 16 and 24, round-half-up -> 24.
  EXPECT_EQ(resolveBars(FormType::Passacaglia, DurationScale::Short, 20), 24);
}

TEST(FormDirectorResolveBars, TargetBarsOverridesScaleButStillSnapsAndClamps) {
  // target_bars > 0 ignores the scale entirely.
  EXPECT_EQ(resolveBars(FormType::Fugue, DurationScale::Full, 32), 32);
  // Override below min clamps up to min.
  EXPECT_EQ(resolveBars(FormType::Fugue, DurationScale::Short, 4), 20);
  // Override above max clamps to max.
  EXPECT_EQ(resolveBars(FormType::Fugue, DurationScale::Short, 999), 128);
  // Override snaps: Fugue snap 4, target 30 -> 32.
  EXPECT_EQ(resolveBars(FormType::Fugue, DurationScale::Short, 30), 32);
}

TEST(FormDirectorResolveBars, EveryTargetStaysClampedAndNonDecreasing) {
  for (FormType form : kAllForms) {
    const FormSpec& spec = formSpec(form);
    std::uint16_t previous = 0;
    for (std::uint32_t target = 1; target <= 65535; ++target) {
      const std::uint16_t resolved =
          resolveBars(form, DurationScale::Short, static_cast<std::uint16_t>(target));
      ASSERT_GE(resolved, spec.min_bars) << "form " << static_cast<int>(form) << " t=" << target;
      ASSERT_LE(resolved, 128) << "form " << static_cast<int>(form) << " t=" << target;
      ASSERT_GE(resolved, previous) << "form " << static_cast<int>(form) << " t=" << target;
      previous = resolved;
    }
    EXPECT_EQ(resolveBars(form, DurationScale::Short, 65534), 128);
    EXPECT_EQ(resolveBars(form, DurationScale::Short, 65535), 128);
  }
}

TEST(FormDirectorResolveBars, ScalesBelowFullDoNotSnapOntoTheCap) {
  for (FormType form : kAllForms) {
    const FormSpec& spec = formSpec(form);
    EXPECT_EQ(spec.natural_bars % spec.snap_bars, 0) << "form " << static_cast<int>(form);
    EXPECT_EQ(resolveBars(form, DurationScale::Short, 0), spec.natural_bars)
        << "form " << static_cast<int>(form);
    for (DurationScale scale : {DurationScale::Medium, DurationScale::Long}) {
      const std::uint32_t raw =
          static_cast<std::uint32_t>(spec.natural_bars) * (scale == DurationScale::Medium ? 2 : 3);
      if (raw < 128 && form != FormType::GoldbergVariations) {
        EXPECT_LT(resolveBars(form, scale, 0), 128)
            << "form " << static_cast<int>(form) << " raw=" << raw;
      }
    }
  }
}

TEST(FormDirectorResolveBars, ScalesResolveToStrictlyIncreasingLengths) {
  for (FormType form : kAllForms) {
    std::uint16_t previous = 0;
    for (DurationScale scale :
         {DurationScale::Short, DurationScale::Medium, DurationScale::Long, DurationScale::Full}) {
      const std::uint16_t resolved = resolveBars(form, scale, 0);
      EXPECT_GT(resolved, previous)
          << "form " << static_cast<int>(form) << " scale " << static_cast<int>(scale);
      previous = resolved;
    }
    EXPECT_LE(previous, 128) << "form " << static_cast<int>(form);
  }
}

// --- 3. isFormCharacterCompatible ------------------------------------------

TEST(FormDirectorCompat, ForbiddenPairs) {
  EXPECT_FALSE(isFormCharacterCompatible(FormType::ChoralePrelude, SubjectCharacter::Playful));
  EXPECT_FALSE(isFormCharacterCompatible(FormType::ChoralePrelude, SubjectCharacter::Restless));
  EXPECT_FALSE(isFormCharacterCompatible(FormType::ToccataAndFugue, SubjectCharacter::Noble));
}

TEST(FormDirectorCompat, AdmissiblePairs) {
  EXPECT_TRUE(isFormCharacterCompatible(FormType::ChoralePrelude, SubjectCharacter::Severe));
  EXPECT_TRUE(isFormCharacterCompatible(FormType::ChoralePrelude, SubjectCharacter::Noble));
  EXPECT_TRUE(isFormCharacterCompatible(FormType::ToccataAndFugue, SubjectCharacter::Severe));
  EXPECT_TRUE(isFormCharacterCompatible(FormType::ToccataAndFugue, SubjectCharacter::Playful));
  EXPECT_TRUE(isFormCharacterCompatible(FormType::Fugue, SubjectCharacter::Noble));
  EXPECT_TRUE(isFormCharacterCompatible(FormType::Fugue, SubjectCharacter::Restless));
}

// --- 4. arcPoint -----------------------------------------------------------

// For a representative cycle count, exactly one cycle is the climax and the
// density tier rises monotonically up to it.
void checkArc(std::size_t cycle_count) {
  std::size_t climax_count = 0;
  std::size_t climax_idx = 0;
  std::uint8_t prev_density = 0;
  bool first = true;
  for (std::size_t idx = 0; idx < cycle_count; ++idx) {
    const ArcPoint pt = arcPoint(idx, cycle_count);
    if (pt.is_climax) {
      ++climax_count;
      climax_idx = idx;
      EXPECT_EQ(pt.stage, ArcStage::Climax) << "cc=" << cycle_count << " idx=" << idx;
      EXPECT_EQ(pt.density_tier, 3) << "cc=" << cycle_count << " idx=" << idx;
      EXPECT_EQ(pt.velocity_tier, 3) << "cc=" << cycle_count << " idx=" << idx;
    }
    // Density never exceeds the peak tier.
    EXPECT_LE(pt.density_tier, 3);
    (void)first;
    (void)prev_density;
  }
  EXPECT_EQ(climax_count, 1u) << "cc=" << cycle_count;

  // Density must be non-decreasing on the rising limb [0, climax_idx].
  std::uint8_t running = 0;
  for (std::size_t idx = 0; idx <= climax_idx; ++idx) {
    const ArcPoint pt = arcPoint(idx, cycle_count);
    EXPECT_GE(pt.density_tier, running) << "cc=" << cycle_count << " idx=" << idx;
    running = pt.density_tier;
  }

  // Discrete short arcs round the 80% target down (4 cycles -> index 2),
  // while longer arcs still sit in the back portion of the span.
  if (cycle_count > 1) {
    EXPECT_GE(climax_idx * 100, cycle_count * 50) << "cc=" << cycle_count;
    EXPECT_LT(climax_idx, cycle_count - 1) << "cc=" << cycle_count;
  }
}

TEST(FormDirectorArc, MonotoneRiseAndSingleClimax) {
  checkArc(4);
  checkArc(8);
  checkArc(30);
}

TEST(FormDirectorArc, ClimaxNeverSitsOnTheOpeningCycle) {
  for (std::size_t cycle_count = 2; cycle_count <= 64; ++cycle_count) {
    std::size_t climax_idx = 0;
    for (std::size_t idx = 0; idx < cycle_count; ++idx) {
      if (arcPoint(idx, cycle_count).is_climax) {
        climax_idx = idx;
      }
    }
    EXPECT_GT(climax_idx, 0u) << "cc=" << cycle_count;
    EXPECT_NE(arcPoint(0, cycle_count).stage, ArcStage::Climax) << "cc=" << cycle_count;
    EXPECT_EQ(arcPoint(climax_idx, cycle_count).register_shift, 12) << "cc=" << cycle_count;
  }
}

TEST(FormDirectorArc, SingleCycleIsItsOwnClimax) {
  const ArcPoint pt = arcPoint(0, 1);
  EXPECT_TRUE(pt.is_climax);
  EXPECT_EQ(pt.stage, ArcStage::Climax);
  EXPECT_EQ(pt.density_tier, 3);
}

TEST(FormDirectorArc, Deterministic) {
  for (std::size_t cc : {1u, 2u, 5u, 16u, 32u}) {
    for (std::size_t idx = 0; idx < cc; ++idx) {
      const ArcPoint a = arcPoint(idx, cc);
      const ArcPoint b = arcPoint(idx, cc);
      EXPECT_EQ(a.stage, b.stage);
      EXPECT_EQ(a.density_tier, b.density_tier);
      EXPECT_EQ(a.register_shift, b.register_shift);
      EXPECT_EQ(a.velocity_tier, b.velocity_tier);
      EXPECT_EQ(a.is_climax, b.is_climax);
    }
  }
}

TEST(FormDirectorArc, RegisterReturnsToBaselineAtEnd) {
  // Arcs of three or more cycles reserve a final resolve cycle. A one-cycle
  // piece combines climax and close; a two-cycle piece keeps the opening off
  // the climax, so its second cycle is the climax (see below).
  for (std::size_t cc : {3u, 4u, 5u, 8u, 16u, 30u}) {
    const ArcPoint last = arcPoint(cc - 1, cc);
    EXPECT_EQ(last.stage, ArcStage::Resolve) << "cc=" << cc;
    EXPECT_FALSE(last.is_climax) << "cc=" << cc;
    EXPECT_EQ(last.register_shift, 0) << "cc=" << cc;
  }
}

TEST(FormDirectorArc, TwoCycleArcClosesOnItsClimax) {
  const ArcPoint opening = arcPoint(0, 2);
  EXPECT_FALSE(opening.is_climax);
  EXPECT_NE(opening.stage, ArcStage::Climax);
  const ArcPoint closing = arcPoint(1, 2);
  EXPECT_TRUE(closing.is_climax);
  EXPECT_EQ(closing.stage, ArcStage::Climax);
}

// --- 5. buildFormFixture end-to-end ----------------------------------------

TEST(FormDirectorBuild, AllFormsRunThroughComposerCleanly) {
  for (FormType form : kAllForms) {
    ComposeRequest req;
    req.form = form;
    req.seed = 1;
    HarnessFixture fixture;
    const FormDirectorStatus status = buildFormFixture(req, &fixture);
    ASSERT_EQ(status, FormDirectorStatus::Ok) << "form " << static_cast<int>(form);

    const ComposeResult result =
        Composer{}.run(fixture.material, fixture.harmony, fixture.voice_plan);
    EXPECT_EQ(result.validation.status, ValidationStatus::Ok) << "form " << static_cast<int>(form);
    EXPECT_TRUE(result.validation.failures.empty()) << "form " << static_cast<int>(form);
    EXPECT_FALSE(result.notes.empty()) << "form " << static_cast<int>(form);
  }
}

// The touch is declared for every form, covers every voice, and is the one
// place a character can change how the piece sounds on an instrument with no
// dynamic of its own.
TEST(FormDirectorBuild, EveryFormDeclaresATouchForEveryVoice) {
  for (FormType form : kAllForms) {
    ComposeRequest req;
    req.form = form;
    req.seed = 1;
    HarnessFixture fixture;
    ASSERT_EQ(buildFormFixture(req, &fixture), FormDirectorStatus::Ok)
        << "form " << static_cast<int>(form);
    ASSERT_EQ(fixture.articulation_plan.size(), fixture.voice_plan.num_voices)
        << "form " << static_cast<int>(form);
    for (VoiceId voice = 0; voice < fixture.voice_plan.num_voices; ++voice) {
      const auto& decl = fixture.articulation_plan[voice];
      EXPECT_EQ(decl.voice, voice) << "form " << static_cast<int>(form);
      EXPECT_EQ(decl.start_tick, 0u) << "form " << static_cast<int>(form);
      EXPECT_GT(decl.end_tick, 0u) << "form " << static_cast<int>(form);
    }
  }
}

TEST(FormDirectorBuild, CharacterChangesTheTouch) {
  const std::array<SubjectCharacter, 4> ladder = {{
      SubjectCharacter::Noble,
      SubjectCharacter::Severe,
      SubjectCharacter::Playful,
      SubjectCharacter::Restless,
  }};
  Tick previous = 0;
  for (SubjectCharacter character : ladder) {
    ComposeRequest req;
    req.form = FormType::Fugue;
    req.character = character;
    req.seed = 1;
    HarnessFixture fixture;
    ASSERT_EQ(buildFormFixture(req, &fixture), FormDirectorStatus::Ok);
    ASSERT_FALSE(fixture.articulation_plan.empty());
    const Tick separation = fixture.articulation_plan.front().separation;
    EXPECT_GT(separation, previous) << "character " << static_cast<int>(character);
    previous = separation;
  }
}

// A chorale melody is sung, so whatever the character does to the figuration
// around it, the cantus firmus stays joined.
TEST(FormDirectorBuild, CantusFirmusIsDeclaredLegato) {
  ComposeRequest req;
  req.form = FormType::ChoralePrelude;
  req.character = SubjectCharacter::Severe;
  req.seed = 1;
  HarnessFixture fixture;
  ASSERT_EQ(buildFormFixture(req, &fixture), FormDirectorStatus::Ok);

  std::array<bool, 256> sings{};
  for (const Span& span : fixture.voice_plan.spans) {
    if (span.intent == VoiceIntent::CantusFirmusCarrier) {
      sings[span.voice] = true;
    }
  }
  bool saw_cantus = false;
  bool saw_articulated = false;
  for (const auto& decl : fixture.articulation_plan) {
    if (sings[decl.voice]) {
      saw_cantus = true;
      EXPECT_EQ(decl.separation, 0u) << "voice " << static_cast<int>(decl.voice);
    } else if (decl.separation > 0) {
      saw_articulated = true;
    }
  }
  EXPECT_TRUE(saw_cantus) << "the form declares no cantus firmus carrier";
  EXPECT_TRUE(saw_articulated) << "the figuration around it must still be articulated";
}

// The touch is performance data. Declaring it must not put anything in the
// score-stage channel, which the Composer applies before validation: a release
// the vertical rules can read looks like a rest and hides simultaneities.
TEST(FormDirectorBuild, TouchStaysOutOfTheScoreStageChannel) {
  for (FormType form : kAllForms) {
    ComposeRequest req;
    req.form = form;
    req.seed = 1;
    HarnessFixture fixture;
    ASSERT_EQ(buildFormFixture(req, &fixture), FormDirectorStatus::Ok)
        << "form " << static_cast<int>(form);
    EXPECT_TRUE(fixture.material.texture_plan.articulations.empty())
        << "form " << static_cast<int>(form);

    const ComposeResult result =
        Composer{}.run(fixture.material, fixture.harmony, fixture.voice_plan);
    for (const auto& prov : result.provenance) {
      EXPECT_FALSE((prov.satisfied_rules & ruleBitMask(RuleBit::ArticulationApplied)).any())
          << "form " << static_cast<int>(form);
    }
  }
}

// The voice an installed suspension interrupts sounds its next tone where the plan says, and
// goes on without a rest except at a few sites where no motion into its next tone is clean.
TEST(FormDirectorBuild, InstalledSuspensionsRarelyRestAfterTheirResolution) {
  for (FormType form : {FormType::ChoralePrelude, FormType::TrioSonata, FormType::Passacaglia}) {
    std::size_t installed = 0;
    std::size_t rests = 0;
    for (bool minor : {false, true}) {
      for (std::uint32_t seed = 1; seed <= 16; ++seed) {
        ComposeRequest req;
        req.form = form;
        req.is_minor = minor;
        req.seed = seed;
        HarnessFixture fixture;
        ASSERT_EQ(buildFormFixture(req, &fixture), FormDirectorStatus::Ok);
        const ComposeResult result =
            Composer{}.run(fixture.material, fixture.harmony, fixture.voice_plan);
        for (const SuspensionPattern& pattern : fixture.material.suspension_patterns) {
          if (pattern.resume_tick == 0)
            continue;
          ++installed;
          rests += pattern.release_tick < pattern.resume_tick ? 1 : 0;
          const Tick two_beats = pattern.resolution_tick + 2 * kTicksPerBeat;
          Tick resolution_end = 0;
          Tick sounding = 0;  // ticks of the two beats from the resolution on that sound.
          bool resumed = false;
          for (const NoteEvent& note : result.notes) {
            if (note.voice != pattern.voice)
              continue;
            if (note.start_tick == pattern.resolution_tick)
              resolution_end = note.start_tick + note.duration;
            resumed = resumed || note.start_tick == pattern.resume_tick;
            const Tick from = std::max(note.start_tick, pattern.resolution_tick);
            const Tick until = std::min(note.start_tick + note.duration, two_beats);
            sounding += until > from ? until - from : 0;
          }
          const auto where = [&]() {
            return ::testing::Message()
                   << "form=" << static_cast<int>(form) << " minor=" << minor << " seed=" << seed
                   << " resolution tick " << pattern.resolution_tick;
          };
          EXPECT_EQ(resolution_end, pattern.release_tick) << where();
          EXPECT_GE(pattern.release_tick, pattern.resolution_tick + kTicksPerBeat) << where();
          EXPECT_TRUE(resumed) << where();
          if (pattern.release_tick == pattern.resume_tick) {
            EXPECT_EQ(sounding, 2 * kTicksPerBeat) << where();
          }
        }
      }
    }
    EXPECT_GT(installed, 0u) << "form=" << static_cast<int>(form);
    EXPECT_LE(rests * 10, installed) << "form=" << static_cast<int>(form);
  }
}

TEST(FormDirectorBuild, PassacagliaMiddleVoiceLeavesNoShortGapBeforeTheFinalBar) {
  for (bool minor : {false, true}) {
    for (std::uint32_t seed = 1; seed <= 16; ++seed) {
      ComposeRequest req;
      req.form = FormType::Passacaglia;
      req.is_minor = minor;
      req.seed = seed;
      HarnessFixture fixture;
      ASSERT_EQ(buildFormFixture(req, &fixture), FormDirectorStatus::Ok);
      const ComposeResult result =
          Composer{}.run(fixture.material, fixture.harmony, fixture.voice_plan);
      Tick final_bar = 0;
      for (const NoteEvent& note : result.notes)
        final_bar = std::max(final_bar, note.start_tick + note.duration);
      final_bar -= 3 * kTicksPerBeat;
      Tick sounds_until = 0;
      for (const NoteEvent& note : result.notes) {
        if (note.voice == 1 && note.start_tick < final_bar)
          sounds_until = std::max(sounds_until, note.start_tick + note.duration);
      }
      EXPECT_TRUE(sounds_until >= final_bar || sounds_until + kTicksPerBeat <= final_bar)
          << "minor=" << minor << " seed=" << seed << " gap " << final_bar - sounds_until;
    }
  }
}

// The line reaches an installed suspension without a perfect-motion fault, and the design taken
// does not carry the bass below its lowest tone elsewhere in the piece. The first design of each
// trio is faulted and a later one of the same bar is not. The two chorales carry several figures
// each, in the key and mode the shipped sweeps reach only from longer seed lists.
TEST(FormDirectorBuild, InstalledSuspensionIsReachedWithoutAPerfectMotionFault) {
  struct Piece {
    FormType form;
    SubjectCharacter character;
    Key tonic;
    int bars;
    std::uint32_t seed;
    std::size_t installed;
  };
  const std::array<Piece, 5> pieces = {{
      {FormType::TrioSonata, SubjectCharacter::Playful, Key::E, 64, 4, 1},
      {FormType::TrioSonata, SubjectCharacter::Restless, Key::E, 64, 4, 1},
      {FormType::TrioSonata, SubjectCharacter::Restless, Key::E, 32, 4, 1},
      {FormType::ChoralePrelude, SubjectCharacter::Severe, Key::C, 48, 12, 3},
      {FormType::ChoralePrelude, SubjectCharacter::Severe, Key::C, 64, 12, 2},
  }};
  for (const Piece& piece : pieces) {
    ComposeRequest req;
    req.form = piece.form;
    req.character = piece.character;
    req.tonic = piece.tonic;
    req.is_minor = true;
    req.target_bars = piece.bars;
    req.seed = piece.seed;
    HarnessFixture fixture;
    ASSERT_EQ(buildFormFixture(req, &fixture), FormDirectorStatus::Ok);
    const ComposeResult result =
        Composer{}.run(fixture.material, fixture.harmony, fixture.voice_plan);
    std::size_t installed = 0;
    for (const SuspensionPattern& pattern : fixture.material.suspension_patterns) {
      if (pattern.resume_tick == 0)
        continue;
      ++installed;
      const int before = latestPitchBefore(result.notes, pattern.voice, pattern.preparation_tick);
      int lowest_elsewhere = 127;
      for (const NoteEvent& note : result.notes) {
        if (note.voice == 2 && (note.start_tick + note.duration <= pattern.preparation_tick ||
                                note.start_tick >= pattern.resolution_tick))
          lowest_elsewhere = std::min(lowest_elsewhere, static_cast<int>(note.pitch));
      }
      EXPECT_GE(latestPitchBefore(result.notes, 2, pattern.preparation_tick + 1), lowest_elsewhere)
          << "form=" << static_cast<int>(piece.form) << " bars=" << piece.bars;
      for (VoiceId voice = 0; voice < 3; ++voice) {
        if (voice == pattern.voice)
          continue;
        EXPECT_EQ(
            perfectMotionRank(before, pattern.preparation_pitch,
                              latestPitchBefore(result.notes, voice, pattern.preparation_tick),
                              latestPitchBefore(result.notes, voice, pattern.preparation_tick + 1)),
            kMotionRankClean)
            << "form=" << static_cast<int>(piece.form) << " bars=" << piece.bars
            << " voice=" << static_cast<int>(voice);
      }
    }
    EXPECT_EQ(installed, piece.installed)
        << "form=" << static_cast<int>(piece.form) << " bars=" << piece.bars;
  }
}

struct ClosingBar {
  Key tonic;
  bool is_minor;
  int bars;
  std::uint32_t seed;
  int bar;  ///< Zero-based.
};

HarnessFixture severeChorale(const ClosingBar& site) {
  ComposeRequest req;
  req.form = FormType::ChoralePrelude;
  req.character = SubjectCharacter::Severe;
  req.tonic = site.tonic;
  req.is_minor = site.is_minor;
  req.target_bars = site.bars;
  req.seed = site.seed;
  HarnessFixture fixture;
  EXPECT_EQ(buildFormFixture(req, &fixture), FormDirectorStatus::Ok);
  return fixture;
}

std::string siteName(const ClosingBar& site) {
  return "tonic " + std::to_string(static_cast<int>(site.tonic)) +
         (site.is_minor ? " minor" : " major") + " bars " + std::to_string(site.bars) + " seed " +
         std::to_string(site.seed) + " bar " + std::to_string(site.bar + 1);
}

// A last phrase end the draw passed over takes its figure where the figuration would otherwise
// strike a dissonance on the beat before it; another bar of the close takes one where a fourth
// would be left standing over the bass. Each is a prepared suspension resolved down by step.
TEST(FormDirectorBuild, ChoraleCloseTakesAFigureWhereTheTextureCannotBeCleared) {
  const std::array<ClosingBar, 7> sites = {{
      {Key::A, false, 64, 3, 62},
      {Key::A, false, 64, 15, 62},
      {Key::Cs, false, 32, 7, 30},
      {Key::A, true, 32, 15, 30},
      {Key::Cs, true, 64, 7, 62},
      {Key::F, true, 32, 11, 30},
      {Key::D, false, 48, 14, 44},
  }};
  std::size_t examined = 0;
  for (const ClosingBar& site : sites) {
    const HarnessFixture fixture = severeChorale(site);
    const Tick head = static_cast<Tick>(site.bar) * kTicksPerBar;
    for (const SuspensionPattern& pattern : fixture.material.suspension_patterns) {
      if (pattern.suspension_tick != head || pattern.resume_tick == 0)
        continue;
      ++examined;
      const int fall =
          static_cast<int>(pattern.suspension_pitch) - static_cast<int>(pattern.resolution_pitch);
      EXPECT_EQ(pattern.preparation_tick, head - kTicksPerBeat) << siteName(site);
      EXPECT_EQ(pattern.preparation_pitch, pattern.suspension_pitch) << siteName(site);
      EXPECT_TRUE(fall == 1 || fall == 2) << siteName(site);
    }
  }
  EXPECT_EQ(examined, sites.size());
}

// A figure that would arrive or depart by a perfect-motion fault, or that fits over no bass the
// bar admits, is not laid: the fourth stays and the bar keeps its figuration.
TEST(FormDirectorBuild, ChoraleCloseKeepsAFourthNoFigureCanCover) {
  enum class Refusal { kDeparture, kArrival, kNoFigure };
  const std::array<std::pair<ClosingBar, Refusal>, 10> sites = {{
      {{Key::B, false, 128, 5, 125}, Refusal::kDeparture},
      {{Key::D, false, 48, 2, 41}, Refusal::kDeparture},
      {{Key::B, false, 32, 5, 29}, Refusal::kArrival},
      {{Key::Bb, false, 128, 10, 121}, Refusal::kArrival},
      {{Key::D, false, 32, 14, 25}, Refusal::kArrival},
      {{Key::Fs, false, 64, 6, 57}, Refusal::kArrival},
      {{Key::B, true, 128, 5, 125}, Refusal::kNoFigure},
      {{Key::B, true, 32, 5, 29}, Refusal::kNoFigure},
      {{Key::Bb, true, 128, 10, 121}, Refusal::kNoFigure},
      {{Key::Eb, true, 48, 9, 45}, Refusal::kNoFigure},
  }};
  std::array<std::size_t, 3> refused{};
  for (const auto& [site, reason] : sites) {
    const HarnessFixture fixture = severeChorale(site);
    const Tick head = static_cast<Tick>(site.bar) * kTicksPerBar;
    const std::vector<SuspensionPattern>& patterns = fixture.material.suspension_patterns;
    EXPECT_TRUE(std::none_of(patterns.begin(), patterns.end(), [&](const SuspensionPattern& one) {
      return one.suspension_tick == head;
    })) << siteName(site);

    const std::vector<MaterialNote>& bass = fixture.material.trio_voices.front().notes;
    const std::vector<MaterialNote>& cantus = fixture.material.cf_embellished;
    const std::vector<MaterialNote>& top = fixture.material.figuration_sections.front().notes;
    const Tick preparation = head - kTicksPerBeat;
    const Tick resolution = head + kTicksPerBeat;
    const Tick departure = resolution + kTicksPerBeat;
    const int held = soundingMaterialPitch(bass, head);
    const int cantus_prep = soundingMaterialPitch(cantus, preparation);
    EXPECT_EQ(soundingMaterialPitch(bass, preparation), held) << siteName(site);
    EXPECT_EQ((cantus_prep - held) % 12, 5) << siteName(site);

    const bool departs_clean =
        perfectMotionRank(held, soundingMaterialPitch(bass, departure),
                          soundingMaterialPitch(cantus, departure - 1),
                          soundingMaterialPitch(cantus, departure)) == kMotionRankClean;
    const auto chord_at = [&](Tick tick) {
      const ChordEvent* chord = rule_helpers::chordAt(fixture.harmony, tick);
      return detail::ChordSpec{chord->root_pc, chord->quality == ChordQuality::Minor};
    };
    const detail::ChordSpec before = chord_at(preparation);
    const detail::ChordSpec after = chord_at(head);
    const detail::Mode mode = site.is_minor ? detail::Mode::Minor : detail::Mode::Major;
    const int cantus_head = soundingMaterialPitch(cantus, head);
    const int cantus_res = soundingMaterialPitch(cantus, resolution);
    const int band_hi =
        std::max({soundingMaterialPitch(top, preparation), soundingMaterialPitch(top, head),
                  soundingMaterialPitch(top, resolution)}) +
        5;
    std::size_t designs = 0;
    for (int tone = 36; tone < cantus_prep; ++tone) {
      if (!detail::inScale(tone, mode, &before) ||
          !rule_helpers::isConsonantAboveBass(static_cast<std::uint8_t>(cantus_prep),
                                              static_cast<std::uint8_t>(tone)))
        continue;
      for (const SuspensionType type :
           {SuspensionType::Sus7_6, SuspensionType::Sus4_3, SuspensionType::Sus9_8}) {
        SuspensionPattern pattern;
        designs +=
            designUpperSuspension(
                type, preparation, head, resolution, /*voice=*/0, static_cast<std::uint8_t>(tone),
                static_cast<std::uint8_t>(held), static_cast<std::uint8_t>(held),
                static_cast<std::uint8_t>(cantus_prep), static_cast<std::uint8_t>(cantus_head),
                static_cast<std::uint8_t>(cantus_res),
                std::max({tone, held, cantus_prep, cantus_head, cantus_res}) + 1, band_hi, mode,
                &pattern, &after, &before)
                ? 1
                : 0;
      }
    }
    EXPECT_EQ(departs_clean, reason != Refusal::kDeparture) << siteName(site);
    if (reason != Refusal::kDeparture)
      EXPECT_EQ(designs > 0, reason == Refusal::kArrival) << siteName(site);
    ++refused[static_cast<std::size_t>(reason)];
  }
  EXPECT_EQ(refused, (std::array<std::size_t, 3>{2, 4, 4}));
}

// Compose every shipped request of `form` over sixteen seeds and hand each piece to `visit`.
template <typename Visit>
void forEachShippedPiece(FormType form, Visit&& visit) {
  test::ShippedSurface slice;
  slice.forms = {form};
  for (const test::ShippedCell& cell : test::shippedRequestCells(slice)) {
    SCOPED_TRACE(test::cellName(cell));
    HarnessFixture fixture;
    ASSERT_EQ(buildFormFixture(cell.request, &fixture), FormDirectorStatus::Ok);
    const ComposeResult result =
        Composer{}.run(fixture.material, fixture.harmony, fixture.voice_plan);
    ASSERT_EQ(result.validation.status, ValidationStatus::Ok);
    visit(fixture, result);
  }
}

// The bass under the arrival at an installed suspension is no lower than its lowest tone
// elsewhere in the piece.
TEST(FormDirectorBuild, InstalledSuspensionsDoNotLowerTheBass) {
  for (FormType form : {FormType::ChoralePrelude, FormType::TrioSonata}) {
    std::size_t installed = 0;
    forEachShippedPiece(form, [&](const HarnessFixture& fixture, const ComposeResult& result) {
      for (const SuspensionPattern& pattern : fixture.material.suspension_patterns) {
        if (pattern.resume_tick == 0)
          continue;
        ++installed;
        const Tick arrival = pattern.preparation_tick;
        int lowest_elsewhere = 127;
        for (const NoteEvent& note : result.notes) {
          if (note.voice == 2 && (note.start_tick + note.duration <= arrival ||
                                  note.start_tick >= pattern.resolution_tick))
            lowest_elsewhere = std::min(lowest_elsewhere, static_cast<int>(note.pitch));
        }
        EXPECT_GE(latestPitchBefore(result.notes, 2, arrival + 1), lowest_elsewhere)
            << "tick " << arrival;
      }
    });
    EXPECT_GT(installed, 0u) << "form " << static_cast<int>(form);
  }
}

// The middle manual crosses the closing region without a hidden perfect against the pedal, where
// the only clean tone lies above its usual band but no higher than the line itself goes.
TEST(FormDirectorBuild, TrioMiddleVoiceClearsThePedalAboveItsBand) {
  for (SubjectCharacter character : {SubjectCharacter::Playful, SubjectCharacter::Restless}) {
    ComposeRequest req;
    req.form = FormType::TrioSonata;
    req.character = character;
    req.tonic = Key::A;
    req.is_minor = true;
    req.target_bars = 48;
    req.seed = 3;
    HarnessFixture fixture;
    ASSERT_EQ(buildFormFixture(req, &fixture), FormDirectorStatus::Ok);
    const ComposeResult result =
        Composer{}.run(fixture.material, fixture.harmony, fixture.voice_plan);
    const Tick approach = 45 * kTicksPerBar + 3 * kTicksPerBeat;
    EXPECT_EQ(perfectMotionRank(latestPitchBefore(result.notes, 1, approach),
                                latestPitchBefore(result.notes, 1, approach + 1),
                                latestPitchBefore(result.notes, 2, approach),
                                latestPitchBefore(result.notes, 2, approach + 1)),
              kMotionRankClean);
  }
}

// Where no clean tone is in reach the middle manual keeps its battuta over the pedal; a hidden
// octave above its band is no better.
TEST(FormDirectorBuild, TrioMiddleVoiceLeavesItsBandOnlyForACleanTone) {
  ComposeRequest req;
  req.form = FormType::TrioSonata;
  req.character = SubjectCharacter::Severe;
  req.tonic = Key::Fs;
  req.target_bars = 48;
  req.seed = 6;
  HarnessFixture fixture;
  ASSERT_EQ(buildFormFixture(req, &fixture), FormDirectorStatus::Ok);
  const ComposeResult result =
      Composer{}.run(fixture.material, fixture.harmony, fixture.voice_plan);
  const Tick downbeat = 23 * kTicksPerBar;
  EXPECT_NE(perfectMotionRank(latestPitchBefore(result.notes, 1, downbeat),
                              latestPitchBefore(result.notes, 1, downbeat + 1),
                              latestPitchBefore(result.notes, 2, downbeat),
                              latestPitchBefore(result.notes, 2, downbeat + 1)),
            kMotionRankHidden);
}

TEST(FormDirectorBuild, CadentialSuspensionsShipInThreeTargetForms) {
  bool saw_four_three = false;
  bool saw_seven_six = false;
  for (FormType form : {FormType::ChoralePrelude, FormType::TrioSonata, FormType::Passacaglia}) {
    std::size_t form_carried = 0;
    std::size_t held_in_place = 0;
    std::size_t displaced = 0;
    for (bool minor : {false, true}) {
      for (std::uint32_t seed : {1u, 2u, 3u, 42u}) {
        ComposeRequest req;
        req.form = form;
        req.is_minor = minor;
        req.seed = seed;
        HarnessFixture fixture;
        ASSERT_EQ(buildFormFixture(req, &fixture), FormDirectorStatus::Ok)
            << "form=" << static_cast<int>(form) << " minor=" << minor << " seed=" << seed;
        // A ground form states the cadential figure once per cycle, so the
        // count is a property of the form's length rather than a contract.
        // What is contracted is that every declared suspension is a well-formed
        // one: a check that reads only the first stops seeing the rest.
        // Which phrase ends of the chorale carry one is drawn, so a single piece may have none.
        const bool drawn = form == FormType::ChoralePrelude;
        ASSERT_TRUE(drawn || !fixture.material.suspension_patterns.empty())
            << "form=" << static_cast<int>(form) << " minor=" << minor << " seed=" << seed;
        std::size_t carried = 0;
        for (const SuspensionPattern& pattern : fixture.material.suspension_patterns) {
          // A second becomes a third only under a held bass, and only the chorale holds its bass.
          EXPECT_EQ(pattern.type == SuspensionType::Sus2_3, drawn && pattern.voice == 2)
              << "form=" << static_cast<int>(form) << " suspension tick "
              << pattern.suspension_tick;
          saw_four_three = saw_four_three || pattern.type == SuspensionType::Sus4_3;
          saw_seven_six = saw_seven_six || pattern.type == SuspensionType::Sus7_6;
          EXPECT_LT(static_cast<int>(
                        rule_helpers::metricalStrengthAt(fixture.harmony, pattern.suspension_tick)),
                    static_cast<int>(rule_helpers::metricalStrengthAt(fixture.harmony,
                                                                      pattern.preparation_tick)));
          const bool carrier = std::any_of(fixture.voice_plan.spans.begin(),
                                           fixture.voice_plan.spans.end(), [&](const Span& span) {
                                             return span.intent == VoiceIntent::SuspensionCarrier &&
                                                    span.voice == pattern.voice &&
                                                    span.start_tick == pattern.preparation_tick;
                                           });
          carried += carrier ? 1 : 0;
          if (carrier)
            continue;
          // Every other one is a tone the written line holds in place.
          ++held_in_place;
          EXPECT_EQ(pattern.preparation_pitch, pattern.suspension_pitch)
              << "suspension tick " << pattern.suspension_tick;
          // In a trio one of the two manuals holds it.
          if (form == FormType::TrioSonata) {
            EXPECT_NE(pattern.voice, 2) << "suspension tick " << pattern.suspension_tick;
            EXPECT_TRUE(std::any_of(fixture.voice_plan.spans.begin(),
                                    fixture.voice_plan.spans.end(),
                                    [&](const Span& span) {
                                      return span.intent == VoiceIntent::TrioVoiceCarrier &&
                                             span.voice == pattern.voice &&
                                             span.start_tick <= pattern.preparation_tick &&
                                             pattern.resolution_tick < span.end_tick;
                                    }))
                << "suspension tick " << pattern.suspension_tick;
            continue;
          }
          // Otherwise it is a delayed resolution: over a bar head by a passacaglia's upper voice,
          // over a bar head or half bar in a chorale, never by its cantus.
          const Tick bar_ticks = static_cast<Tick>(fixture.ts_numerator) * kTicksPerBeat;
          EXPECT_NE(pattern.voice, drawn ? 1 : 2) << "suspension tick " << pattern.suspension_tick;
          EXPECT_EQ(pattern.suspension_tick % (drawn ? bar_ticks / 2 : bar_ticks), 0u)
              << "suspension tick " << pattern.suspension_tick;
          EXPECT_GE(pattern.resolution_tick - pattern.suspension_tick, kTicksPerBeat / 2)
              << "suspension tick " << pattern.suspension_tick;
        }
        form_carried += carried;
        EXPECT_TRUE(drawn || carried > 0)
            << "form=" << static_cast<int>(form) << " minor=" << minor << " seed=" << seed
            << ": no cadential carrier suspension";

        ComposeResult result =
            Composer{}.run(fixture.material, fixture.harmony, fixture.voice_plan);
        ASSERT_EQ(result.validation.status, ValidationStatus::Ok)
            << "form=" << static_cast<int>(form) << " minor=" << minor << " seed=" << seed
            << " first="
            << (result.validation.failures.empty() ? ""
                                                   : result.validation.failures.front().rule_id);
        // Every one of them carries its own preparation and resolution bits --
        // an interior cycle's figure is the same figure the close states.
        std::size_t resolution_index = result.notes.size();
        const VoiceOnsetIndex sounding(result.notes);
        for (const SuspensionPattern& pattern : fixture.material.suspension_patterns) {
          if (pattern.type == SuspensionType::Sus2_3) {
            const DeclaredSuspensionReading reading = test::declaredReading(sounding, pattern);
            const int second = reading.lowest_other_at_suspension - reading.held_pitch;
            const int third = reading.lowest_other_at_resolution - reading.resolution_pitch;
            const int step = reading.held_pitch - reading.resolution_pitch;
            const std::string where = "suspension tick " + std::to_string(pattern.suspension_tick);
            EXPECT_TRUE(second > 0 && (second % 12 == 1 || second % 12 == 2)) << where;
            EXPECT_TRUE(third > 0 && (third % 12 == 3 || third % 12 == 4)) << where;
            EXPECT_TRUE(step == 1 || step == 2) << where << ": the bass resolves down by step";
          }
          bool prepared = false;
          bool resolved = false;
          for (std::size_t i = 0; i < result.notes.size(); ++i) {
            if (result.notes[i].voice != pattern.voice)
              continue;
            if (result.notes[i].start_tick == pattern.preparation_tick)
              prepared = (result.provenance[i].satisfied_rules &
                          ruleBitMask(RuleBit::SuspensionPrepared)) != 0;
            if (result.notes[i].start_tick == pattern.resolution_tick) {
              resolved = (result.provenance[i].satisfied_rules &
                          ruleBitMask(RuleBit::SuspensionResolved)) != 0;
              if (&pattern == &fixture.material.suspension_patterns.front())
                resolution_index = i;
            }
          }
          EXPECT_TRUE(prepared) << "suspension_tick=" << pattern.suspension_tick;
          EXPECT_TRUE(resolved) << "suspension_tick=" << pattern.suspension_tick;
        }

        if (fixture.material.suspension_patterns.empty())
          continue;
        // Displacing one resolution has to be caught, which needs a single
        // concrete note: the first pattern's is the one mutated here.
        ASSERT_LT(resolution_index, result.notes.size());
        ++displaced;
        result.notes[resolution_index].pitch =
            static_cast<std::uint8_t>(result.notes[resolution_index].pitch + 3);
        const ValidationReport mutated = Validator{}.validate(result.notes, result.provenance,
                                                              fixture.harmony, fixture.material);
        EXPECT_TRUE(std::any_of(mutated.failures.begin(), mutated.failures.end(),
                                [](const ValidationFailure& failure) {
                                  return failure.rule_id == "suspension_interval" ||
                                         failure.rule_id == "suspension_resolution_step_down";
                                }));
      }
    }
    EXPECT_GT(form_carried, 0u) << "form=" << static_cast<int>(form);
    EXPECT_GT(held_in_place, 0u) << "form=" << static_cast<int>(form);
    EXPECT_GT(displaced, 0u) << "form=" << static_cast<int>(form);
  }
  EXPECT_TRUE(saw_four_three);
  EXPECT_TRUE(saw_seven_six);
}

TEST(FormDirectorBuild, MeterStampedFromFormSpec) {
  ComposeRequest req;
  req.form = FormType::Passacaglia;
  req.seed = 1;
  HarnessFixture fixture;
  ASSERT_EQ(buildFormFixture(req, &fixture), FormDirectorStatus::Ok);
  EXPECT_EQ(fixture.ts_numerator, 3);
  EXPECT_EQ(fixture.ts_denominator, 4);
  EXPECT_EQ(fixture.harmony.meter_profile, MeterProfile::StandardTriple);

  ComposeRequest chaconne_request;
  chaconne_request.form = FormType::Chaconne;
  chaconne_request.seed = 1;
  HarnessFixture chaconne_fixture;
  ASSERT_EQ(buildFormFixture(chaconne_request, &chaconne_fixture), FormDirectorStatus::Ok);
  EXPECT_EQ(chaconne_fixture.harmony.meter_profile, MeterProfile::SarabandeTriple);

  ComposeRequest req4;
  req4.form = FormType::Fugue;
  req4.seed = 1;
  HarnessFixture fixture4;
  ASSERT_EQ(buildFormFixture(req4, &fixture4), FormDirectorStatus::Ok);
  EXPECT_EQ(fixture4.ts_numerator, 4);
  EXPECT_EQ(fixture4.ts_denominator, 4);
}

TEST(FormDirectorBuild, IncompatibleCharacterIsRejectedWithoutTouchingOut) {
  ComposeRequest req;
  req.form = FormType::ChoralePrelude;
  req.character = SubjectCharacter::Playful;
  req.seed = 1;

  HarnessFixture fixture;
  fixture.ts_numerator = 7;  // sentinel: must stay untouched on failure
  const FormDirectorStatus status = buildFormFixture(req, &fixture);
  EXPECT_EQ(status, FormDirectorStatus::IncompatibleCharacter);
  EXPECT_EQ(fixture.ts_numerator, 7);
}

TEST(FormDirectorBuild, NullOutIsRejected) {
  ComposeRequest req;
  req.form = FormType::Fugue;
  EXPECT_EQ(buildFormFixture(req, nullptr), FormDirectorStatus::UnknownForm);
}

// --- 6. Free-counterpoint opt-in toggle ------------------------------------

// Off (the default) leaves every span intent exactly as the form builder
// emitted it: no span is reclassified, so the fixture is the byte-stable
// carrier-assembly result.
TEST(FormDirectorFreeCounterpoint, OffLeavesIntentsUntouched) {
  ComposeRequest req;
  req.form = FormType::Passacaglia;
  req.seed = 1;
  ASSERT_FALSE(req.enable_free_counterpoint);

  HarnessFixture fixture;
  ASSERT_EQ(buildFormFixture(req, &fixture), FormDirectorStatus::Ok);

  std::size_t trio_carriers = 0;
  for (const Span& span : fixture.voice_plan.spans) {
    EXPECT_NE(span.intent, VoiceIntent::SequentialCounterline)
        << "no span should be opened to the search when the toggle is off";
    if (span.intent == VoiceIntent::TrioVoiceCarrier)
      ++trio_carriers;
  }
  EXPECT_GT(trio_carriers, 0u) << "this form must carry an inner voice for the on-case to exercise";
}

// On reclassifies exactly the TrioVoiceCarrier inner voices to the scored
// search intent; thematic carriers (ground, variation) keep their intent.
TEST(FormDirectorFreeCounterpoint, OnReroutesInnerVoiceToSearch) {
  ComposeRequest off_req;
  off_req.form = FormType::Passacaglia;
  off_req.seed = 1;
  HarnessFixture off_fx;
  ASSERT_EQ(buildFormFixture(off_req, &off_fx), FormDirectorStatus::Ok);

  ComposeRequest on_req = off_req;
  on_req.enable_free_counterpoint = true;
  HarnessFixture on_fx;
  ASSERT_EQ(buildFormFixture(on_req, &on_fx), FormDirectorStatus::Ok);

  ASSERT_EQ(off_fx.voice_plan.spans.size(), on_fx.voice_plan.spans.size());
  std::size_t rerouted = 0;
  for (std::size_t i = 0; i < off_fx.voice_plan.spans.size(); ++i) {
    const VoiceIntent before = off_fx.voice_plan.spans[i].intent;
    const VoiceIntent after = on_fx.voice_plan.spans[i].intent;
    if (before == VoiceIntent::TrioVoiceCarrier && off_fx.voice_plan.spans[i].voice == 1) {
      EXPECT_EQ(after, VoiceIntent::SequentialCounterline);
      ++rerouted;
    } else {
      EXPECT_EQ(after, before) << "only TrioVoiceCarrier spans may be reclassified";
    }
  }
  EXPECT_GT(rerouted, 0u);
}

// After the reroute every pattern left on the searched voice has a SuspensionCarrier
// span to synthesize it, the patterns of every other voice are untouched, and the
// searched voice did declare holds no carrier span starts (delayed resolutions).
TEST(FormDirectorFreeCounterpoint, KeepsOnlyPatternsASuspensionCarrierStillSynthesizes) {
  constexpr VoiceId kSearchedVoice = 1;
  const auto carrierStartsAt = [](const HarnessFixture& fx, const SuspensionPattern& pattern) {
    return std::any_of(
        fx.voice_plan.spans.begin(), fx.voice_plan.spans.end(), [&](const Span& span) {
          return span.intent == VoiceIntent::SuspensionCarrier && span.voice == pattern.voice &&
                 span.start_tick == pattern.preparation_tick;
        });
  };
  const auto fields = [](const SuspensionPattern& pattern) {
    return std::make_tuple(pattern.type, pattern.preparation_tick, pattern.suspension_tick,
                           pattern.resolution_tick, pattern.preparation_pitch,
                           pattern.suspension_pitch, pattern.resolution_pitch, pattern.voice);
  };
  const auto otherVoices = [&](const HarnessFixture& fx) {
    std::vector<decltype(fields(SuspensionPattern{}))> out;
    for (const SuspensionPattern& pattern : fx.material.suspension_patterns) {
      if (pattern.voice != kSearchedVoice)
        out.push_back(fields(pattern));
    }
    return out;
  };
  std::size_t off_delayed = 0;
  std::size_t on_surviving = 0;
  for (bool minor : {false, true}) {
    for (std::uint32_t seed = 1; seed <= 8; ++seed) {
      SCOPED_TRACE(::testing::Message() << "seed " << seed << (minor ? " minor" : " major"));
      ComposeRequest req;
      req.form = FormType::Passacaglia;
      req.is_minor = minor;
      req.seed = seed;
      HarnessFixture off_fx;
      ASSERT_EQ(buildFormFixture(req, &off_fx), FormDirectorStatus::Ok);
      req.enable_free_counterpoint = true;
      HarnessFixture on_fx;
      ASSERT_EQ(buildFormFixture(req, &on_fx), FormDirectorStatus::Ok);
      for (const SuspensionPattern& pattern : off_fx.material.suspension_patterns) {
        if (pattern.voice == kSearchedVoice && !carrierStartsAt(off_fx, pattern))
          ++off_delayed;
      }
      on_surviving += on_fx.material.suspension_patterns.size();
      for (const SuspensionPattern& pattern : on_fx.material.suspension_patterns) {
        if (pattern.voice != kSearchedVoice)
          continue;
        bool carried = false;
        for (const Span& span : on_fx.voice_plan.spans) {
          carried = carried ||
                    (span.intent == VoiceIntent::SuspensionCarrier && span.voice == pattern.voice &&
                     span.start_tick <= pattern.preparation_tick &&
                     span.end_tick > pattern.resolution_tick);
        }
        EXPECT_TRUE(carried) << "suspension tick " << pattern.suspension_tick;
      }
      EXPECT_EQ(otherVoices(on_fx), otherVoices(off_fx));
    }
  }
  EXPECT_GT(off_delayed, 0u) << "no searched-voice delayed resolution in the sweep";
  EXPECT_GT(on_surviving, 0u) << "free counterpoint left no declared pattern";
}

TEST(FormDirectorFreeCounterpoint, FormsWithoutAnEligibleSecondaryVoiceAreRejected) {
  for (FormType form : kAllForms) {
    if (form == FormType::Passacaglia)
      continue;
    ComposeRequest req;
    req.form = form;
    req.seed = 1;
    req.enable_free_counterpoint = true;
    HarnessFixture fixture;
    fixture.ts_numerator = 7;  // Failure must not publish a partial fixture.
    EXPECT_EQ(buildFormFixture(req, &fixture), FormDirectorStatus::FreeCounterpointUnavailable)
        << "form " << static_cast<int>(form);
    EXPECT_EQ(fixture.ts_numerator, 7);
  }
}

TEST(FormDirectorKey, ResolvedOffsetMatchesKeyTranspositionForEveryTonic) {
  for (int idx = 0; idx < 12; ++idx) {
    ComposeRequest request;
    request.tonic = static_cast<Key>(idx);
    EXPECT_EQ(resolveRequest(request).key_transposition_semitones,
              keyTranspositionSemitones(request.tonic))
        << "tonic " << idx;
  }
  ComposeRequest sharp_request;
  sharp_request.tonic = Key::Fs;
  EXPECT_EQ(resolveRequest(sharp_request).key_transposition_semitones, 6);
  ComposeRequest g_request;
  g_request.tonic = Key::G;
  EXPECT_EQ(resolveRequest(g_request).key_transposition_semitones, -5);
}

TEST(FormDirectorResolve, ResolvedRequestCarriesTheRequestedForm) {
  for (FormType form : kAllForms) {
    ComposeRequest request;
    request.form = form;
    EXPECT_EQ(resolveRequest(request).form, form) << "form " << static_cast<int>(form);
  }
}

TEST(FormDirectorKey, DefaultRequestHasNoKeyOffset) {
  const ComposeRequest request;
  EXPECT_EQ(request.tonic, Key::C);
  EXPECT_EQ(resolveRequest(request).key_transposition_semitones, 0);
}

}  // namespace
}  // namespace bach::composer
