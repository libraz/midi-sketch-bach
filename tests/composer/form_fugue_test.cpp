// Fugue and PreludeAndFugue form-builder tests.
//
// These cover the two dedicated builders in form_fugue.cpp (buildFugueForm /
// buildPreludeAndFugueForm), driven through the form-director entry point
// (buildFormFixture) and the full Composer pipeline. The builders assemble
// all-Material verbatim carriers confined to disjoint per-voice register bands
// (V0 highest, V2 lowest), so the only inter-voice rule that can fire is
// voice_crossing; every fixture must validate clean.
//
// Coverage:
//   - both forms validate Ok and are deterministic across
//     seeds {1,5,42,99} x {Major,Minor} x bars {16, natural, 64, 128}.
//   - fugue exposition has three staggered entries (V0, then V1 at the answer
//     band, then V2 at the third-entry band), and each voice's first sound
//     inside the exposition is its own subject/answer statement.
//   - the V0 subject melody equals the selected catalog slot.
//   - a stretto is present in the climax cycle of most seeds (two overlapping
//     subject statements <= 2 bars apart), and never sounds a true parallel.
//   - the final bars cadence on the tonic (Picardy when minor + even seed).
//   - the middle-entry related-key degrees follow the rotation table.
//   - P&F: the prelude region has no subject statements, the fugue region
//     opens with the three-entry exposition at the section boundary, and every
//     prelude bar's downbeat figuration note is a chord tone.

#include "composer/form_fugue.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "beat_treatment_test_util.h"
#include "composer/character_profile.h"
#include "composer/chord_voicing.h"
#include "composer/composer.h"
#include "composer/figuration.h"
#include "composer/figuration_palette.h"
#include "composer/form_director.h"
#include "composer/harmonic_plan.h"
#include "composer/harness_fixture.h"
#include "composer/material.h"
#include "composer/minor_material.h"
#include "composer/motif_ops.h"
#include "composer/ornament_pass.h"
#include "composer/rule_helpers.h"
#include "composer/subject_catalog.h"
#include "composer/suspension_declaration.h"
#include "composer/texture_helpers.h"
#include "composer/validator.h"
#include "composer/voice_intent.h"
#include "composer/voice_onset_index.h"
#include "core/basic_types.h"
#include "core/pitch_utils.h"
#include "core/seed_decision.h"
#include "declared_suspension_test_util.h"
#include "product_gate_test_util.h"

namespace bach::composer {
namespace {

constexpr Tick kBar = static_cast<Tick>(kTicksPerBar);

bool hasRule(const ValidationReport& report, const std::string& rule_id) {
  for (const auto& failure : report.failures) {
    if (failure.rule_id == rule_id) {
      return true;
    }
  }
  return false;
}

// Build a resolved request for a form via the public director path so the test
// exercises exactly what the CLI / harness would build.
HarnessFixture buildFixture(FormType form, std::uint32_t seed, bool is_minor,
                            std::uint16_t target_bars, FormDirectorStatus* status_out = nullptr) {
  ComposeRequest req;
  req.form = form;
  req.seed = seed;
  req.is_minor = is_minor;
  req.character = SubjectCharacter::Severe;
  req.target_bars = target_bars;
  HarnessFixture fixture;
  const FormDirectorStatus status = buildFormFixture(req, &fixture);
  if (status_out != nullptr) {
    *status_out = status;
  }
  return fixture;
}

// Resolve the natural bar count for a form (target_bars == 0 path).
std::uint16_t naturalBars(FormType form) {
  return resolveBars(form, DurationScale::Short, 0);
}

const std::array<std::uint32_t, 4> kSeeds = {1, 5, 42, 99};

}  // namespace

// --- 1. Validation + determinism across the full matrix ---------------------

TEST(FormFugueTest, FugueValidatesAndIsDeterministic) {
  for (std::uint32_t seed : kSeeds) {
    for (bool minor : {false, true}) {
      const std::uint16_t nat = naturalBars(FormType::Fugue);
      for (std::uint16_t bars : {std::uint16_t{16}, nat, std::uint16_t{64}, std::uint16_t{128}}) {
        const HarnessFixture fx = buildFixture(FormType::Fugue, seed, minor, bars);
        const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
        EXPECT_TRUE(r.validation.failures.empty())
            << "Fugue seed " << seed << (minor ? " minor" : " major") << " bars " << bars
            << " first failure="
            << (r.validation.failures.empty() ? "" : r.validation.failures.front().rule_id);
        EXPECT_FALSE(hasRule(r.validation, "voice_crossing"))
            << "Fugue seed " << seed << " bars " << bars << " has voice crossing";
        ASSERT_FALSE(r.notes.empty());

        // Determinism: a second build is byte-identical in note content.
        const HarnessFixture fx2 = buildFixture(FormType::Fugue, seed, minor, bars);
        const ComposeResult r2 = Composer{}.run(fx2.material, fx2.harmony, fx2.voice_plan);
        ASSERT_EQ(r.notes.size(), r2.notes.size());
        for (std::size_t i = 0; i < r.notes.size(); ++i) {
          EXPECT_EQ(r.notes[i].pitch, r2.notes[i].pitch);
          EXPECT_EQ(r.notes[i].start_tick, r2.notes[i].start_tick);
          EXPECT_EQ(r.notes[i].voice, r2.notes[i].voice);
        }
      }
    }
  }
}

TEST(FormFugueTest, PreludeAndFugueValidatesAndIsDeterministic) {
  for (std::uint32_t seed : kSeeds) {
    for (bool minor : {false, true}) {
      const std::uint16_t nat = naturalBars(FormType::PreludeAndFugue);
      for (std::uint16_t bars : {std::uint16_t{16}, nat, std::uint16_t{64}, std::uint16_t{128}}) {
        const HarnessFixture fx = buildFixture(FormType::PreludeAndFugue, seed, minor, bars);
        const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
        EXPECT_TRUE(r.validation.failures.empty())
            << "P&F seed " << seed << (minor ? " minor" : " major") << " bars " << bars
            << " first failure="
            << (r.validation.failures.empty() ? "" : r.validation.failures.front().rule_id);
        EXPECT_FALSE(hasRule(r.validation, "voice_crossing"))
            << "P&F seed " << seed << " bars " << bars << " has voice crossing";
        ASSERT_FALSE(r.notes.empty());

        const HarnessFixture fx2 = buildFixture(FormType::PreludeAndFugue, seed, minor, bars);
        const ComposeResult r2 = Composer{}.run(fx2.material, fx2.harmony, fx2.voice_plan);
        ASSERT_EQ(r.notes.size(), r2.notes.size());
        for (std::size_t i = 0; i < r.notes.size(); ++i) {
          EXPECT_EQ(r.notes[i].pitch, r2.notes[i].pitch);
          EXPECT_EQ(r.notes[i].start_tick, r2.notes[i].start_tick);
        }
      }
    }
  }
}

// --- 2. Exposition: three staggered entries -------------------------------

TEST(FormFugueTest, ExpositionHasThreeStaggeredEntries) {
  // A natural (44-bar) fugue has a full 12-bar exposition.
  const HarnessFixture fx = buildFixture(FormType::Fugue, 42, false, naturalBars(FormType::Fugue));

  bool v0_subject_bar0 = false;
  bool v1_answer_bar4 = false;
  bool v2_subject_bar8 = false;
  for (const auto& span : fx.voice_plan.spans) {
    const int start_bar = static_cast<int>(span.start_tick / kBar);
    if (span.voice == 0 && span.intent == VoiceIntent::SubjectCarrier && start_bar == 0) {
      v0_subject_bar0 = true;
    }
    if (span.voice == 1 && span.intent == VoiceIntent::AnswerCarrier && start_bar == 4) {
      v1_answer_bar4 = true;
    }
    if (span.voice == 2 && span.intent == VoiceIntent::SubjectCarrier && start_bar == 8) {
      v2_subject_bar8 = true;
    }
  }
  EXPECT_TRUE(v0_subject_bar0) << "missing V0 subject at bar 0";
  EXPECT_TRUE(v1_answer_bar4) << "missing V1 answer at bar 4";
  EXPECT_TRUE(v2_subject_bar8) << "missing V2 third entry at bar 8";
}

TEST(FormFugueTest, FugueSectionOrdinalSeparatesTheSectionalForms) {
  EXPECT_EQ(fugueSectionOrdinal(FormType::Fugue), 0);
  EXPECT_EQ(fugueSectionOrdinal(FormType::PreludeAndFugue), 0);
  EXPECT_EQ(fugueSectionOrdinal(FormType::ToccataAndFugue), 1);
  EXPECT_EQ(fugueSectionOrdinal(FormType::FantasiaAndFugue), 2);
  for (FormType form : {FormType::TrioSonata, FormType::ChoralePrelude, FormType::Passacaglia,
                        FormType::CelloPrelude, FormType::Chaconne, FormType::GoldbergVariations}) {
    EXPECT_EQ(fugueSectionOrdinal(form), 0) << "form " << static_cast<int>(form);
  }
}

TEST(FormFugueTest, MinimumLengthFugueSectionIsTheSectionFloor) {
  // The section runs from the first subject statement to the end of the piece.
  for (FormType form : {FormType::Fugue, FormType::PreludeAndFugue}) {
    const HarnessFixture fx =
        buildFixture(form, /*seed=*/42, /*is_minor=*/false, formSpec(form).min_bars);
    Tick section_start = std::numeric_limits<Tick>::max();
    Tick piece_end = 0;
    for (const Span& span : fx.voice_plan.spans) {
      if (span.intent == VoiceIntent::SubjectCarrier) {
        section_start = std::min(section_start, span.start_tick);
      }
      piece_end = std::max(piece_end, span.end_tick);
    }
    ASSERT_LT(section_start, piece_end) << "form " << static_cast<int>(form);
    EXPECT_EQ(static_cast<int>((piece_end - section_start) / kBar), kMinFugueSectionBars)
        << "form " << static_cast<int>(form);
  }
}

TEST(FormFugueTest, MinimumPublicLengthsKeepTheThirdExpositionEntry) {
  // The public shortest fugue forms remain genuine three-voice expositions;
  // they must not silently compress to subject + answer only.
  for (FormType form : {FormType::Fugue, FormType::PreludeAndFugue}) {
    const HarnessFixture fx = buildFixture(form, /*seed=*/42, /*is_minor=*/false,
                                           /*requested target_bars=*/16);
    EXPECT_EQ(fx.voice_plan.num_voices, 3);
    bool has_third_entry = false;
    for (const Span& span : fx.voice_plan.spans) {
      if (span.intent == VoiceIntent::SubjectCarrier && span.voice == 2 &&
          span.end_tick - span.start_tick == 4 * kBar) {
        has_third_entry = true;
        break;
      }
    }
    EXPECT_TRUE(has_third_entry);
  }
}

namespace {

// The exposition window: from the opening subject statement to the end of the
// last entry that still chains onto the previous one. Entries abut, so the
// first Subject/Answer statement that starts after a gap already belongs to the
// development or the coda.
std::pair<Tick, Tick> expositionWindow(const HarnessFixture& fixture) {
  std::vector<std::pair<Tick, Tick>> entries;
  for (const Span& span : fixture.voice_plan.spans) {
    if (span.intent == VoiceIntent::SubjectCarrier || span.intent == VoiceIntent::AnswerCarrier) {
      entries.emplace_back(span.start_tick, span.end_tick);
    }
  }
  if (entries.empty()) {
    return {0, 0};
  }
  std::sort(entries.begin(), entries.end());
  const Tick start = entries.front().first;
  Tick end = entries.front().second;
  for (const auto& entry : entries) {
    if (entry.first > end) {
      break;
    }
    end = std::max(end, entry.second);
  }
  return {start, end};
}

}  // namespace

// In an exposition the voices accumulate, and a voice announces itself with the
// subject or the answer: its first sound inside the exposition IS its entry. No
// voice may be heard filling in the texture before it has stated the theme.
TEST(FormFugueTest, EveryVoiceEntersOnItsOwnSubjectStatement) {
  for (FormType form : {FormType::Fugue, FormType::PreludeAndFugue}) {
    for (std::uint32_t seed : kSeeds) {
      for (bool minor : {false, true}) {
        const HarnessFixture fx = buildFixture(form, seed, minor, naturalBars(form));
        const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
        ASSERT_EQ(r.notes.size(), r.provenance.size());
        const std::pair<Tick, Tick> window = expositionWindow(fx);
        ASSERT_LT(window.first, window.second);

        // Per voice, the earliest note that starts inside the exposition.
        std::map<VoiceId, std::size_t> first_index;
        for (std::size_t idx = 0; idx < r.notes.size(); ++idx) {
          const NoteEvent& note = r.notes[idx];
          if (note.start_tick < window.first || note.start_tick >= window.second) {
            continue;
          }
          const auto found = first_index.find(note.voice);
          if (found == first_index.end() || note.start_tick < r.notes[found->second].start_tick) {
            first_index[note.voice] = idx;
          }
        }
        ASSERT_FALSE(first_index.empty());

        for (const auto& entry : first_index) {
          const VoiceIntent intent = r.provenance[entry.second].voice_intent;
          EXPECT_TRUE(intent == VoiceIntent::SubjectCarrier || intent == VoiceIntent::AnswerCarrier)
              << "seed " << seed << (minor ? " minor" : " major") << " voice "
              << static_cast<int>(entry.first) << " first sounds at tick "
              << r.notes[entry.second].start_tick << " before stating the subject";
        }

        // A voice must not slip into the exposition on a tone begun outside it
        // either: whatever sounded before the opening statement has to stop.
        for (const NoteEvent& note : r.notes) {
          if (note.start_tick < window.first) {
            EXPECT_LE(note.start_tick + note.duration, window.first)
                << "seed " << seed << " voice " << static_cast<int>(note.voice)
                << " sustains into the exposition";
          }
        }
      }
    }
  }
}

// --- 3. Subject melody == selected catalog slot ----------------------------

TEST(FormFugueTest, SubjectMelodyMatchesCatalogSlot) {
  for (std::uint32_t seed : kSeeds) {
    for (bool minor : {false, true}) {
      const HarnessFixture fx =
          buildFixture(FormType::Fugue, seed, minor, naturalBars(FormType::Fugue));
      const std::uint8_t slot = detail::subjectIndexFor(SubjectCharacter::Severe, minor, seed);
      const std::array<std::uint8_t, 16>& expected =
          minor ? tables::kSubjectCatalogMinor[slot] : tables::kSubjectCatalogMajor[slot];

      // The first 16 subject notes are the V0 exposition statement (bars 0-3).
      ASSERT_GE(fx.material.subject.size(), 16u);
      // The builder shifts the whole subject by whole octaves into the V0 band,
      // so pitch classes (and thus the contour) must match the catalog exactly.
      const int offset =
          static_cast<int>(fx.material.subject[0].pitch) - static_cast<int>(expected[0]);
      EXPECT_EQ(offset % 12, 0) << "V0 subject is not an octave transposition of the slot";
      for (int note = 0; note < 16; ++note) {
        EXPECT_EQ(static_cast<int>(fx.material.subject[note].pitch),
                  static_cast<int>(expected[note]) + offset)
            << "seed " << seed << (minor ? " minor" : " major") << " subject note " << note;
      }
    }
  }
}

TEST(FormFugueTest, SubjectRhythmProfileIsApplied) {
  for (std::uint32_t seed : kSeeds) {
    const HarnessFixture fx =
        buildFixture(FormType::Fugue, seed, false, naturalBars(FormType::Fugue));
    const std::uint8_t slot = detail::subjectIndexFor(SubjectCharacter::Severe, false, seed);
    const auto& expected = tables::kSubjectCatalogMajorRhythms[slot];

    ASSERT_GE(fx.material.subject.size(), expected.size());
    Tick cursor = 0;
    bool has_non_quarter = false;
    for (std::size_t i = 0; i < expected.size(); ++i) {
      EXPECT_EQ(fx.material.subject[i].start_tick, cursor) << "subject rhythm index " << i;
      EXPECT_EQ(fx.material.subject[i].duration, expected[i]) << "subject rhythm index " << i;
      has_non_quarter = has_non_quarter || expected[i] != kTicksPerBeat;
      cursor += expected[i];
    }
    EXPECT_TRUE(has_non_quarter);
    EXPECT_EQ(cursor, 4 * kTicksPerBar);
  }
}

TEST(FormFugueTest, SubjectAnalysisUsesCanonicalStatementNotLaterRestatements) {
  const HarnessFixture fx = buildFixture(FormType::Fugue, 42, false, 84);
  ASSERT_GT(fx.material.subject.size(), 16u);
  EXPECT_EQ(fx.material.canonical_subject_note_count, 16u);
  const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
  ASSERT_EQ(r.validation.subject_features.size(), 1u);
  EXPECT_EQ(r.validation.subject_features.front().length, 16);
}

TEST(FormFugueTest, ShippedFugueStampsDetectedNctWithoutDedicatedCarrier) {
  const HarnessFixture fx = buildFixture(FormType::Fugue, 42, false, 84);
  const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
  ASSERT_TRUE(r.validation.failures.empty())
      << (r.validation.failures.empty() ? "" : r.validation.failures.front().rule_id);

  const RuleIdMask nct_bits =
      ruleBitMask(RuleBit::CambiataDetected) | ruleBitMask(RuleBit::EchappeeDetected) |
      ruleBitMask(RuleBit::AnticipationDetected) | ruleBitMask(RuleBit::NotaCambiataDetected);
  bool detected = false;
  for (const NoteProvenance& provenance : r.provenance) {
    EXPECT_NE(provenance.voice_intent, VoiceIntent::NctCarrier);
    detected = detected || (provenance.satisfied_rules & nct_bits) != 0;
  }
  EXPECT_TRUE(detected);
}

TEST(FormFugueTest, DominantHeadSubjectUsesTonalAnswerInRealization) {
  const HarnessFixture fx = buildFixture(FormType::Fugue, 5, false, naturalBars(FormType::Fugue));
  EXPECT_TRUE(fx.material.use_tonal_answer);
  ASSERT_FALSE(fx.material.tonal_answer.empty());

  const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
  bool tonal_answer_bit = false;
  for (const auto& prov : r.provenance) {
    if (prov.voice_intent == VoiceIntent::AnswerCarrier &&
        (prov.satisfied_rules & ruleBitMask(RuleBit::TonalAnswerMapped)) != 0u) {
      tonal_answer_bit = true;
      break;
    }
  }
  EXPECT_TRUE(tonal_answer_bit);

  ASSERT_FALSE(fx.material.imitation_entries.empty());
  const ImitationEntry& entry = fx.material.imitation_entries.front();
  EXPECT_EQ(entry.follower_fragment, MaterialFragment::TonalAnswer);
  EXPECT_EQ(entry.distance_ticks,
            fx.material.tonal_answer.front().start_tick - fx.material.subject.front().start_tick);
  EXPECT_EQ(entry.interval_semis, static_cast<int>(fx.material.tonal_answer.front().pitch) -
                                      static_cast<int>(fx.material.subject.front().pitch));

  bool subject_head_stamped = false;
  bool tonal_head_stamped = false;
  for (std::size_t i = 0; i < r.notes.size(); ++i) {
    const bool stamped = static_cast<bool>(r.provenance[i].satisfied_rules &
                                           ruleBitMask(RuleBit::ImitationEntryMatched));
    if (r.notes[i].voice == entry.leader_voice &&
        r.notes[i].start_tick == fx.material.subject.front().start_tick) {
      subject_head_stamped = stamped;
    }
    if (r.notes[i].voice == entry.follower_voice &&
        r.notes[i].start_tick == fx.material.tonal_answer.front().start_tick) {
      tonal_head_stamped = stamped;
    }
  }
  EXPECT_TRUE(subject_head_stamped);
  EXPECT_TRUE(tonal_head_stamped);

  Material unused_real_mutation = fx.material;
  ASSERT_GT(unused_real_mutation.answer.size(), 5u);
  ++unused_real_mutation.answer[5].pitch;
  ValidationReport unused_report =
      Validator{}.validate(r.notes, r.provenance, fx.harmony, unused_real_mutation);
  EXPECT_FALSE(hasRule(unused_report, "imitation_entry_match"));
  EXPECT_FALSE(hasRule(unused_report, "imitation_entry_realization"));

  ComposeResult sounding_mutation = r;
  bool mutated = false;
  for (auto& note : sounding_mutation.notes) {
    if (note.voice == entry.follower_voice &&
        note.start_tick == fx.material.tonal_answer[5].start_tick) {
      ++note.pitch;
      mutated = true;
      break;
    }
  }
  ASSERT_TRUE(mutated);
  ValidationReport sounding_report = Validator{}.validate(
      sounding_mutation.notes, sounding_mutation.provenance, fx.harmony, fx.material);
  EXPECT_TRUE(hasRule(sounding_report, "imitation_entry_realization"));
}

TEST(FormFugueTest, CountersubjectAccompaniesAnswerAndThirdEntry) {
  const HarnessFixture fx = buildFixture(FormType::Fugue, 42, false, 64);
  ASSERT_FALSE(fx.material.countersubject.empty());

  bool answer_cs_span = false;
  bool third_entry_cs_span = false;
  for (const auto& span : fx.voice_plan.spans) {
    const int start_bar = static_cast<int>(span.start_tick / kTicksPerBar);
    if (span.intent == VoiceIntent::CountersubjectCarrier && span.voice == 0 && start_bar == 4) {
      answer_cs_span = true;
    }
    if (span.intent == VoiceIntent::CountersubjectCarrier && span.voice == 1 && start_bar == 8) {
      third_entry_cs_span = true;
    }
  }
  EXPECT_TRUE(answer_cs_span);
  EXPECT_TRUE(third_entry_cs_span);

  const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
  bool countersubject_bit = false;
  for (const auto& prov : r.provenance) {
    if (prov.voice_intent == VoiceIntent::CountersubjectCarrier &&
        (prov.satisfied_rules & ruleBitMask(RuleBit::CountersubjectActive)) != 0u) {
      countersubject_bit = true;
      break;
    }
  }
  EXPECT_TRUE(countersubject_bit);
  ASSERT_FALSE(r.validation.texture_metrics.empty());
  EXPECT_EQ(r.validation.texture_metrics[0].max_active_voices, 3);
}

TEST(FormFugueTest, CountersubjectUsesAnIndependentRhythm) {
  const HarnessFixture fx = buildFixture(FormType::Fugue, 42, false, 64);
  const auto& answer = fx.material.use_tonal_answer ? fx.material.tonal_answer : fx.material.answer;
  const Tick start = 4 * kBar;
  const Tick end = 8 * kBar;
  std::vector<MaterialNote> counter;
  for (const MaterialNote& note : fx.material.countersubject) {
    if (note.start_tick >= start && note.start_tick < end) {
      counter.push_back(note);
    }
  }
  ASSERT_FALSE(answer.empty());
  ASSERT_FALSE(counter.empty());
  EXPECT_EQ(counter.front().start_tick, start);
  EXPECT_EQ(counter.back().start_tick + counter.back().duration, end);

  bool same_rhythm = counter.size() == answer.size();
  if (same_rhythm) {
    for (std::size_t i = 0; i < counter.size(); ++i) {
      if (counter[i].start_tick != answer[i].start_tick ||
          counter[i].duration != answer[i].duration) {
        same_rhythm = false;
        break;
      }
    }
  }
  EXPECT_FALSE(same_rhythm) << "countersubject copied the answer rhythm verbatim";
}

TEST(FormFugueTest, MinimumExpositionHasThreeVoicesBeforeCadence) {
  const HarnessFixture fx = buildFixture(FormType::Fugue, 42, false, 20);

  bool third_entry = false;
  bool third_entry_counterpoint = false;
  for (const auto& span : fx.voice_plan.spans) {
    const int start_bar = static_cast<int>(span.start_tick / kBar);
    if (start_bar == 8 && span.voice == 2 && span.intent == VoiceIntent::SubjectCarrier) {
      third_entry = true;
    }
    if (start_bar == 8 && span.voice == 1 && span.intent == VoiceIntent::CountersubjectCarrier) {
      third_entry_counterpoint = true;
    }
  }
  EXPECT_TRUE(third_entry);
  EXPECT_TRUE(third_entry_counterpoint);

  const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
  EXPECT_TRUE(r.validation.failures.empty())
      << (r.validation.failures.empty() ? "" : r.validation.failures.front().rule_id);
  ASSERT_FALSE(r.validation.texture_metrics.empty());
  EXPECT_EQ(r.validation.texture_metrics[0].max_active_voices, 3);
}

TEST(FormFugueTest, EpisodesRestOneOfTheAccompanyingPairUntilTheLastOne) {
  // An episode (a V0 Fortspinnung) drops one of the two accompanying voices, so
  // the development alternates between three-voice entries and two-voice
  // sequences instead of running one texture end to end. Which one rests
  // rotates: usually the middle voice, and every third episode the bass, which
  // leaves the upper pair alone over an implied harmony. The middle voice is
  // the more frequent of the two, as it is in the reference three-voice fugues.
  // The episode that leads into the coda is the exception and keeps all three
  // so the home return arrives on a full texture. Both accompaniment voices are
  // verbatim Material confined to disjoint bands, so the piece still validates
  // clean whichever way an episode is scored.
  const HarnessFixture fx = buildFixture(FormType::Fugue, 42, false, 84);

  Tick last_episode_start = 0;
  bool saw_episode = false;
  for (const auto& span : fx.voice_plan.spans) {
    if (span.intent == VoiceIntent::FortspinnungSpan) {
      last_episode_start =
          saw_episode ? std::max(last_episode_start, span.start_tick) : span.start_tick;
      saw_episode = true;
    }
  }
  ASSERT_TRUE(saw_episode) << "no Fortspinnung episodes in an 84-bar fugue";

  int episode_windows = 0;
  int middle_rested = 0;
  int bass_rested = 0;
  for (const auto& span : fx.voice_plan.spans) {
    if (span.intent != VoiceIntent::FortspinnungSpan) {
      continue;
    }
    ++episode_windows;
    bool middle_figuration = false;
    bool bass_figuration = false;
    for (const auto& peer : fx.voice_plan.spans) {
      if (peer.start_tick != span.start_tick || peer.end_tick != span.end_tick) {
        continue;
      }
      if (peer.intent == VoiceIntent::FigurationCarrier && peer.voice == 1) {
        middle_figuration = true;
      }
      if (peer.intent == VoiceIntent::FigurationCarrier && peer.voice == 2) {
        bass_figuration = true;
      }
    }
    const int bar = static_cast<int>(span.start_tick / kBar);
    EXPECT_TRUE(middle_figuration || bass_figuration)
        << "episode at bar " << bar << " left the Fortspinnung unaccompanied";
    if (span.start_tick == last_episode_start) {
      EXPECT_TRUE(middle_figuration && bass_figuration)
          << "the last episode rested a voice instead of returning the full texture";
      continue;
    }
    EXPECT_FALSE(middle_figuration && bass_figuration)
        << "episode at bar " << bar << " keeps both accompanying voices";
    if (!middle_figuration) {
      ++middle_rested;
    } else {
      ++bass_rested;
    }
  }
  EXPECT_GT(episode_windows, 1) << "no Fortspinnung episodes in an 84-bar fugue";
  EXPECT_GT(middle_rested, 0) << "no episode rested the middle voice";
  EXPECT_GT(bass_rested, 0) << "no episode rested the bass";
  EXPECT_GT(middle_rested, bass_rested)
      << "the bass rests at least as often as the middle voice, which inverts the corpus balance";

  const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
  EXPECT_TRUE(r.validation.failures.empty())
      << (r.validation.failures.empty() ? "" : r.validation.failures.front().rule_id);
}

// Active chord root pitch class at `tick` from the harmonic plan.
namespace {
int chordRootAt(const HarnessFixture& fx, Tick tick) {
  int root = -1;
  for (const auto& chord : fx.harmony.chords) {
    if (chord.start_tick <= tick) {
      root = static_cast<int>(chord.root_pc);
    }
  }
  return root;
}

const ChordEvent* chordAt(const HarnessFixture& fx, Tick tick) {
  const ChordEvent* active = nullptr;
  for (const auto& chord : fx.harmony.chords) {
    if (chord.start_tick <= tick) {
      active = &chord;
    }
  }
  return active;
}

// Chord-tone membership as the Validator spells it, seventh included. Tests that
// judge a note against the harmony have to read the same set the rules do, or a
// chord the plan declares with four tones is checked against three.
bool isChordTone(const ChordEvent* chord, int pitch) {
  if (chord == nullptr) {
    return false;
  }
  std::size_t count = 0;
  const auto tones = chordPitchClasses(*chord, &count);
  const auto pcl = static_cast<std::uint8_t>(((pitch % 12) + 12) % 12);
  for (std::size_t idx = 0; idx < count; ++idx) {
    if (tones[idx] == pcl) {
      return true;
    }
  }
  return false;
}

// Collect the notes of the FigurationSection whose window matches [start_tick,
// end_tick) on the given voice (the bass support is a verbatim Material section).
std::vector<MaterialNote> bassSupportNotes(const HarnessFixture& fx, VoiceId voice, Tick start_tick,
                                           Tick end_tick) {
  for (const auto& section : fx.material.figuration_sections) {
    if (section.voice == voice && section.start_tick == start_tick &&
        section.end_tick == end_tick) {
      return section.notes;
    }
  }
  return {};
}

// Share of a line's notes lying inside a two-pitch alternation of four or more
// notes -- a line that keeps returning to the tone before last is shaking
// rather than moving. A tone restated on the next subdivision is one sound, not
// two, and a span coalesces consecutive same pitches before anything hears
// them, so a repeat does not advance the figure.
double shakeShare(const std::vector<MaterialNote>& notes) {
  std::vector<int> heard;
  for (const MaterialNote& note : notes) {
    const int pitch = static_cast<int>(note.pitch);
    if (heard.empty() || heard.back() != pitch) {
      heard.push_back(pitch);
    }
  }
  if (heard.size() < 4) {
    return 0.0;
  }
  std::vector<bool> shaken(heard.size(), false);
  auto mark = [&shaken](std::size_t end, std::size_t run) {
    if (run + 2 < 4) {
      return;
    }
    for (std::size_t idx = end - run - 2; idx < end; ++idx) {
      shaken[idx] = true;
    }
  };
  std::size_t run = 0;
  for (std::size_t idx = 2; idx < heard.size(); ++idx) {
    if (heard[idx] == heard[idx - 2] && heard[idx] != heard[idx - 1]) {
      ++run;
      continue;
    }
    mark(idx, run);
    run = 0;
  }
  mark(heard.size(), run);
  return static_cast<double>(std::count(shaken.begin(), shaken.end(), true)) /
         static_cast<double>(heard.size());
}

// Sign (+1 / 0 / -1) of each consecutive melodic step in a pitch line.
std::vector<int> stepSigns(const std::vector<int>& pitches) {
  std::vector<int> signs;
  for (std::size_t idx = 1; idx < pitches.size(); ++idx) {
    const int diff = pitches[idx] - pitches[idx - 1];
    signs.push_back(diff > 0 ? 1 : (diff < 0 ? -1 : 0));
  }
  return signs;
}

// Negate a step-sign sequence: the diatonic inversion flips every step's
// direction while a repeated pitch (sign 0) stays a repeat.
std::vector<int> negateSigns(const std::vector<int>& signs) {
  std::vector<int> out;
  out.reserve(signs.size());
  for (int sign : signs) {
    out.push_back(-sign);
  }
  return out;
}

// A bass middle entry that no octave fits sits a semitone over its band, at the middle voice's
// floor, and never in the octave under the pedal's.
TEST(FormFugueTest, BassMiddleEntriesStayAboveTheBandFloor) {
  constexpr int kBassFloor = 33;
  constexpr int kMiddleFloor = 51;
  for (FormType form : {FormType::Fugue, FormType::PreludeAndFugue}) {
    for (bool minor : {false, true}) {
      int raised = 0;
      for (std::uint32_t seed = 1; seed <= 16; ++seed) {
        const HarnessFixture fx = buildFixture(form, seed, minor, 128);
        for (const MiddleEntryDecl& decl : fx.material.middle_entries) {
          if (decl.voice != 2)
            continue;
          for (const MaterialNote& note : decl.notes) {
            const int pitch = static_cast<int>(note.pitch);
            EXPECT_GE(pitch, kBassFloor)
                << formTypeToString(form) << " seed " << seed << " tick " << note.start_tick;
            EXPECT_LE(pitch, kMiddleFloor)
                << formTypeToString(form) << " seed " << seed << " tick " << note.start_tick;
            raised += pitch == kMiddleFloor ? 1 : 0;
          }
        }
      }
      if (minor)
        EXPECT_GT(raised, 0) << formTypeToString(form) << ": no entry needed the raised octave";
    }
  }
}

// A middle-voice stretto follower keeps under the leader's floor: raised there it would sound
// the leader's own lowest tone.
TEST(FormFugueTest, MiddleVoiceFollowersStayUnderTheTopVoiceFloor) {
  constexpr int kTopFloor = 67;
  int followers = 0;
  for (FormType form : {FormType::Fugue, FormType::PreludeAndFugue}) {
    for (bool minor : {false, true}) {
      for (std::uint32_t seed = 1; seed <= 16; ++seed) {
        const HarnessFixture fx = buildFixture(form, seed, minor, 128);
        for (const StrettoDecl& decl : fx.material.stretto_entries) {
          if (decl.follower_voice != 1)
            continue;
          ++followers;
          for (const MaterialNote& note : decl.follower_notes) {
            EXPECT_LT(static_cast<int>(note.pitch), kTopFloor)
                << formTypeToString(form) << (minor ? " minor" : " major") << " seed " << seed
                << " tick " << note.start_tick;
          }
        }
      }
    }
  }
  EXPECT_GT(followers, 0);
}

// Middle entries restate the selected mode's subject catalog row, so its step
// signs are the upright reference every carrier window must match unless it is
// the inverted cycle.
std::vector<int> middleEntryCatalogSigns(std::uint32_t seed, bool minor) {
  const std::uint8_t slot = detail::subjectIndexFor(SubjectCharacter::Severe, minor, seed);
  const std::array<std::uint8_t, 16>& line =
      minor ? tables::kSubjectCatalogMinor[slot] : tables::kSubjectCatalogMajor[slot];
  std::vector<int> pitches(line.begin(), line.end());
  return stepSigns(pitches);
}

// Per-window step-sign sequences of the middle-entry carriers: each
// MiddleEntryCarrier span is sliced from its carrying voice's decl (a single
// decl per voice accumulates that voice's entries across cycles).
std::vector<std::vector<int>> middleEntryWindowSigns(const HarnessFixture& fx) {
  std::vector<std::vector<int>> windows;
  for (const auto& span : fx.voice_plan.spans) {
    if (span.intent != VoiceIntent::MiddleEntryCarrier) {
      continue;
    }
    const MiddleEntryDecl* decl = nullptr;
    for (const auto& candidate : fx.material.middle_entries) {
      if (candidate.voice == span.voice) {
        decl = &candidate;
        break;
      }
    }
    if (decl == nullptr) {
      continue;
    }
    std::vector<int> pitches;
    for (const auto& note : decl->notes) {
      if (note.start_tick >= span.start_tick && note.start_tick < span.end_tick) {
        pitches.push_back(static_cast<int>(note.pitch));
      }
    }
    if (pitches.size() >= 2) {
      windows.push_back(stepSigns(pitches));
    }
  }
  return windows;
}
}  // namespace

// A plain middle entry is accompanied by the recurring countersubject in the
// highest non-carrying voice (CountersubjectCarrier -- the designed
// consonant/contrary line, not a reactive wave), and the V2 bass support
// (FigurationCarrier) is placed after it so its span index follows. The whole
// piece must validate clean.
TEST(FormFugueTest, SelectedMiddleEntriesAddBassHarmonicSupportAfterAccompaniment) {
  const HarnessFixture fx = buildFixture(FormType::Fugue, 2, false, 84);
  // The first middle entry the top voice carries: its countersubject then
  // rides in V1 and the bass is free to support.
  int middle_entry_bar = -1;
  for (const auto& span : fx.voice_plan.spans) {
    const int start_bar = static_cast<int>(span.start_tick / kBar);
    if (span.intent == VoiceIntent::MiddleEntryCarrier && span.voice == 0 &&
        (middle_entry_bar < 0 || start_bar < middle_entry_bar)) {
      middle_entry_bar = start_bar;
    }
  }
  ASSERT_GE(middle_entry_bar, 0) << "no middle entry carried by V0";

  int accompaniment_index = -1;
  int support_index = -1;
  for (std::size_t i = 0; i < fx.voice_plan.spans.size(); ++i) {
    const auto& span = fx.voice_plan.spans[i];
    const int start_bar = static_cast<int>(span.start_tick / kBar);
    const int end_bar = static_cast<int>(span.end_tick / kBar);
    if (start_bar != middle_entry_bar || end_bar != middle_entry_bar + 4) {
      continue;
    }
    if (span.intent == VoiceIntent::CountersubjectCarrier && span.voice == 1) {
      accompaniment_index = static_cast<int>(i);
    }
    if (span.intent == VoiceIntent::FigurationCarrier && span.voice == 2) {
      support_index = static_cast<int>(i);
    }
  }

  ASSERT_GE(accompaniment_index, 0);
  ASSERT_GE(support_index, 0);
  EXPECT_GT(support_index, accompaniment_index);

  const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
  EXPECT_TRUE(r.validation.failures.empty())
      << (r.validation.failures.empty() ? "" : r.validation.failures.front().rule_id);
}

// Every middle-entry V2 bass-support figuration stays inside the V2 register
// band and opens each bar on a genuine chord tone (the scalar wave anchors on
// chord tones), so the bass supports the active harmony without crossing V1.
TEST(FormFugueTest, MiddleEntrySupportCenterTracksChordRoot) {
  const HarnessFixture fx = buildFixture(FormType::Fugue, 6, false, 84);
  constexpr int kV2BandFloor = 33;
  constexpr int kV2BandCeil = 50;
  bool found_support = false;

  for (const auto& span : fx.voice_plan.spans) {
    if (span.intent != VoiceIntent::FigurationCarrier || span.voice != 2) {
      continue;
    }
    const int start_bar = static_cast<int>(span.start_tick / kBar);
    if (start_bar < 12 || start_bar >= 80) {
      continue;  // limit to the development middle-entry supports.
    }
    const std::vector<MaterialNote> notes = bassSupportNotes(fx, 2, span.start_tick, span.end_tick);
    if (notes.empty()) {
      continue;
    }
    found_support = true;
    const int root_pc = chordRootAt(fx, span.start_tick);
    ASSERT_GE(root_pc, 0);
    for (const auto& note : notes) {
      EXPECT_GE(static_cast<int>(note.pitch), kV2BandFloor)
          << "bass below band at bar " << start_bar;
      EXPECT_LE(static_cast<int>(note.pitch), kV2BandCeil)
          << "bass above band at bar " << start_bar;
    }
    // The bar downbeat anchor is a chord tone (figuration_harmonic_consistency).
    EXPECT_TRUE(isChordTone(chordAt(fx, span.start_tick), notes.front().pitch))
        << "bass downbeat not a chord tone at bar " << start_bar;
  }

  EXPECT_TRUE(found_support);
  const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
  EXPECT_TRUE(r.validation.failures.empty())
      << (r.validation.failures.empty() ? "" : r.validation.failures.front().rule_id);
}

// With fig_offset == 1 the early development middle entries omit the V2 bass
// support. The seed-derived figuration offset must not suppress the first
// middle-entry bass; both early and later entries carry V2 support. An entry
// the bass itself carries has no bass support to keep, so only the upper-voice
// entries are read.
TEST(FormFugueTest, FigOffsetOneKeepsEveryMiddleEntryBassSupport) {
  const HarnessFixture fx = buildFixture(FormType::Fugue, 1, false, 84);
  bool early_support = false;
  bool late_support = false;
  std::vector<int> middle_entry_starts;

  for (const auto& span : fx.voice_plan.spans) {
    if (span.intent == VoiceIntent::MiddleEntryCarrier && span.voice != 2) {
      middle_entry_starts.push_back(static_cast<int>(span.start_tick / kBar));
    }
  }
  ASSERT_GE(middle_entry_starts.size(), 2u);
  const int first_middle_entry =
      *std::min_element(middle_entry_starts.begin(), middle_entry_starts.end());

  for (const auto& span : fx.voice_plan.spans) {
    if (span.intent != VoiceIntent::FigurationCarrier || span.voice != 2) {
      continue;
    }
    const int start_bar = static_cast<int>(span.start_tick / kBar);
    const bool is_middle_entry_bar =
        std::find(middle_entry_starts.begin(), middle_entry_starts.end(), start_bar) !=
        middle_entry_starts.end();
    if (!is_middle_entry_bar) {
      continue;  // episode-bar bass supports are unconditional; ignore here.
    }
    if (start_bar == first_middle_entry) {
      early_support = true;
    }
    if (start_bar > first_middle_entry) {
      late_support = true;
    }
  }

  EXPECT_TRUE(early_support);
  EXPECT_TRUE(late_support);
  const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
  EXPECT_TRUE(r.validation.failures.empty())
      << (r.validation.failures.empty() ? "" : r.validation.failures.front().rule_id);
}

// The final coda subject (V0) is accompanied by a V2 FigurationCarrier bass over
// the same two-bar window.
TEST(FormFugueTest, CodaSubjectAddsBassHarmonicSupport) {
  const HarnessFixture fx = buildFixture(FormType::Fugue, 42, false, 84);
  const int coda_subject_bar = 80;
  bool found_coda_support = false;

  for (const auto& span : fx.voice_plan.spans) {
    const int start_bar = static_cast<int>(span.start_tick / kBar);
    const int end_bar = static_cast<int>(span.end_tick / kBar);
    if (span.intent == VoiceIntent::FigurationCarrier && span.voice == 2 &&
        start_bar == coda_subject_bar && end_bar == coda_subject_bar + 2) {
      found_coda_support = true;
      break;
    }
  }

  EXPECT_TRUE(found_coda_support);
}

TEST(FormFugueTest, TextureGateRunLimitHoldsOnRepresentativeSeeds) {
  for (std::uint32_t seed : {std::uint32_t{1}, std::uint32_t{4}, std::uint32_t{6}}) {
    const HarnessFixture fx = buildFixture(FormType::Fugue, seed, false, 84);
    const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
    ASSERT_FALSE(r.validation.texture_metrics.empty());
    int max_run = 0;
    for (const auto& voice : r.validation.texture_metrics[0].voices) {
      max_run = std::max(max_run, voice.max_repeated_run);
    }
    EXPECT_LE(max_run, 4) << "seed " << seed;
  }
}

// --- 4. Stretto present in the climax cycle --------------------------------

TEST(FormFugueTest, StrettoPresentInClimaxCycle) {
  // A 64-bar fugue has several development cycles, so a climax stretto is
  // available -- but it is stated only when some canon configuration is free of
  // a true parallel between the two theme statements and some configuration is
  // free of a sustained dissonance. Where the subject cannot be laid against
  // itself on those terms the window keeps its ordinary texture, so presence is
  // counted over a seed range rather than demanded of every seed. The count is
  // pinned in both directions: it is the frequency of the gesture, and a drift
  // either way is a change in how often the climax states its canon.
  std::size_t with_stretto = 0;
  for (std::uint32_t seed = 1; seed <= 12; ++seed) {
    const HarnessFixture fx = buildFixture(FormType::Fugue, seed, false, 64);
    if (fx.material.stretto_entries.empty()) {
      continue;
    }
    ++with_stretto;

    const StrettoDecl& stretto = fx.material.stretto_entries.front();
    // The follower enters strictly inside the leader's window (genuine overlap).
    // The delay is 1 or 2 bars -- the builder reads each canon configuration and
    // widens the delay when the 1-bar canon is the one that clashes.
    EXPECT_GT(stretto.follower_entry_tick, stretto.leader_entry_tick) << "seed " << seed;
    EXPECT_LT(stretto.follower_entry_tick, stretto.leader_entry_tick + stretto.leader_length_ticks)
        << "seed " << seed;
    EXPECT_LE(stretto.follower_entry_tick - stretto.leader_entry_tick, 2 * kBar)
        << "stretto delay exceeds two bars, seed " << seed;

    // A StrettoCarrier span replays it.
    bool has_stretto_span = false;
    for (const auto& span : fx.voice_plan.spans) {
      if (span.intent == VoiceIntent::StrettoCarrier) {
        has_stretto_span = true;
      }
    }
    EXPECT_TRUE(has_stretto_span) << "no StrettoCarrier span, seed " << seed;
  }
  EXPECT_EQ(with_stretto, 12u) << "the climax stretto changed how often it is stated";
}

TEST(FormFugueTest, EntrySchedulerUsesDecileIntervalsForLongFugue) {
  const HarnessFixture fx = buildFixture(FormType::Fugue, 42, false, 84);
  std::vector<int> starts;
  for (const auto& span : fx.voice_plan.spans) {
    if (span.intent == VoiceIntent::MiddleEntryCarrier) {
      starts.push_back(static_cast<int>(span.start_tick / kBar));
    }
  }
  std::sort(starts.begin(), starts.end());
  starts.erase(std::unique(starts.begin(), starts.end()), starts.end());
  ASSERT_GE(starts.size(), 3u);

  std::vector<int> intervals;
  for (std::size_t i = 1; i < starts.size(); ++i) {
    intervals.push_back(starts[i] - starts[i - 1]);
  }
  EXPECT_TRUE(std::all_of(intervals.begin(), intervals.end(),
                          [](int interval) { return interval >= 8 && interval <= 10; }));
  const std::set<int> distinct_intervals(intervals.begin(), intervals.end());
  EXPECT_EQ(distinct_intervals, (std::set<int>{8, 9, 10}))
      << "corrected corpus deciles did not preserve lower/middle/upper cycles";
}

// At the default length the middle entries leave the four-bar grid the
// exposition sets up and are not evenly spaced among themselves. The
// carrying-voice rotation gives every voice a second statement of the subject,
// never hands two neighbouring entries to one voice, and does not open the
// development on the voice that closed the exposition.
TEST(FormFugueTest, DefaultLengthEntriesLeaveTheFourBarGridAndReachEveryVoice) {
  const std::uint16_t bars = naturalBars(FormType::Fugue);
  std::set<std::vector<std::pair<int, int>>> layouts;
  for (std::uint32_t seed = 1; seed <= 16; ++seed) {
    const HarnessFixture fx = buildFixture(FormType::Fugue, seed, false, bars);
    std::set<std::pair<int, int>> entries;  // (start bar, voice)
    std::set<int> middle_starts;
    for (const auto& span : fx.voice_plan.spans) {
      const int start_bar = static_cast<int>(span.start_tick / kBar);
      if (span.intent == VoiceIntent::MiddleEntryCarrier) {
        middle_starts.insert(start_bar);
      }
      if (span.intent == VoiceIntent::SubjectCarrier || span.intent == VoiceIntent::AnswerCarrier ||
          span.intent == VoiceIntent::MiddleEntryCarrier) {
        entries.insert({start_bar, static_cast<int>(span.voice)});
      }
    }
    layouts.insert(std::vector<std::pair<int, int>>(entries.begin(), entries.end()));

    std::array<int, 3> per_voice{};
    bool off_grid = false;
    int previous_bar = -1;
    int previous_voice = -1;
    for (const auto& [start_bar, voice] : entries) {
      ASSERT_LT(voice, 3) << "seed " << seed;
      ++per_voice[static_cast<std::size_t>(voice)];
      off_grid = off_grid || (previous_bar >= 0 && (start_bar - previous_bar) % 4 != 0);
      EXPECT_NE(voice, previous_voice)
          << "seed " << seed << ": bar " << start_bar << " restates in the voice before it";
      previous_bar = start_bar;
      previous_voice = voice;
    }
    EXPECT_TRUE(off_grid) << "seed " << seed << ": every entry gap is a multiple of four bars";
    for (std::size_t voice = 0; voice < per_voice.size(); ++voice) {
      EXPECT_GE(per_voice[voice], 2)
          << "seed " << seed << ": voice " << voice << " states the subject only once";
    }

    ASSERT_GE(middle_starts.size(), 3u) << "seed " << seed;
    const std::vector<int> starts(middle_starts.begin(), middle_starts.end());
    EXPECT_NE(starts[2] - starts[1], starts[1] - starts[0])
        << "seed " << seed << ": the middle entries open on an even grid";
    // The last full statement closes into the final third of the piece.
    EXPECT_GE(starts.back() * 3, static_cast<int>(bars) * 2) << "seed " << seed;
  }
  EXPECT_GT(layouts.size(), 1u) << "every seed lays its entries out identically";
}

// The episode Fortspinnung is a 2-bar model that FILLS its stride (no
// one-motif-per-2-bars sputter) and is restated one diatonic step down per
// stride, in lockstep with the per-bar descending-fifths chord chain (a chord
// pair descends by a second every 2 bars). Consecutive strides of the same
// episode therefore open a step lower than the previous one.
TEST(FormFugueTest, EpisodesUseChainLockedFortspinnungSequences) {
  const HarnessFixture fx = buildFixture(FormType::Fugue, 42, false, 84);
  ASSERT_GE(fx.material.sequence_templates.size(), 2u);

  // Episode windows: consecutive strides are compared only within ONE episode
  // (adjacent windows can put two episodes back to back, and a new episode
  // re-aims its seed at its own target station).
  const auto same_episode = [&fx](Tick a, Tick b) {
    for (const auto& span : fx.voice_plan.spans) {
      if (span.intent == VoiceIntent::FortspinnungSpan && span.start_tick <= a &&
          b < span.end_tick) {
        return true;
      }
    }
    return false;
  };

  const Tick stride = 2 * kBar;
  for (std::size_t i = 0; i < fx.material.sequence_templates.size(); ++i) {
    const auto& tmpl = fx.material.sequence_templates[i];
    EXPECT_EQ(tmpl.voice, 0);
    EXPECT_GE(tmpl.num_steps, 1);
    ASSERT_EQ(tmpl.seed_pitches.size(), tmpl.seed_durations.size());
    Tick covered = 0;
    for (const Tick dur : tmpl.seed_durations) {
      covered += dur;
    }
    EXPECT_TRUE(tmpl.step_length_ticks == kBar || tmpl.step_length_ticks == stride);
    EXPECT_EQ(covered, tmpl.step_length_ticks)
        << "template " << i << " does not fill its declared stride";
    if (i > 0) {
      const auto& prev = fx.material.sequence_templates[i - 1];
      if (prev.target_start_tick + prev.step_length_ticks == tmpl.target_start_tick &&
          prev.step_length_ticks == stride &&
          same_episode(prev.target_start_tick, tmpl.target_start_tick)) {
        const int drop = static_cast<int>(prev.seed_pitches.front()) -
                         static_cast<int>(tmpl.seed_pitches.front());
        EXPECT_GE(drop, 1) << "stride at tick " << tmpl.target_start_tick
                           << " does not descend against the previous stride";
        EXPECT_LE(drop, 4) << "stride at tick " << tmpl.target_start_tick
                           << " leaps instead of stepping down";
      }
    }
  }

  // Distinct episode windows rotate their closing contour, so they must not
  // be a byte-identical melodic cell merely shifted by the harmony.
  std::vector<std::vector<std::uint8_t>> episode_heads;
  for (const auto& span : fx.voice_plan.spans) {
    if (span.intent != VoiceIntent::FortspinnungSpan) {
      continue;
    }
    for (const auto& tmpl : fx.material.sequence_templates) {
      if (tmpl.target_start_tick == span.start_tick) {
        episode_heads.push_back(tmpl.seed_pitches);
        break;
      }
    }
  }
  ASSERT_GE(episode_heads.size(), 2u);
  bool distinct_episode_models = false;
  for (std::size_t i = 1; i < episode_heads.size(); ++i) {
    if (episode_heads[i] != episode_heads[0]) {
      distinct_episode_models = true;
      break;
    }
  }
  EXPECT_TRUE(distinct_episode_models) << "every episode used the same Fortspinnung cell";

  const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
  EXPECT_TRUE(r.validation.failures.empty())
      << (r.validation.failures.empty() ? "" : r.validation.failures.front().rule_id);
  EXPECT_FALSE(hasRule(r.validation, "sequence_pattern_consistency"));
}

TEST(FormFugueTest, StrettoOverlapRuleStaysSatisfied) {
  const HarnessFixture fx = buildFixture(FormType::Fugue, 42, false, 84);
  ASSERT_FALSE(fx.material.stretto_entries.empty());

  const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
  EXPECT_TRUE(r.validation.failures.empty())
      << (r.validation.failures.empty() ? "" : r.validation.failures.front().rule_id);
  EXPECT_FALSE(hasRule(r.validation, "stretto_overlap_valid"));

  bool emitted_stretto = false;
  for (const auto& prov : r.provenance) {
    if (prov.voice_intent == VoiceIntent::StrettoCarrier) {
      emitted_stretto = true;
      break;
    }
  }
  EXPECT_TRUE(emitted_stretto);
}

// --- 4b. Three-voice stretto pile-up at the climax --------------------------

namespace {

// A climax that piled a second follower into the third voice shows up as two
// StrettoDecls sharing one leader entry tick with distinct follower voices and
// distinct entry delays. Reports the shared leader tick via `out` and returns
// true when such a window exists.
bool threeVoiceStrettoLeaderTick(const HarnessFixture& fx, Tick* out) {
  const auto& strettos = fx.material.stretto_entries;
  for (std::size_t idx = 0; idx < strettos.size(); ++idx) {
    for (std::size_t peer = idx + 1; peer < strettos.size(); ++peer) {
      if (strettos[idx].leader_entry_tick != strettos[peer].leader_entry_tick) {
        continue;
      }
      if (strettos[idx].follower_voice != strettos[peer].follower_voice &&
          strettos[idx].follower_entry_tick != strettos[peer].follower_entry_tick) {
        *out = strettos[idx].leader_entry_tick;
        return true;
      }
    }
  }
  return false;
}

}  // namespace

// The climax cycle can state the subject in ALL THREE voices: the middle-entry
// leader plus two stretto followers, at staggered delays. At least one seed in
// 1..40 must commit a second follower at both 64 and 96 bars (otherwise the
// three-voice pile-up feature is dead), and every committing build must
// validate with three overlapping subject statements sharing the leader window.
TEST(FormFugueTest, ThreeVoiceStrettoPilesUpAtClimax) {
  for (std::uint16_t bars : {static_cast<std::uint16_t>(64), static_cast<std::uint16_t>(96)}) {
    bool committed = false;
    for (std::uint32_t seed = 1; seed <= 40 && !committed; ++seed) {
      for (bool minor : {false, true}) {
        const HarnessFixture fx = buildFixture(FormType::Fugue, seed, minor, bars);
        Tick leader_tick = 0;
        if (!threeVoiceStrettoLeaderTick(fx, &leader_tick)) {
          continue;
        }
        committed = true;

        // The two followers share the leader window with distinct voices/delays.
        std::set<VoiceId> follower_voices;
        std::set<Tick> follower_ticks;
        VoiceId leader_voice = 0;
        Tick leader_len = 0;
        int followers_here = 0;
        for (const auto& stretto : fx.material.stretto_entries) {
          if (stretto.leader_entry_tick != leader_tick) {
            continue;
          }
          ++followers_here;
          leader_voice = stretto.leader_voice;
          leader_len = stretto.leader_length_ticks;
          follower_voices.insert(stretto.follower_voice);
          follower_ticks.insert(stretto.follower_entry_tick);
          // Each follower enters strictly inside the leader window (overlap).
          EXPECT_GT(stretto.follower_entry_tick, leader_tick);
          EXPECT_LT(stretto.follower_entry_tick, leader_tick + stretto.leader_length_ticks);
        }
        EXPECT_EQ(followers_here, 2) << "seed " << seed << " bars " << bars;
        EXPECT_EQ(follower_voices.size(), 2u) << "followers must occupy distinct voices";
        EXPECT_EQ(follower_ticks.size(), 2u) << "followers must enter at distinct delays";
        EXPECT_EQ(follower_voices.count(leader_voice), 0u) << "a follower doubled the leader voice";

        // The leader is a genuine middle-entry subject statement in the window,
        // so leader + two followers = three overlapping subject statements.
        bool leader_statement = false;
        for (const auto& decl : fx.material.middle_entries) {
          if (decl.voice != leader_voice) {
            continue;
          }
          for (const auto& note : decl.notes) {
            if (note.start_tick >= leader_tick && note.start_tick < leader_tick + leader_len) {
              leader_statement = true;
            }
          }
        }
        EXPECT_TRUE(leader_statement) << "no leader subject statement in the climax window";

        const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
        EXPECT_TRUE(r.validation.failures.empty())
            << "seed " << seed << (minor ? " minor" : " major") << " bars " << bars
            << " first failure="
            << (r.validation.failures.empty() ? "" : r.validation.failures.front().rule_id);
        break;
      }
    }
    EXPECT_TRUE(committed) << "no seed in 1..40 committed a second stretto follower at " << bars
                           << " bars; the three-voice pile-up feature is dead";
  }
}

// A development with >= 4 entry cycles that passes the corpus-rate gate restates
// a single-follower stretto in the last entry cycle before the coda -- a SECOND
// stretto moment, distinct from the climax cycle. Seed 1 (seed % 23 = 1, under
// the kStrettoRate threshold) at 64 bars has six entry cycles, so it carries the
// climax stretto AND a pre-coda stretto at two distinct leader ticks.
TEST(FormFugueTest, SecondStrettoMomentRestatesBeforeCoda) {
  // Two distinct leader ticks = the climax cycle plus a separate pre-coda cycle
  // (a three-voice pile-up shares ONE leader tick, so this is a second moment).
  // Each moment is placed on its own terms, so a seed that states one may fail
  // to state the other; the reprise is looked for over a seed range and pinned
  // by how many seeds carry it.
  std::size_t with_second_moment = 0;
  for (std::uint32_t seed = 1; seed <= 12; ++seed) {
    const HarnessFixture fx = buildFixture(FormType::Fugue, seed, false, 64);
    std::set<Tick> leader_ticks;
    for (const auto& stretto : fx.material.stretto_entries) {
      leader_ticks.insert(stretto.leader_entry_tick);
      // Every follower still overlaps its own leader window.
      EXPECT_GT(stretto.follower_entry_tick, stretto.leader_entry_tick) << "seed " << seed;
      EXPECT_LT(stretto.follower_entry_tick,
                stretto.leader_entry_tick + stretto.leader_length_ticks)
          << "seed " << seed;
    }
    if (leader_ticks.size() >= 2u) {
      ++with_second_moment;
    }

    const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
    EXPECT_TRUE(r.validation.failures.empty())
        << "seed " << seed << ": "
        << (r.validation.failures.empty() ? "" : r.validation.failures.front().rule_id);
    EXPECT_FALSE(hasRule(r.validation, "stretto_overlap_valid")) << "seed " << seed;
  }
  EXPECT_EQ(with_second_moment, 6u) << "the pre-coda stretto reprise changed how often it lands";
}

// The dominant pedal is proportional to development weight: any development with
// >= 2 entry-carrying cycles admits it. A 30-bar fugue (below the former N >= 32
// gate, so previously pedal-less) has two entry cycles, so a suitable seed now
// declares a dominant pedal; a fugue with < 2 entry cycles (16 or 24 bars) still
// declares none.
TEST(FormFugueTest, PedalPointIsProportionalToEntryCycles) {
  // 30 bars, seed 4 minor: two entry cycles, the climax stretto vacates its
  // slot, and the dominant pedal lands on the last entry cycle before the coda.
  const HarnessFixture with_pedal = buildFixture(FormType::Fugue, 4, true, 30);
  EXPECT_FALSE(with_pedal.material.pedal_points.empty())
      << "30-bar fugue with two entry cycles declared no dominant pedal";
  const ComposeResult r_with =
      Composer{}.run(with_pedal.material, with_pedal.harmony, with_pedal.voice_plan);
  EXPECT_TRUE(r_with.validation.failures.empty())
      << (r_with.validation.failures.empty() ? "" : r_with.validation.failures.front().rule_id);

  // Fewer than two entry cycles: no pedal regardless of seed/mode.
  for (std::uint16_t bars : {static_cast<std::uint16_t>(16), static_cast<std::uint16_t>(24)}) {
    for (std::uint32_t seed = 1; seed <= 6; ++seed) {
      for (bool minor : {false, true}) {
        const HarnessFixture fx = buildFixture(FormType::Fugue, seed, minor, bars);
        EXPECT_TRUE(fx.material.pedal_points.empty())
            << "bars " << bars << " seed " << seed << (minor ? " minor" : " major")
            << " declared a pedal with < 2 entry cycles";
      }
    }
  }
}

// The stretto-density and pedal changes are all development-section, so the
// whole fugue family stays valid across the seed / length / mode matrix.
TEST(FormFugueTest, StrettoDensityAndPedalStayValidAcrossMatrix) {
  for (FormType form : {FormType::Fugue, FormType::PreludeAndFugue}) {
    for (std::uint32_t seed = 1; seed <= 10; ++seed) {
      for (std::uint16_t bars : {static_cast<std::uint16_t>(24), static_cast<std::uint16_t>(64),
                                 static_cast<std::uint16_t>(96)}) {
        for (bool minor : {false, true}) {
          const HarnessFixture fx = buildFixture(form, seed, minor, bars);
          const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
          EXPECT_TRUE(r.validation.failures.empty())
              << "form " << static_cast<int>(form) << " seed " << seed
              << (minor ? " minor" : " major") << " bars " << bars << " first failure="
              << (r.validation.failures.empty() ? "" : r.validation.failures.front().rule_id);
        }
      }
    }
  }
}

// --- 5. Final bars cadence on the tonic; Picardy when minor + even seed -----

TEST(FormFugueTest, CodaCadencesOnTonic) {
  for (std::uint32_t seed : kSeeds) {
    for (bool minor : {false, true}) {
      const std::uint16_t bars = naturalBars(FormType::Fugue);
      const HarnessFixture fx = buildFixture(FormType::Fugue, seed, minor, bars);
      ASSERT_FALSE(fx.material.coda_extensions.empty());
      const CodaDecl& coda = fx.material.coda_extensions.front();
      ASSERT_FALSE(coda.notes.empty());
      // The final coda note is the tonic (pitch class 0).
      EXPECT_EQ(coda.notes.back().pitch % 12, 0)
          << "seed " << seed << (minor ? " minor" : " major") << " coda does not end on tonic";
      // A perfect cadence, or its Picardy form, is annotated at the final bar
      // downbeat.
      const bool picardy = minor && detail::usePicardy(seed);
      const CadenceType final_type = picardy ? CadenceType::PicardyThird : CadenceType::Perfect;
      bool has_final_cadence = false;
      const Tick last_bar_tick = static_cast<Tick>(bars - 1) * kBar;
      for (const auto& cadence : fx.harmony.cadences) {
        if (cadence.tick == last_bar_tick && cadence.type == final_type) {
          has_final_cadence = true;
        }
      }
      EXPECT_TRUE(has_final_cadence) << "missing final perfect cadence";

      const auto final_chord =
          std::find_if(fx.harmony.chords.begin(), fx.harmony.chords.end(),
                       [&](const ChordEvent& chord) { return chord.start_tick == last_bar_tick; });
      ASSERT_NE(final_chord, fx.harmony.chords.end());
      EXPECT_EQ(final_chord->is_picardy, picardy);
      EXPECT_EQ(final_chord->quality,
                (minor && !picardy) ? ChordQuality::Minor : ChordQuality::Major);

      const auto dominant = std::find_if(
          fx.harmony.chords.begin(), fx.harmony.chords.end(), [&](const ChordEvent& chord) {
            return chord.start_tick == last_bar_tick - kBar + kTicksPerBeat;
          });
      ASSERT_NE(dominant, fx.harmony.chords.end());
      EXPECT_EQ(dominant->quality, ChordQuality::Dominant7);

      // Picardy raises the major third (E, pc 4) into the close when minor +
      // even seed; the V1 inner voice holds the closing third (the V0 landing
      // holds only the tonic), so the scan covers the figuration sections.
      if (minor && detail::usePicardy(seed)) {
        bool saw_major_third = false;
        for (const auto& section : fx.material.figuration_sections) {
          for (const auto& note : section.notes) {
            if (note.start_tick >= last_bar_tick && note.pitch % 12 == 4) {
              saw_major_third = true;
            }
          }
        }
        EXPECT_TRUE(saw_major_third) << "seed " << seed << " minor: Picardy third absent";
      }
    }
  }
}

// The top voice closes on the tonic well below the piece's highest note, reached
// as a line: the last body tone moves into the cadence by less than a major sixth.
TEST(FormFugueTest, FinalTonicSitsBelowThePieceHigh) {
  for (FormType form : {FormType::Fugue, FormType::PreludeAndFugue, FormType::ToccataAndFugue,
                        FormType::FantasiaAndFugue}) {
    for (std::uint32_t seed : {1u, 5u, 42u, 99u}) {
      for (bool minor : {false, true}) {
        const HarnessFixture fx = buildFixture(form, seed, minor, naturalBars(form));
        const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
        ASSERT_FALSE(r.notes.empty());
        Tick end = 0;
        int high = 0;
        for (const NoteEvent& note : r.notes) {
          end = std::max(end, note.start_tick + note.duration);
          high = std::max(high, static_cast<int>(note.pitch));
        }
        const Tick penult = (end - 1) / kBar * kBar - kBar;
        const NoteEvent* last = nullptr;
        const NoteEvent* body_last = nullptr;
        const NoteEvent* coda_first = nullptr;
        for (const NoteEvent& note : r.notes) {
          if (note.voice != 0 || note.source == BachNoteSource::Ornament)
            continue;
          if (last == nullptr || note.start_tick > last->start_tick)
            last = &note;
          if (note.start_tick < penult &&
              (body_last == nullptr || note.start_tick > body_last->start_tick))
            body_last = &note;
          if (note.start_tick >= penult &&
              (coda_first == nullptr || note.start_tick < coda_first->start_tick))
            coda_first = &note;
        }
        ASSERT_NE(last, nullptr);
        ASSERT_NE(body_last, nullptr);
        ASSERT_NE(coda_first, nullptr);
        const std::string cell = std::string(formTypeToString(form)) + " seed " +
                                 std::to_string(seed) + (minor ? " minor" : " major");
        EXPECT_EQ(last->pitch % 12, 0) << cell;
        EXPECT_GE(high - static_cast<int>(last->pitch), 9) << cell;
        const int seam = static_cast<int>(coda_first->pitch) - static_cast<int>(body_last->pitch);
        EXPECT_LT(std::abs(seam), 9) << cell;
      }
    }
  }
}

TEST(FormFugueTest, CodaHasActualCadentialSixFourResolution) {
  for (FormType form : {FormType::Fugue, FormType::PreludeAndFugue}) {
    const HarnessFixture fx = buildFixture(form, 42, false, naturalBars(form));
    ASSERT_FALSE(fx.harmony.cadential_six_fours.empty());
    const CadentialSixFour& six_four = fx.harmony.cadential_six_fours.back();
    EXPECT_EQ(six_four.type, SixFourType::Cadential);
    EXPECT_EQ(six_four.resolution_tick, six_four.tick + kTicksPerBeat);

    const auto i64 =
        std::find_if(fx.harmony.chords.begin(), fx.harmony.chords.end(),
                     [&](const ChordEvent& chord) { return chord.start_tick == six_four.tick; });
    ASSERT_NE(i64, fx.harmony.chords.end());
    EXPECT_TRUE(i64->has_degree);
    EXPECT_EQ(i64->degree, RomanNumeral::I);
    EXPECT_EQ(i64->inversion, ChordInversion::Second);

    const auto dominant = std::find_if(
        fx.harmony.chords.begin(), fx.harmony.chords.end(),
        [&](const ChordEvent& chord) { return chord.start_tick == six_four.resolution_tick; });
    ASSERT_NE(dominant, fx.harmony.chords.end());
    EXPECT_TRUE(dominant->has_degree);
    EXPECT_EQ(dominant->degree, RomanNumeral::V);

    const auto coda = std::find_if(fx.material.coda_extensions.begin(),
                                   fx.material.coda_extensions.end(), [&](const CodaDecl& decl) {
                                     return decl.voice == 0 &&
                                            std::any_of(decl.notes.begin(), decl.notes.end(),
                                                        [&](const MaterialNote& note) {
                                                          return note.start_tick == six_four.tick;
                                                        });
                                   });
    ASSERT_NE(coda, fx.material.coda_extensions.end());
    const auto i64_note =
        std::find_if(coda->notes.begin(), coda->notes.end(),
                     [&](const MaterialNote& note) { return note.start_tick == six_four.tick; });
    const auto dominant_note = std::find_if(
        coda->notes.begin(), coda->notes.end(),
        [&](const MaterialNote& note) { return note.start_tick == six_four.resolution_tick; });
    ASSERT_NE(i64_note, coda->notes.end());
    ASSERT_NE(dominant_note, coda->notes.end());
    EXPECT_EQ(i64_note->pitch % 12, 0);
    EXPECT_EQ(dominant_note->pitch % 12, 11);

    const auto bass =
        std::find_if(fx.material.figuration_sections.begin(), fx.material.figuration_sections.end(),
                     [&](const auto& section) {
                       return section.voice == 2 && section.start_tick == six_four.tick;
                     });
    ASSERT_NE(bass, fx.material.figuration_sections.end());
    const auto bass_note =
        std::find_if(bass->notes.begin(), bass->notes.end(),
                     [&](const MaterialNote& note) { return note.start_tick == six_four.tick; });
    ASSERT_NE(bass_note, bass->notes.end());
    EXPECT_EQ(bass_note->pitch % 12, 7);
  }
}

TEST(FormFugueTest, MiddleEntriesDeclareAndReleaseRelatedKeyPivots) {
  const HarnessFixture fx = buildFixture(FormType::Fugue, 42, false, 64);
  ASSERT_FALSE(fx.harmony.modulations.empty());
  bool saw_pivot = false;
  bool saw_return = false;
  bool saw_secondary = false;
  for (const ModulationEvent& modulation : fx.harmony.modulations) {
    if (modulation.type == ModulationType::Pivot) {
      saw_pivot = true;
      EXPECT_NE(modulation.from_tonic_pc, modulation.to_tonic_pc);
      EXPECT_LT(modulation.tick, 64u * kBar);
    }
    if (modulation.type == ModulationType::Phrase && modulation.to_tonic_pc == 0) {
      saw_return = true;
    }
  }
  for (std::size_t index = 0; index + 1 < fx.harmony.chords.size(); ++index) {
    const ChordEvent& chord = fx.harmony.chords[index];
    if (!chord.has_secondary_of) {
      continue;
    }
    saw_secondary = true;
    EXPECT_TRUE(fx.harmony.chords[index + 1].has_degree);
    EXPECT_EQ(fx.harmony.chords[index + 1].degree, chord.secondary_of);
  }
  EXPECT_TRUE(saw_pivot);
  EXPECT_TRUE(saw_return);
  EXPECT_TRUE(saw_secondary);
}

// --- 6. Middle-entry related-key degrees follow the rotation table ----------

TEST(FormFugueTest, MiddleEntryKeyPlanRotates) {
  // A 128-bar fugue maximizes the development cycle count, exercising the full
  // I / V / vi / IV degree rotation. The expected degree of cycle k is the
  // rotation table value for k % 4.
  const HarnessFixture fx = buildFixture(FormType::Fugue, 42, false, 128);
  ASSERT_FALSE(fx.material.middle_entries.empty());

  // Collect declared related keys; they must all be members of {I,V,vi,IV} =
  // {0,7,9,5} pitch classes (the rotation table's range).
  const std::set<std::uint8_t> allowed = {0, 7, 9, 5};
  for (const auto& decl : fx.material.middle_entries) {
    EXPECT_TRUE(allowed.count(decl.related_key_pc) > 0)
        << "middle-entry related key " << static_cast<int>(decl.related_key_pc)
        << " is outside the I/V/vi/IV rotation";
  }

  // The middle-entry-carrying voice rotates across V0 / V1 / V2 (more than one
  // distinct carrying voice appears for a long development).
  std::set<VoiceId> carrying_voices;
  for (const auto& span : fx.voice_plan.spans) {
    if (span.intent == VoiceIntent::MiddleEntryCarrier) {
      carrying_voices.insert(span.voice);
    }
  }
  EXPECT_GE(carrying_voices.size(), 2u) << "middle entry does not rotate carrying voice";
}

TEST(FormFugueTest, MinorMiddleEntriesUseMinorSubjectAndStayInContext) {
  // Minor development rotates v / III / iv and may use both b7 on descent
  // and the raised leading tone on a dominant approach. It must never fall
  // back to the major catalog or introduce a foreign accidental.
  const std::set<int> minor_context = {0, 2, 3, 5, 7, 8, 10, 11};
  const std::set<std::uint8_t> related_keys = {3, 5, 7};
  for (std::uint32_t seed : kSeeds) {
    const HarnessFixture fx = buildFixture(FormType::Fugue, seed, true, 128);
    ASSERT_FALSE(fx.material.middle_entries.empty());
    for (const auto& decl : fx.material.middle_entries) {
      EXPECT_TRUE(related_keys.count(decl.related_key_pc) > 0)
          << "seed " << seed << ": unexpected minor related key "
          << static_cast<int>(decl.related_key_pc);
      for (const auto& note : decl.notes) {
        EXPECT_TRUE(minor_context.count(note.pitch % 12) > 0)
            << "seed " << seed << ": minor middle-entry pitch " << static_cast<int>(note.pitch)
            << " leaves the C-minor context";
      }
    }
  }
}

// The dominant-pedal cycle must stay a three-voice texture: held pedal,
// subject statement, and a figuration counterline in the remaining voice.
// Without the counterline the cycle is two voices, and once the subject
// reaches its long-note tail the pedal bars decay to one or two attacks per
// bar -- an audible collapse at the very spot that should build to the coda.
TEST(FormFugueTest, PedalCycleKeepsThreeVoiceTexture) {
  for (std::uint16_t bars : {static_cast<std::uint16_t>(84), static_cast<std::uint16_t>(128)}) {
    for (std::uint32_t seed : {8u, 42u}) {
      const HarnessFixture fx = buildFixture(FormType::Fugue, seed, false, bars);
      ASSERT_FALSE(fx.material.pedal_points.empty())
          << "seed " << seed << " bars " << bars << ": no dominant pedal declared";
      const PedalPointDecl& pedal = fx.material.pedal_points.front();
      const Tick window_lo = pedal.start_tick;
      const Tick window_hi = pedal.start_tick + pedal.duration;
      const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
      std::array<int, 3> onsets = {0, 0, 0};
      for (const auto& note : r.notes) {
        if (note.start_tick >= window_lo && note.start_tick < window_hi && note.voice < 3) {
          ++onsets[note.voice];
        }
      }
      int free_voice_onsets = 0;
      for (int v = 0; v < 3; ++v) {
        EXPECT_GE(onsets[static_cast<std::size_t>(v)], 1)
            << "seed " << seed << " bars " << bars << ": voice " << v
            << " is silent through the pedal cycle";
        if (v != static_cast<int>(pedal.voice)) {
          free_voice_onsets = std::max(free_voice_onsets, onsets[static_cast<std::size_t>(v)]);
        }
      }
      // The busier non-pedal voice must be a genuine counterline (the entry
      // voice thins to long notes in the subject tail, so the floor sits on
      // the figuration voice).
      EXPECT_GE(free_voice_onsets, 6)
          << "seed " << seed << " bars " << bars << ": pedal cycle has no counterline";
    }
  }
}

// A figuration line must never STAY collapsed into a two-pitch oscillation:
// the consonance / harshness / parallel vetoes against a sounding theme entry
// can shrink the wave's admissible set to two tones, and an a-b-a-b wobble
// that persists across bars reads as a stuck mechanism rather than a line
// (the wave's wobble breaker escapes to a farther chord tone instead). A
// SINGLE such bar is admissible -- a one-bar written-out alternation over a
// stable chord is an idiomatic trill figure -- so only two or more
// consecutive collapsed bars fail.
TEST(FormFugueTest, FigurationBarsNeverStayCollapsedOnTwoPitchOscillation) {
  for (FormType form : {FormType::Fugue, FormType::PreludeAndFugue}) {
    for (std::uint32_t seed : {1u, 8u, 12u, 42u, 99u}) {
      for (std::uint16_t bars : {static_cast<std::uint16_t>(84), static_cast<std::uint16_t>(128)}) {
        const HarnessFixture fx = buildFixture(form, seed, false, bars);
        for (const auto& section : fx.material.figuration_sections) {
          std::map<Tick, std::set<int>> bar_pitches;
          std::map<Tick, int> bar_counts;
          for (const auto& note : section.notes) {
            const Tick bar = note.start_tick / kBar;
            bar_pitches[bar].insert(static_cast<int>(note.pitch));
            ++bar_counts[bar];
          }
          Tick prev_collapsed_bar = -2;
          for (const auto& [bar, pitches] : bar_pitches) {
            if (bar_counts[bar] < 5 || pitches.size() >= 3u) {
              continue;  // sparse bars (quarter waves, section edges) cannot wobble audibly.
            }
            EXPECT_NE(bar, prev_collapsed_bar + 1)
                << "form " << static_cast<int>(form) << " seed " << seed << " bars " << bars
                << ": figuration voice " << static_cast<int>(section.voice) << " bars " << bar
                << "-" << bar + 1 << " stay collapsed on a two-pitch oscillation";
            prev_collapsed_bar = bar;
          }
        }
      }
    }
  }
}

// The vi middle entry is the relative NATURAL minor — a diatonic degree shift
// whose every pitch stays inside the home (C-major) scale. A real +9
// transposition would state it in A MAJOR, whose C#/F#/G# read as a second key
// against the home-key figuration around the entry.
// A minor stretto's leader is degree-shifted inside the home collection, so its
// followers stay there too: no real transposition to the dominant key whose
// raised 6th would strike a false relation against the leader.
TEST(FormFugueTest, MinorStrettoFollowersStayInTheHomeCollection) {
  const std::set<int> home_minor = {0, 2, 3, 5, 7, 8, 10, 11};  // with the leading tone
  std::size_t followers = 0;
  for (std::uint32_t seed = 1; seed <= 12; ++seed) {
    const HarnessFixture fx = buildFixture(FormType::Fugue, seed, true, 64);
    for (const StrettoDecl& stretto : fx.material.stretto_entries) {
      ++followers;
      for (const MaterialNote& note : stretto.follower_notes) {
        EXPECT_TRUE(home_minor.count(note.pitch % 12) > 0)
            << "seed " << seed << ": follower pitch " << static_cast<int>(note.pitch)
            << " leaves the home minor collection";
      }
    }
  }
  EXPECT_GT(followers, 0u);
}

// The vi entry is spelled in A minor: the home collection, plus G sharp where
// the subject's leading tone resolves up to the station's tonic.
TEST(FormFugueTest, ViMiddleEntryStaysInsideHomeScale) {
  const std::set<int> home_scale = {0, 2, 4, 5, 7, 9, 11};
  std::size_t raised_resolutions = 0;
  for (std::uint32_t seed : {8u, 42u, 99u}) {
    const HarnessFixture fx = buildFixture(FormType::Fugue, seed, false, 128);
    bool saw_vi = false;
    for (const auto& decl : fx.material.middle_entries) {
      if (decl.related_key_pc != 9) {
        continue;
      }
      saw_vi = true;
      for (std::size_t idx = 0; idx < decl.notes.size(); ++idx) {
        const int pitch = decl.notes[idx].pitch;
        if (pitch % 12 == 8) {
          const bool resolves =
              idx + 1 < decl.notes.size() && decl.notes[idx + 1].pitch == pitch + 1;
          EXPECT_TRUE(resolves) << "seed " << seed << ": vi G sharp at " << pitch
                                << " does not resolve to the station's tonic";
          ++raised_resolutions;
          continue;
        }
        EXPECT_TRUE(home_scale.count(pitch % 12) > 0)
            << "seed " << seed << ": vi middle-entry pitch " << pitch << " (pc " << pitch % 12
            << ") leaves the home scale";
      }
    }
    EXPECT_TRUE(saw_vi) << "seed " << seed << ": 128-bar fugue declared no vi middle entry";
  }
  EXPECT_GT(raised_resolutions, 0u) << "no vi entry kept its leading-tone resolution";
}

// A development long enough to spare a canonical restatement (>= 3 entry
// cycles) states the subject inverted in exactly ONE middle entry -- the
// melodic mirror in scale-degree space. A 64-bar fugue uses the uniform
// 8-bar schedule (six entry cycles), so the inverted cycle is deterministic
// across seeds and modes. Every other carrier window stays upright.
TEST(FormFugueTest, OneMiddleEntryIsDiatonicInversion) {
  for (std::uint32_t seed : kSeeds) {
    for (bool minor : {false, true}) {
      const HarnessFixture fx = buildFixture(FormType::Fugue, seed, minor, 64);
      const std::vector<int> upright = middleEntryCatalogSigns(seed, minor);
      const std::vector<int> inverted = negateSigns(upright);
      const std::vector<std::vector<int>> windows = middleEntryWindowSigns(fx);
      ASSERT_GE(windows.size(), 3u)
          << "seed " << seed << (minor ? " minor" : " major")
          << ": 64-bar fugue has too few middle-entry cycles to invert one";
      int inverted_count = 0;
      int upright_count = 0;
      for (const std::vector<int>& signs : windows) {
        if (signs == upright) {
          ++upright_count;
        } else if (signs == inverted) {
          ++inverted_count;
        } else {
          ADD_FAILURE() << "seed " << seed << (minor ? " minor" : " major")
                        << ": a middle-entry window is neither the upright subject "
                           "nor its diatonic inversion";
        }
      }
      EXPECT_EQ(inverted_count, 1) << "seed " << seed << (minor ? " minor" : " major")
                                   << ": expected exactly one inverted middle entry";
      EXPECT_EQ(upright_count, static_cast<int>(windows.size()) - 1)
          << "seed " << seed << (minor ? " minor" : " major")
          << ": non-inverted middle entries must stay upright";
    }
  }
}

// The inverted middle entry must not break validation: the diatonic mirror
// stays inside the declared related key, so middle_entry_in_related_key and
// every other rule stay clean for development-heavy fugues and prelude+fugue
// pairs across a broad seed range.
TEST(FormFugueTest, InvertedMiddleEntryValidatesAcrossSeeds) {
  for (FormType form : {FormType::Fugue, FormType::PreludeAndFugue}) {
    for (std::uint32_t seed = 1; seed <= 10; ++seed) {
      for (bool minor : {false, true}) {
        const HarnessFixture fx = buildFixture(form, seed, minor, 96);
        const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
        EXPECT_TRUE(r.validation.failures.empty())
            << "form " << static_cast<int>(form) << " seed " << seed
            << (minor ? " minor" : " major") << " first failure="
            << (r.validation.failures.empty() ? "" : r.validation.failures.front().rule_id);
        EXPECT_FALSE(hasRule(r.validation, "middle_entry_in_related_key"))
            << "form " << static_cast<int>(form) << " seed " << seed
            << ": inverted entry left the related key";
      }
    }
  }
}

TEST(FormFugueTest, LongDevelopmentShipsAugmentationDiminutionAndVariantProvenance) {
  const HarnessFixture fx = buildFixture(FormType::Fugue, 42, false, 128);
  const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
  ASSERT_TRUE(r.validation.failures.empty())
      << (r.validation.failures.empty() ? "" : r.validation.failures.front().rule_id);

  const auto augment = static_cast<std::uint8_t>(motif_ops::EpisodeMotifTransform::Augment);
  const auto diminish = static_cast<std::uint8_t>(motif_ops::EpisodeMotifTransform::Diminish);
  const auto invert = static_cast<std::uint8_t>(motif_ops::EpisodeMotifTransform::Invert);
  int augmented_notes = 0;
  int diminished_notes = 0;
  bool augmented_stamped = false;
  bool diminished_stamped = false;
  bool inverted_stamped = false;
  for (const MiddleEntryDecl& decl : fx.material.middle_entries) {
    for (const MiddleEntryTransformRegion& region : decl.transform_regions) {
      if (region.transform == invert) {
        for (std::size_t index = 0; index < r.notes.size(); ++index) {
          if (r.notes[index].voice == decl.voice &&
              r.notes[index].start_tick >= region.start_tick &&
              r.notes[index].start_tick < region.end_tick &&
              (r.provenance[index].satisfied_rules & ruleBitMask(RuleBit::SubjectVariantApplied)) !=
                  0) {
            inverted_stamped = true;
          }
        }
        continue;
      }
      if (region.transform != augment && region.transform != diminish)
        continue;
      int* count = region.transform == augment ? &augmented_notes : &diminished_notes;
      bool* stamped = region.transform == augment ? &augmented_stamped : &diminished_stamped;
      for (std::size_t index = 0; index < r.notes.size(); ++index) {
        if (r.notes[index].voice != decl.voice || r.notes[index].start_tick < region.start_tick ||
            r.notes[index].start_tick >= region.end_tick) {
          continue;
        }
        ++*count;
        *stamped = *stamped || ((r.provenance[index].satisfied_rules &
                                 ruleBitMask(RuleBit::SubjectVariantApplied)) != 0);
      }
    }
  }
  EXPECT_GT(augmented_notes, 0);
  EXPECT_GT(diminished_notes, augmented_notes);
  EXPECT_TRUE(augmented_stamped);
  EXPECT_TRUE(diminished_stamped);
  EXPECT_TRUE(inverted_stamped);
}

// --- 6b. Recurring countersubject identity + fallback safety ---------------

namespace {

// Scale-degree index of a pitch in the home key: seven degrees per octave above
// its tonic plus the pitch's degree in it.
//
// A tone re-spelled for a stated key area is read back at the degree it was
// carried from. The re-spelling moves a tone to the nearest member of the local
// key without leaving the degree it occupies, and it raises rather than lowers,
// so the home tone a semitone BELOW is the one it stands for. Both readings
// then live in one degree space, which is what lets a window spelled in a
// station's key be compared with the home-key line it restates.
int homeDegreeIndex(int pitch, const KeyContext& home) {
  const int carried_from = degreeInKey(pitch, home) >= 0 ? pitch : pitch - 1;
  const int degree = degreeInKey(carried_from, home);
  if (degree < 0) {
    return -1;
  }
  const int relative = carried_from - static_cast<int>(home.tonic_pc);
  const int octave = relative >= 0 ? relative / 12 : (relative - 11) / 12;
  return 7 * octave + degree;
}

// Degree-space interval sequence between consecutive notes. Carrying the
// canonical line to a station -- a constant number of degrees plus whole
// octaves, then the transposition into that station's key -- preserves this
// sequence, so a committed restatement matches the canonical exactly.
std::vector<int> degreeIntervals(const HarnessFixture& fx, const std::vector<MaterialNote>& notes) {
  const KeyContext home{static_cast<std::uint8_t>(fx.harmony.tonic_pc % 12), fx.harmony.is_minor};
  std::vector<int> intervals;
  for (std::size_t idx = 1; idx < notes.size(); ++idx) {
    intervals.push_back(homeDegreeIndex(notes[idx].pitch, home) -
                        homeDegreeIndex(notes[idx - 1].pitch, home));
  }
  return intervals;
}

// Countersubject notes whose onset falls in [start, end).
std::vector<MaterialNote> countersubjectNotesIn(const HarnessFixture& fx, Tick start, Tick end) {
  std::vector<MaterialNote> notes;
  for (const auto& note : fx.material.countersubject) {
    if (note.start_tick >= start && note.start_tick < end) {
      notes.push_back(note);
    }
  }
  return notes;
}

}  // namespace

// The fugue states ONE canonical countersubject (the exposition answer
// counterline) and restates it against later entries by octave-invertible
// degree shift into the entry key. Every committed middle-entry restatement
// therefore reproduces the canonical line's degree-space interval sequence
// exactly. At least one window must commit across the tested seeds -- if all
// fall back, the recurring-identity feature is dead.
TEST(FormFugueTest, RecurringCountersubjectRestatesCanonicalIdentity) {
  int total_committed = 0;
  int total_windows = 0;
  for (std::uint32_t seed : {1u, 5u, 42u}) {
    const HarnessFixture fx = buildFixture(FormType::Fugue, seed, false, 64);
    // Canonical countersubject = the exposition answer counterline (V0, bars 4-8).
    const std::vector<int> canonical_intervals =
        degreeIntervals(fx, countersubjectNotesIn(fx, 4 * kBar, 8 * kBar));
    ASSERT_FALSE(canonical_intervals.empty()) << "seed " << seed << ": no canonical countersubject";

    for (const auto& span : fx.voice_plan.spans) {
      if (span.intent != VoiceIntent::CountersubjectCarrier || span.start_tick < 12 * kBar) {
        continue;  // only development (middle-entry) countersubject windows.
      }
      ++total_windows;
      const std::vector<int> window_intervals =
          degreeIntervals(fx, countersubjectNotesIn(fx, span.start_tick, span.end_tick));
      if (window_intervals == canonical_intervals) {
        ++total_committed;
      }
    }
  }
  EXPECT_GT(total_windows, 0) << "no middle-entry countersubject windows found";
  EXPECT_GT(total_committed, 0)
      << "recurring countersubject never committed across seeds {1,5,42}; the feature is dead";
}

// The reactive fallback keeps every combination valid: whenever a restatement
// would combine dissonantly with the entry line the window falls back to a
// consonant/contrary counterline, so validation stays Ok across a broad seed
// range for both fugue forms in major and minor at development length.
TEST(FormFugueTest, RecurringCountersubjectFallbackStaysValid) {
  for (FormType form : {FormType::Fugue, FormType::PreludeAndFugue}) {
    for (std::uint32_t seed = 1; seed <= 10; ++seed) {
      for (bool minor : {false, true}) {
        const HarnessFixture fx = buildFixture(form, seed, minor, 64);
        const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
        EXPECT_TRUE(r.validation.failures.empty())
            << "form " << static_cast<int>(form) << " seed " << seed
            << (minor ? " minor" : " major") << " first failure="
            << (r.validation.failures.empty() ? "" : r.validation.failures.front().rule_id);
      }
    }
  }
}

namespace {

// Letter (diatonic step) of a pitch in the key declared where it sounds, so a
// restatement and the line it came from are each read in their own key.
int letterInLocalKey(const HarnessFixture& fx, int pitch, Tick tick) {
  const KeyContext key = localKeyAt(fx.harmony, tick);
  return detail::diatonicLetter(pitch, key.tonic_pc,
                                key.is_minor ? detail::Mode::Minor : detail::Mode::Major);
}

int soundingAt(const std::vector<MaterialNote>& notes, Tick tick) {
  for (const MaterialNote& note : notes) {
    if (note.start_tick <= tick && tick < note.start_tick + note.duration) {
      return note.pitch;
    }
  }
  return -1;
}

// The thematic line a countersubject window sounds against: the third entry or
// a middle entry, whichever states in [start, end).
std::vector<MaterialNote> entryNotesIn(const HarnessFixture& fx, Tick start, Tick end) {
  std::vector<MaterialNote> notes;
  const auto take = [&](const std::vector<MaterialNote>& line) {
    for (const MaterialNote& note : line) {
      if (note.start_tick >= start && note.start_tick < end) {
        notes.push_back(note);
      }
    }
  };
  take(fx.material.subject);
  for (const MiddleEntryDecl& decl : fx.material.middle_entries) {
    take(decl.notes);
  }
  std::sort(notes.begin(), notes.end(), [](const MaterialNote& left, const MaterialNote& right) {
    return left.start_tick < right.start_tick;
  });
  return notes;
}

bool insideTransform(const HarnessFixture& fx, Tick tick, motif_ops::EpisodeMotifTransform kind) {
  for (const MiddleEntryDecl& decl : fx.material.middle_entries) {
    for (const MiddleEntryTransformRegion& region : decl.transform_regions) {
      if (region.transform == static_cast<std::uint8_t>(kind) && tick >= region.start_tick &&
          tick < region.end_tick) {
        return true;
      }
    }
  }
  return false;
}

}  // namespace

// The canonical countersubject is derived against the answer, so wherever it is
// restated it must keep, letter for letter, the interval it had to the answer
// note under it -- at the third entry, at a station spelled as its own key and
// at a minor station degree-shifted inside the home collection. A mirrored
// entry is not the line it was derived against and never takes the restatement.
// Notes where a tonal answer departs from the real one are skipped: the line was
// derived against the tonal head there.
TEST(FormFugueTest, RestatedCountersubjectKeepsItsIntervalsToTheAnswer) {
  int restated_third = 0;
  int restated_major_station = 0;
  int restated_minor_station = 0;
  for (bool minor : {false, true}) {
    for (std::uint16_t bars : {std::uint16_t{44}, std::uint16_t{64}, std::uint16_t{128}}) {
      for (std::uint32_t seed = 1; seed <= 10; ++seed) {
        const HarnessFixture fx = buildFixture(FormType::Fugue, seed, minor, bars);
        const std::vector<MaterialNote> canonical = countersubjectNotesIn(fx, 4 * kBar, 8 * kBar);
        ASSERT_FALSE(canonical.empty());
        const std::vector<MaterialNote>& answer =
            fx.material.use_tonal_answer ? fx.material.tonal_answer : fx.material.answer;
        std::vector<int> canonical_rel;
        for (const MaterialNote& note : canonical) {
          const int under = soundingAt(answer, note.start_tick);
          const bool tonal_head = fx.material.use_tonal_answer &&
                                  under != soundingAt(fx.material.answer, note.start_tick);
          canonical_rel.push_back(under < 0 || tonal_head
                                      ? -1
                                      : ((letterInLocalKey(fx, note.pitch, note.start_tick) -
                                          letterInLocalKey(fx, under, note.start_tick)) %
                                             7 +
                                         7) %
                                            7);
        }
        for (const Span& span : fx.voice_plan.spans) {
          if (span.intent != VoiceIntent::CountersubjectCarrier || span.start_tick < 8 * kBar) {
            continue;
          }
          const std::vector<MaterialNote> window =
              countersubjectNotesIn(fx, span.start_tick, span.end_tick);
          const std::vector<MaterialNote> entry = entryNotesIn(fx, span.start_tick, span.end_tick);
          if (window.size() != canonical.size() || entry.empty()) {
            continue;
          }
          // A restatement is the canonical line note for note in rhythm, moved
          // by one constant number of letters.
          bool restated = true;
          const int shift = letterInLocalKey(fx, window[0].pitch, window[0].start_tick) -
                            letterInLocalKey(fx, canonical[0].pitch, canonical[0].start_tick);
          for (std::size_t idx = 0; restated && idx < window.size(); ++idx) {
            restated =
                window[idx].duration == canonical[idx].duration &&
                window[idx].start_tick - span.start_tick ==
                    canonical[idx].start_tick - canonical[0].start_tick &&
                letterInLocalKey(fx, window[idx].pitch, window[idx].start_tick) -
                        letterInLocalKey(fx, canonical[idx].pitch, canonical[idx].start_tick) ==
                    shift;
          }
          if (insideTransform(fx, span.start_tick, motif_ops::EpisodeMotifTransform::Invert)) {
            EXPECT_FALSE(restated) << "seed " << seed << " bars " << bars
                                   << ": the countersubject was restated against an inverted entry";
            continue;
          }
          if (!restated) {
            continue;
          }
          for (std::size_t idx = 0; idx < window.size(); ++idx) {
            const int under = soundingAt(entry, window[idx].start_tick);
            if (canonical_rel[idx] < 0 || under < 0) {
              continue;
            }
            const int rel = ((letterInLocalKey(fx, window[idx].pitch, window[idx].start_tick) -
                              letterInLocalKey(fx, under, window[idx].start_tick)) %
                                 7 +
                             7) %
                            7;
            EXPECT_EQ(rel, canonical_rel[idx])
                << (minor ? "minor" : "major") << " seed " << seed << " bars " << bars
                << " window bar " << span.start_tick / kBar << " note " << idx;
          }
          if (span.start_tick < 12 * kBar) {
            ++restated_third;
          } else if (minor) {
            ++restated_minor_station;
          } else {
            ++restated_major_station;
          }
        }
      }
    }
  }
  EXPECT_GT(restated_third, 0);
  EXPECT_GT(restated_major_station, 0);
  EXPECT_GT(restated_minor_station, 0);
}

// Every key area the fugue declares contains the statement it brackets. A
// minor-mode station is degree-shifted inside the home collection, so it
// declares no key area at all; declaring the station's own key would name
// pitches -- the major dominant's leading tone, the minor iv's lowered sixth --
// that the entry contradicts.
TEST(FormFugueTest, DeclaredKeyAreasContainTheirStatements) {
  for (bool minor : {false, true}) {
    for (std::uint16_t bars : {std::uint16_t{44}, std::uint16_t{64}, std::uint16_t{128}}) {
      for (std::uint32_t seed = 1; seed <= 10; ++seed) {
        const HarnessFixture fx = buildFixture(FormType::Fugue, seed, minor, bars);
        const KeyContext home{static_cast<std::uint8_t>(fx.harmony.tonic_pc % 12),
                              fx.harmony.is_minor};
        const auto& modulations = fx.harmony.modulations;
        for (std::size_t idx = 0; idx < modulations.size(); ++idx) {
          const KeyContext key{static_cast<std::uint8_t>(modulations[idx].to_tonic_pc % 12),
                               modulations[idx].to_is_minor};
          if (key.tonic_pc == home.tonic_pc && key.is_minor == home.is_minor) {
            continue;
          }
          const Tick start = modulations[idx].tick;
          const Tick end = idx + 1 < modulations.size() ? modulations[idx + 1].tick : bars * kBar;
          const auto check = [&](const std::vector<MaterialNote>& line, const char* what) {
            for (const MaterialNote& note : line) {
              if (note.start_tick < start || note.start_tick >= end) {
                continue;
              }
              const int pitch_class = note.pitch % 12;
              const bool raised_leading_tone =
                  key.is_minor && pitch_class == (key.tonic_pc + 11) % 12;
              EXPECT_TRUE(inKey(note.pitch, key) || raised_leading_tone)
                  << (minor ? "minor" : "major") << " seed " << seed << " bars " << bars << ": "
                  << what << " pitch " << static_cast<int>(note.pitch) << " at bar "
                  << note.start_tick / kBar << " lies outside the declared key "
                  << static_cast<int>(key.tonic_pc) << (key.is_minor ? "m" : "M");
            }
          };
          for (const MiddleEntryDecl& decl : fx.material.middle_entries) {
            check(decl.notes, "middle entry");
          }
          check(fx.material.use_tonal_answer ? fx.material.tonal_answer : fx.material.answer,
                "answer");
        }
      }
    }
  }
}

// The answer declares the dominant key, so the harmony under it is spelled there
// too: every chord tone is a degree of that key, plain or raised in minor.
TEST(FormFugueTest, AnswerHarmonyLiesInItsDeclaredKey) {
  for (FormType form : {FormType::Fugue, FormType::PreludeAndFugue, FormType::ToccataAndFugue,
                        FormType::FantasiaAndFugue}) {
    for (bool minor : {false, true}) {
      for (std::uint16_t bars : {naturalBars(form), std::uint16_t{64}, std::uint16_t{128}}) {
        for (std::uint32_t seed = 1; seed <= 8; ++seed) {
          const HarnessFixture fx = buildFixture(form, seed, minor, bars);
          const auto answer = std::find_if(
              fx.voice_plan.spans.begin(), fx.voice_plan.spans.end(),
              [](const Span& span) { return span.intent == VoiceIntent::AnswerCarrier; });
          ASSERT_NE(answer, fx.voice_plan.spans.end());
          for (Tick tick = answer->start_tick; tick < answer->end_tick; tick += kBar) {
            const KeyContext key = localKeyAt(fx.harmony, tick);
            ASSERT_EQ(key.tonic_pc, 7) << "the answer sounds outside the dominant key";
            const detail::Mode mode = key.is_minor ? detail::Mode::Minor : detail::Mode::Major;
            const detail::PcMask chord = rule_helpers::chordPcsAt(fx.harmony, tick);
            ASSERT_NE(chord, 0);
            for (int pitch_class = 0; pitch_class < 12; ++pitch_class) {
              if ((chord & detail::pcBit(pitch_class)) == 0)
                continue;
              const int degree = (pitch_class + 12 - key.tonic_pc) % 12;
              const bool raised = key.is_minor && (degree == 9 || degree == 11);
              EXPECT_TRUE(raised || detail::inSpelledScale(pitch_class, key.tonic_pc, mode, 0))
                  << "form " << static_cast<int>(form) << (minor ? " minor" : " major") << " seed "
                  << seed << " bars " << bars << ": pitch class " << pitch_class << " in bar "
                  << (tick - answer->start_tick) / kBar << " of the answer";
            }
          }
        }
      }
    }
  }
}

// The minor answer reaches its own dominant as a plain major triad, while the v
// station later in the piece keeps the home collection's chords.
TEST(FormFugueTest, MinorAnswerReachesItsOwnDominant) {
  const detail::PcMask own_dominant =
      static_cast<detail::PcMask>(detail::pcBit(2) | detail::pcBit(6) | detail::pcBit(9));
  bool saw_v_station = false;
  for (FormType form : {FormType::Fugue, FormType::PreludeAndFugue}) {
    for (std::uint32_t seed = 1; seed <= 8; ++seed) {
      const HarnessFixture fx = buildFixture(form, seed, /*is_minor=*/true, 128);
      const auto answer =
          std::find_if(fx.voice_plan.spans.begin(), fx.voice_plan.spans.end(),
                       [](const Span& span) { return span.intent == VoiceIntent::AnswerCarrier; });
      ASSERT_NE(answer, fx.voice_plan.spans.end());
      EXPECT_EQ(rule_helpers::chordPcsAt(fx.harmony, answer->start_tick + 2 * kBar), own_dominant)
          << "form " << static_cast<int>(form) << " seed " << seed;
      for (const MiddleEntryDecl& decl : fx.material.middle_entries) {
        if (decl.related_key_pc != 7 || decl.notes.empty())
          continue;
        saw_v_station = true;
        const Tick entry = decl.notes.front().start_tick / kBar * kBar;
        for (Tick tick = entry; tick < entry + 4 * kBar; tick += kBar) {
          EXPECT_NE(rule_helpers::chordPcsAt(fx.harmony, tick), own_dominant)
              << "form " << static_cast<int>(form) << " seed " << seed;
        }
      }
    }
  }
  EXPECT_TRUE(saw_v_station);
}

// The respelling into the answer's key leaves a sixth raised to rise by step as it is.
TEST(FormFugueTest, CountersubjectKeepsItsRaisedSixthOverTheAnswer) {
  int raised_sixths = 0;
  for (std::uint32_t seed = 4; seed <= 7; ++seed) {
    const HarnessFixture fx = buildFixture(FormType::Fugue, seed, /*is_minor=*/true, 44);
    const std::vector<MaterialNote> line = countersubjectNotesIn(fx, 4 * kBar, 8 * kBar);
    for (std::size_t idx = 0; idx + 1 < line.size(); ++idx) {
      const KeyContext key = localKeyAt(fx.harmony, line[idx].start_tick);
      if (line[idx].pitch % 12 == (key.tonic_pc + 9) % 12 &&
          line[idx + 1].pitch == line[idx].pitch + 2)
        ++raised_sixths;
    }
  }
  EXPECT_GT(raised_sixths, 0);
}

// Where the answer sounds its lowered sixth, or left it less than a beat before, a raised sixth in
// the countersubject steps up. Later spelling must not raise a tone that was settled lowered.
TEST(FormFugueTest, CountersubjectStaysAsSettledBesideTheAnswersLoweredSixth) {
  for (const auto& [form, bars] : {std::pair{FormType::Fugue, std::uint16_t{44}},
                                   std::pair{FormType::PreludeAndFugue, std::uint16_t{72}}}) {
    int lowered = 0;
    for (const SubjectCharacter character :
         {SubjectCharacter::Restless, SubjectCharacter::Severe}) {
      for (std::uint32_t seed = 0; seed < 8; ++seed) {
        ComposeRequest req;
        req.form = form;
        req.seed = seed;
        req.is_minor = true;
        req.character = character;
        req.target_bars = bars;
        HarnessFixture fx;
        buildFormFixture(req, &fx);
        const auto& answer =
            fx.material.use_tonal_answer ? fx.material.tonal_answer : fx.material.answer;
        const Tick start = answer.front().start_tick;
        const std::vector<MaterialNote> line = countersubjectNotesIn(fx, start, start + 4 * kBar);
        for (std::size_t idx = 0; idx + 1 < line.size(); ++idx) {
          const MaterialNote& note = line[idx];
          const KeyContext key = localKeyAt(fx.harmony, note.start_tick);
          const bool meets_lowered =
              std::any_of(answer.begin(), answer.end(), [&](const MaterialNote& theme) {
                return theme.pitch % 12 == (key.tonic_pc + 8) % 12 &&
                       theme.start_tick <= note.start_tick &&
                       theme.start_tick + theme.duration + kTicksPerBeat > note.start_tick;
              });
          if (!meets_lowered)
            continue;
          lowered += note.pitch % 12 == (key.tonic_pc + 8) % 12 ? 1 : 0;
          if (note.pitch % 12 != (key.tonic_pc + 9) % 12)
            continue;
          const int rise = static_cast<int>(line[idx + 1].pitch) - static_cast<int>(note.pitch);
          EXPECT_TRUE(rise == 1 || rise == 2)
              << static_cast<int>(form) << " character " << static_cast<int>(character) << " seed "
              << seed << " tick " << note.start_tick;
        }
      }
    }
    EXPECT_GT(lowered, 0) << static_cast<int>(form);
  }
}

// While the answer sounds its raised seventh, no countersubject tone is the lowered one.
TEST(FormFugueTest, CountersubjectKeepsTheAnswersRaisedSeventh) {
  for (const auto& [form, bars] : {std::pair{FormType::Fugue, std::uint16_t{44}},
                                   std::pair{FormType::PreludeAndFugue, std::uint16_t{72}}}) {
    int checked = 0;
    for (std::uint32_t seed = 4; seed <= 7; ++seed) {
      ComposeRequest req;
      req.form = form;
      req.seed = seed;
      req.is_minor = true;
      req.character = SubjectCharacter::Playful;
      req.target_bars = bars;
      HarnessFixture fx;
      buildFormFixture(req, &fx);
      const auto& answer =
          fx.material.use_tonal_answer ? fx.material.tonal_answer : fx.material.answer;
      for (const MaterialNote& theme : answer) {
        const KeyContext key = localKeyAt(fx.harmony, theme.start_tick);
        if (theme.pitch % 12 != (key.tonic_pc + 11) % 12)
          continue;
        for (const MaterialNote& note : fx.material.countersubject) {
          if (note.start_tick >= theme.start_tick + theme.duration ||
              note.start_tick + note.duration <= theme.start_tick)
            continue;
          ++checked;
          EXPECT_NE(note.pitch % 12, (key.tonic_pc + 10) % 12)
              << static_cast<int>(form) << " seed " << seed << " tick " << note.start_tick;
        }
      }
    }
    EXPECT_GT(checked, 0) << static_cast<int>(form);
  }
}

// No tone of the first line sounds on the pitch class of the answer's rising leading tone.
TEST(FormFugueTest, CountersubjectNeverDoublesTheMinorAnswersLeadingTone) {
  for (const auto& [form, bars] : {std::pair{FormType::Fugue, std::uint16_t{44}},
                                   std::pair{FormType::PreludeAndFugue, std::uint16_t{72}}}) {
    int met = 0;
    for (std::uint32_t seed = 0; seed < 8; ++seed) {
      ComposeRequest req;
      req.form = form;
      req.seed = seed;
      req.is_minor = true;
      req.target_bars = bars;
      HarnessFixture fx;
      buildFormFixture(req, &fx);
      const auto& answer =
          fx.material.use_tonal_answer ? fx.material.tonal_answer : fx.material.answer;
      for (std::size_t idx = 0; idx + 1 < answer.size(); ++idx) {
        const MaterialNote& lead = answer[idx];
        const KeyContext key = localKeyAt(fx.harmony, lead.start_tick);
        if (lead.pitch % 12 != (key.tonic_pc + 11) % 12 || answer[idx + 1].pitch != lead.pitch + 1)
          continue;
        for (const MaterialNote& note :
             countersubjectNotesIn(fx, lead.start_tick, lead.start_tick + lead.duration)) {
          ++met;
          EXPECT_NE(note.pitch % 12, lead.pitch % 12)
              << static_cast<int>(form) << " seed " << seed << " tick " << note.start_tick;
        }
      }
    }
    EXPECT_GT(met, 0) << static_cast<int>(form);
  }
}

// Every supported fugue length states a stretto, and a development with two or
// more entry cycles prolongs the dominant over a pedal. Both devices sit in a
// window that carries an entry, and so does the climax window the ornament pass
// reads.
TEST(FormFugueTest, EveryFugueLengthStatesAStrettoAndItsPedal) {
  constexpr std::array<SubjectCharacter, 4> kCharacters = {
      SubjectCharacter::Severe, SubjectCharacter::Playful, SubjectCharacter::Noble,
      SubjectCharacter::Restless};
  for (FormType form : {FormType::Fugue, FormType::PreludeAndFugue}) {
    for (std::uint16_t bars :
         {std::uint16_t{0}, std::uint16_t{20}, std::uint16_t{30}, std::uint16_t{84}}) {
      for (SubjectCharacter character : kCharacters) {
        for (bool minor : {false, true}) {
          for (std::uint32_t seed = 1; seed <= 5; ++seed) {
            ComposeRequest req;
            req.form = form;
            req.seed = seed;
            req.is_minor = minor;
            req.character = character;
            req.target_bars = bars;
            HarnessFixture fx;
            ASSERT_EQ(buildFormFixture(req, &fx), FormDirectorStatus::Ok);
            std::vector<Tick> entry_starts;
            for (const Span& span : fx.voice_plan.spans) {
              if (span.intent == VoiceIntent::MiddleEntryCarrier) {
                entry_starts.push_back(span.start_tick);
              }
            }
            const auto holds_entry = [&](Tick tick) {
              return std::find(entry_starts.begin(), entry_starts.end(), tick) !=
                     entry_starts.end();
            };
            const std::string where =
                std::string(formTypeToString(form)) + " bars " + std::to_string(bars) +
                " character " + std::to_string(static_cast<int>(character)) +
                (minor ? " minor" : " major") + " seed " + std::to_string(seed);
            EXPECT_FALSE(fx.material.stretto_entries.empty()) << where << ": no stretto";
            for (const StrettoDecl& stretto : fx.material.stretto_entries) {
              EXPECT_TRUE(holds_entry(stretto.leader_entry_tick)) << where;
            }
            EXPECT_TRUE(holds_entry(fx.climax_start_tick)) << where << ": climax off an entry";
            if (entry_starts.size() >= 2) {
              ASSERT_FALSE(fx.material.pedal_points.empty()) << where << ": no dominant pedal";
              EXPECT_TRUE(holds_entry(fx.material.pedal_points.front().start_tick)) << where;
            }
          }
        }
      }
    }
  }
}

// A countersubject over an entry in the bass never strikes a fourth above it
// on a bar downbeat: under the lowest voice a fourth is a second inversion,
// and every countersubject path ranks it as one.
TEST(FormFugueTest, CountersubjectOverABassEntryAvoidsDownbeatFourths) {
  struct Case {
    std::uint32_t seed;
    bool minor;
  };
  for (const Case& item : {Case{7, false}, Case{2, false}, Case{8, true}}) {
    const HarnessFixture fx =
        buildFixture(FormType::Fugue, item.seed, item.minor, naturalBars(FormType::Fugue));
    for (const Span& span : fx.voice_plan.spans) {
      if (span.intent != VoiceIntent::MiddleEntryCarrier &&
          span.intent != VoiceIntent::SubjectCarrier) {
        continue;
      }
      if (span.voice != 2) {
        continue;
      }
      const std::vector<MaterialNote> entry = entryNotesIn(fx, span.start_tick, span.end_tick);
      for (const MaterialNote& note : fx.material.countersubject) {
        if (note.start_tick < span.start_tick || note.start_tick >= span.end_tick ||
            note.start_tick % kBar != 0) {
          continue;
        }
        const int bass = soundingAt(entry, note.start_tick);
        EXPECT_FALSE(bass >= 0 && note.pitch > bass && (note.pitch - bass) % 12 == 5)
            << "seed " << item.seed << (item.minor ? " minor" : " major") << " bar "
            << note.start_tick / kBar << ": countersubject " << static_cast<int>(note.pitch)
            << " strikes a fourth over the bass entry " << bass;
      }
    }
  }
}

// --- 7. P&F: prelude / fugue split, no prelude subjects, downbeat anchoring --

TEST(FormFuguePreludeAndFugueTest, PreludeRegionHasNoSubjectsAndFugueOpensExposition) {
  const std::uint16_t bars = naturalBars(FormType::PreludeAndFugue);
  const HarnessFixture fx = buildFixture(FormType::PreludeAndFugue, 42, false, bars);

  // Find the section boundary: the first SubjectCarrier / AnswerCarrier start.
  Tick first_theme_tick = static_cast<Tick>(bars) * kBar;
  for (const auto& span : fx.voice_plan.spans) {
    if (span.intent == VoiceIntent::SubjectCarrier || span.intent == VoiceIntent::AnswerCarrier ||
        span.intent == VoiceIntent::MiddleEntryCarrier) {
      first_theme_tick = std::min(first_theme_tick, span.start_tick);
    }
  }
  ASSERT_LT(first_theme_tick, static_cast<Tick>(bars) * kBar) << "no fugue theme found";

  // The prelude region (before the boundary) carries only FigurationCarrier
  // spans -- no thematic carriers.
  for (const auto& span : fx.voice_plan.spans) {
    if (span.start_tick < first_theme_tick) {
      EXPECT_EQ(span.intent, VoiceIntent::FigurationCarrier)
          << "prelude region contains a non-figuration carrier";
    }
  }

  // The fugue region opens with a V0 SubjectCarrier at the boundary bar.
  bool v0_subject_at_boundary = false;
  const int boundary_bar = static_cast<int>(first_theme_tick / kBar);
  for (const auto& span : fx.voice_plan.spans) {
    if (span.voice == 0 && span.intent == VoiceIntent::SubjectCarrier &&
        static_cast<int>(span.start_tick / kBar) == boundary_bar) {
      v0_subject_at_boundary = true;
    }
  }
  EXPECT_TRUE(v0_subject_at_boundary) << "fugue does not open with a V0 subject at the boundary";
}

// --- 8. Per-beat vertical consonance (the quality-improvement contract) ------

namespace {

// True when the semitone distance folds to a consonant interval class
// (anything outside the scorer's dissonant set {m2,M2,TT,m7,M7}).
bool consonantInterval(int semis) {
  const int ic = ((std::abs(semis) % 12) + 12) % 12;
  return ic != 1 && ic != 2 && ic != 6 && ic != 10 && ic != 11;
}

// Latest-onset pitch of `voice` sounding at `tick`, or -1 when silent. Mirrors
// ThemeToneRegistry::soundingPitchInVoice over the composed NoteEvent stream so
// the consonance probes read exactly what plays at a beat.
int latestSoundingPitch(const std::vector<NoteEvent>& notes, VoiceId voice, Tick tick) {
  int pitch = -1;
  Tick best_start = 0;
  bool found = false;
  for (const auto& note : notes) {
    if (note.voice != voice) {
      continue;
    }
    if (note.start_tick <= tick && tick < note.start_tick + note.duration &&
        (!found || note.start_tick >= best_start)) {
      best_start = note.start_tick;
      pitch = note.pitch;
      found = true;
    }
  }
  return pitch;
}

// Declared suspensions whose rules hold and whose held tone sounds on a beat.
int suspensionsHeardOnBeats(const HarnessFixture& fx, const std::vector<NoteEvent>& notes) {
  const std::vector<SuspensionPattern> holding =
      test::holdingSuspensions(fx.harmony, notes, fx.material.suspension_patterns);
  return static_cast<int>(
      std::count_if(holding.begin(), holding.end(), [&](const SuspensionPattern& pattern) {
        return std::any_of(notes.begin(), notes.end(), [&](const NoteEvent& note) {
          const Tick beat =
              (std::max(note.start_tick, pattern.suspension_tick) + kTicksPerBeat - 1) /
              kTicksPerBeat * kTicksPerBeat;
          return beat < note.start_tick + note.duration &&
                 test::isSuspendedTone({pattern}, note, beat);
        });
      }));
}

// Declared suspensions whose dissonance spans a beat, whether or not they hold.
int suspensionsDeclaredOnBeats(const std::vector<SuspensionPattern>& patterns) {
  return static_cast<int>(
      std::count_if(patterns.begin(), patterns.end(), [](const SuspensionPattern& pattern) {
        const Tick beat =
            (pattern.suspension_tick + kTicksPerBeat - 1) / kTicksPerBeat * kTicksPerBeat;
        return beat < pattern.resolution_tick;
      }));
}

// The suspensions read as holding are those the Validator finds holding: its own tally, given
// one pattern, counts the held tone on every accent where it is foreign to the chord, or on none.
// The tally says nothing of a held tone inside the chord, so such a pattern is not cross-checked.
void expectHoldingAsTheValidatorFinds(const HarnessFixture& fx, const ComposeResult& result,
                                      const std::string& where) {
  for (const SuspensionPattern& pattern : fx.material.suspension_patterns) {
    NoteEvent held;
    held.voice = pattern.voice;
    held.pitch = pattern.suspension_pitch;
    held.start_tick = pattern.suspension_tick;
    held.duration = pattern.resolution_tick - pattern.suspension_tick;
    const int foreign =
        computeStrongBeatTally({held}, std::vector<NoteProvenance>(1), fx.harmony, {}, {}).sounding;
    const int counted =
        computeStrongBeatTally(result.notes, result.provenance, fx.harmony, {pattern}, {})
            .declared_suspension;
    const bool holds = !test::holdingSuspensions(fx.harmony, result.notes, {pattern}).empty();
    EXPECT_EQ(counted, holds ? foreign : 0) << where << " at " << pattern.suspension_tick;
  }
}

// Requires every declared suspension on a beat to hold and to be heard there.
void expectDeclaredSuspensionsHold(const HarnessFixture& fx, const ComposeResult& result,
                                   const std::string& where) {
  EXPECT_EQ(suspensionsHeardOnBeats(fx, result.notes),
            suspensionsDeclaredOnBeats(fx.material.suspension_patterns))
      << where;
  expectHoldingAsTheValidatorFinds(fx, result, where);
}

void expectBeatsWithin(const test::BeatReader& reader, Tick from, Tick until,
                       const test::BeatBounds& bounds, const std::string& where) {
  const test::BeatCounts counts = reader.read(from, until);
  EXPECT_GT(counts.beats, 0) << where;
  EXPECT_EQ(test::brokenBounds(counts, bounds), "")
      << where << ": of " << counts.beats << " beats " << counts.untreated() << " untreated, "
      << counts.bare << " bare, " << counts.of(test::BeatTreatment::Unprepared) << " unprepared";
}

// Per 100 beats. Of 13 three-voice fugues of the Well-Tempered Clavier 11 keep the first and
// 12 the second.
constexpr double kUntreatedBeats = 8.0;
constexpr double kBareBeats = 3.0;
// A pin: the most any prelude held when it was set, not a comparison with Bach.
constexpr double kPreludeUntreatedBeats = 3.13;

// A line of a scene: first beat, beat after the last, pitch.
using SceneLine = std::vector<std::array<int, 3>>;

std::vector<NoteEvent> sceneNotes(const std::vector<SceneLine>& lines) {
  std::vector<NoteEvent> notes;
  for (std::size_t voice = 0; voice < lines.size(); ++voice) {
    for (const auto& [first, after, pitch] : lines[voice]) {
      NoteEvent note;
      note.voice = static_cast<VoiceId>(voice);
      note.start_tick = static_cast<Tick>(first) * kTicksPerBeat;
      note.duration = static_cast<Tick>(after - first) * kTicksPerBeat;
      note.pitch = static_cast<std::uint8_t>(pitch);
      notes.push_back(note);
    }
  }
  return notes;
}

}  // namespace

TEST(FormFugueTest, OnlyAHoldingSuspensionIsHeardOnItsBeat) {
  constexpr Tick kBeat = static_cast<Tick>(kTicksPerBeat);
  // Three two-voice beats: E-C, then D under the held C, then D-B.
  const std::vector<NoteEvent> notes =
      sceneNotes({{{3, 5, 72}, {5, 6, 71}}, {}, {{3, 4, 64}, {4, 6, 62}}});
  HarnessFixture fx;
  fx.harmony.chords.push_back(ChordEvent{});
  EXPECT_EQ(suspensionsHeardOnBeats(fx, notes), 0) << "undeclared";

  SuspensionPattern pattern;
  pattern.type = SuspensionType::Sus7_6;
  pattern.preparation_tick = 3 * kBeat;
  pattern.suspension_tick = 4 * kBeat;
  pattern.resolution_tick = 5 * kBeat;
  pattern.preparation_pitch = 72;
  pattern.suspension_pitch = 72;
  pattern.resolution_pitch = 71;
  fx.material.suspension_patterns = {pattern};
  EXPECT_EQ(suspensionsDeclaredOnBeats(fx.material.suspension_patterns), 1);
  EXPECT_EQ(suspensionsHeardOnBeats(fx, notes), 1) << "declared and holding";

  fx.material.suspension_patterns[0].type = SuspensionType::Sus4_3;
  EXPECT_EQ(suspensionsHeardOnBeats(fx, notes), 0) << "declared but not holding";
}

// Each dissonant beat is named by the tone that is treated best, seen from before and after it.
TEST(FormFugueTest, ADissonantBeatIsNamedByItsTreatment) {
  using Kind = test::BeatTreatment;
  // The lower voice leaps both ways, so that the upper tone alone can treat the dissonance.
  const SceneLine low = {{0, 1, 57}, {1, 2, 62}, {2, 3, 55}};
  const SceneLine later_low = {{0, 2, 57}, {2, 3, 62}, {3, 4, 55}};
  struct Scene {
    const char* label;
    std::vector<SceneLine> lines;
    int beat;
    Kind kind;
  };
  const std::vector<Scene> scenes = {
      {"held, down by step", {{{0, 2, 72}, {2, 3, 71}}, low}, 1, Kind::Suspended},
      {"struck again", {{{0, 1, 72}, {1, 2, 72}, {2, 3, 71}}, low}, 1, Kind::Suspended},
      {"struck again after the beat",
       {{{0, 2, 72}, {2, 3, 72}, {3, 4, 71}}, low},
       1,
       Kind::Suspended},
      {"begun alone", {{{0, 2, 72}, {2, 3, 71}}, {{1, 2, 62}, {2, 3, 55}}}, 1, Kind::Suspended},
      {"held, up by step", {{{0, 2, 72}, {2, 3, 74}}, low}, 1, Kind::Retarded},
      {"by step in and out", {{{0, 1, 74}, {1, 2, 72}, {2, 3, 71}}, low}, 1, Kind::Passing},
      {"the lower tone by step",
       {{{0, 3, 72}}, {{0, 1, 60}, {1, 2, 62}, {2, 3, 60}}},
       1,
       Kind::Passing},
      {"by leap, out by step", {{{0, 1, 79}, {1, 2, 72}, {2, 3, 71}}, low}, 1, Kind::Leaning},
      {"by a third, out by step", {{{0, 1, 69}, {1, 2, 72}, {2, 3, 71}}, low}, 1, Kind::Leaning},
      {"held from a dissonance",
       {{{0, 2, 72}, {2, 3, 71}}, {{0, 1, 70}, {1, 2, 62}, {2, 3, 55}}},
       1,
       Kind::Leaning},
      {"by step across a rest",
       {{{0, 1, 74}, {2, 3, 72}, {3, 4, 71}}, later_low},
       2,
       Kind::Leaning},
      {"the same tone across a rest",
       {{{0, 1, 72}, {2, 3, 72}, {3, 4, 71}}, later_low},
       2,
       Kind::Leaning},
      {"held, out by leap", {{{0, 2, 72}, {2, 3, 67}}, low}, 1, Kind::Abandoned},
      {"held, out by a third", {{{0, 2, 72}, {2, 3, 69}}, low}, 1, Kind::Abandoned},
      {"held, a rest before the step", {{{0, 2, 72}, {3, 4, 71}}, low}, 1, Kind::Abandoned},
      {"held, a rest before the same tone",
       {{{0, 2, 72}, {3, 4, 72}, {4, 5, 71}}, low},
       1,
       Kind::Abandoned},
      {"by step, out by leap", {{{0, 1, 74}, {1, 2, 72}, {2, 3, 67}}, low}, 1, Kind::Abandoned},
      {"by leap in and out", {{{0, 1, 76}, {1, 2, 72}, {2, 3, 67}}, low}, 1, Kind::Unprepared},
      {"the worst of two pairs",
       {{{0, 2, 72}, {2, 3, 71}}, {{0, 1, 81}, {1, 2, 76}, {2, 3, 69}}, low},
       1,
       Kind::Unprepared},
  };
  for (const Scene& scene : scenes) {
    const Tick beat = static_cast<Tick>(scene.beat) * kTicksPerBeat;
    const test::BeatCounts counts =
        test::BeatReader(sceneNotes(scene.lines)).read(beat, beat + kTicksPerBeat);
    EXPECT_EQ(counts.beats, 1) << scene.label;
    EXPECT_EQ(counts.dissonant, 1) << scene.label;
    EXPECT_EQ(counts.of(scene.kind), 1) << scene.label;
  }
}

TEST(FormFugueTest, ABeatCountsWhereTwoTonesSoundAndClash) {
  const auto read = [](const std::vector<SceneLine>& lines) {
    return test::BeatReader(sceneNotes(lines)).read(0, kTicksPerBeat);
  };
  for (int semis = 0; semis <= 12; ++semis) {
    const bool clash = semis == 1 || semis == 2 || semis == 6 || semis == 10 || semis == 11;
    EXPECT_EQ(read({{{0, 1, 60 + semis}}, {{0, 2, 60}}}).dissonant, clash ? 1 : 0) << semis;
  }
  EXPECT_EQ(read({{{0, 1, 60}}, {{0, 2, 60}}}).beats, 1) << "a unison of two lengths";
  EXPECT_EQ(read({{{0, 1, 60}}, {{0, 1, 60}}}).beats, 0) << "one tone in two voices";
  EXPECT_EQ(read({{{0, 1, 60}}, {{1, 2, 60}}}).beats, 0) << "one voice alone";
  // A voice that holds two tones is read by the later one.
  const test::BeatReader overlap(sceneNotes({{{0, 3, 72}, {1, 2, 74}}, {{0, 3, 62}}}));
  EXPECT_EQ(overlap.read(kTicksPerBeat, 2 * kTicksPerBeat).dissonant, 0);

  const test::BeatReader treated(sceneNotes({{{0, 2, 71}, {2, 3, 72}},
                                             {{0, 1, 67}, {1, 2, 65}, {2, 3, 60}},
                                             {{0, 1, 55}, {1, 2, 60}, {2, 3, 55}}}));
  EXPECT_EQ(treated.read(kTicksPerBeat, 2 * kTicksPerBeat).of(test::BeatTreatment::Retarded), 1);
  EXPECT_EQ(treated.read(kTicksPerBeat, 2 * kTicksPerBeat).bare, 0) << "in no chord, but treated";

  for (const std::vector<int>& chord :
       {std::vector<int>{67, 71, 74, 77}, std::vector<int>{62, 65, 69, 72},
        std::vector<int>{60, 64, 67, 71}, std::vector<int>{59, 62, 65, 69},
        std::vector<int>{59, 62, 65, 68}, std::vector<int>{60, 62}})
    EXPECT_TRUE(test::fitsSeventhChord(chord)) << chord.front();
  EXPECT_FALSE(test::fitsSeventhChord({60, 62, 64}));
  EXPECT_FALSE(test::fitsSeventhChord({60, 65, 71}));
}

// A hundred beats keep a bound at its value and break it, alone, with one beat more.
TEST(FormFugueTest, OneBeatMoreBreaksEachTreatmentBound) {
  // Every scene of four beats clashes on its second beat only.
  const std::vector<SceneLine> clean = {{{0, 4, 67}}, {}, {{0, 4, 55}}};
  const std::vector<SceneLine> held_then_leapt = {
      {{0, 2, 72}, {2, 4, 67}}, {}, {{0, 1, 57}, {1, 2, 62}, {2, 4, 55}}};
  const std::vector<SceneLine> in_no_chord = {{{0, 2, 71}, {2, 4, 67}},
                                              {{0, 1, 67}, {1, 2, 65}, {2, 4, 60}},
                                              {{0, 1, 55}, {1, 2, 60}, {2, 4, 55}}};
  const std::vector<SceneLine> leapt_both_ways = {
      {{0, 1, 76}, {1, 2, 72}, {2, 4, 67}}, {}, {{0, 1, 57}, {1, 2, 62}, {2, 4, 55}}};
  const auto broken = [&](const std::vector<SceneLine>& scene, int times) {
    std::vector<SceneLine> lines(3);
    for (int part = 0; part < 25; ++part) {
      const auto& source = part < times ? scene : clean;
      for (std::size_t voice = 0; voice < lines.size(); ++voice) {
        for (const auto& [first, after, pitch] : source[voice])
          lines[voice].push_back({part * 4 + first, part * 4 + after, pitch});
      }
    }
    const test::BeatReader reader(sceneNotes(lines));
    const test::BeatCounts counts = reader.read(0, reader.end());
    EXPECT_EQ(counts.beats, 100);
    EXPECT_EQ(counts.untreated(), times);
    return test::brokenBounds(counts, {kUntreatedBeats, kBareBeats, /*unprepared=*/1});
  };
  EXPECT_EQ(broken(held_then_leapt, 8), "");
  EXPECT_EQ(broken(held_then_leapt, 9), "untreated ");
  EXPECT_EQ(broken(in_no_chord, 3), "");
  EXPECT_EQ(broken(in_no_chord, 4), "bare ");
  EXPECT_EQ(broken(leapt_both_ways, 1), "");
  EXPECT_EQ(broken(leapt_both_ways, 2), "unprepared ");
}

// The dissonances of a fugue may be many, but few are left without treatment.
TEST(FormFugueTest, DissonantBeatsAreTreated) {
  // Unprepared beats of each piece, in the order the loops read them, none after the last one
  // named: pins, none may rise.
  constexpr std::array<int, 30> kUnprepared = {0, 0, 0, 0, 0, 2};
  constexpr std::array<std::uint32_t, 5> kSeeds = {1, 5, 7, 42, 99};
  constexpr std::array<bool, 2> kModes = {false, true};
  constexpr std::array<std::uint16_t, 3> kLengths = {16, 44, 128};
  ASSERT_EQ(kUnprepared.size(), kSeeds.size() * kModes.size() * kLengths.size());
  std::size_t piece = 0;
  for (std::uint32_t seed : kSeeds) {
    for (bool minor : kModes) {
      for (std::uint16_t bars : kLengths) {
        const HarnessFixture fx = buildFixture(FormType::Fugue, seed, minor, bars);
        const ComposeResult result = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
        const std::string where = "Fugue seed " + std::to_string(seed) +
                                  (minor ? " minor" : " major") + " bars " + std::to_string(bars);
        const test::BeatReader reader(result.notes);
        expectBeatsWithin(reader, 0, reader.end(),
                          {kUntreatedBeats, kBareBeats, kUnprepared[piece++]}, where);
        expectDeclaredSuspensionsHold(fx, result, where);
      }
    }
  }
}

TEST(FormFuguePreludeAndFugueTest, DissonantBeatsAreTreated) {
  // Unprepared beats of each piece, prelude and fugue, in the order the loops read them, none
  // after the last one named: pins, none may rise.
  constexpr std::array<std::array<int, 2>, 8> kUnprepared = {{{0, 0}, {1, 0}, {0, 0}, {1, 0}}};
  constexpr std::array<std::uint32_t, 2> kSeeds = {1, 42};
  constexpr std::array<bool, 2> kModes = {false, true};
  constexpr std::array<std::uint16_t, 2> kLengths = {24, 64};
  ASSERT_EQ(kUnprepared.size(), kSeeds.size() * kModes.size() * kLengths.size());
  std::size_t piece = 0;
  for (std::uint32_t seed : kSeeds) {
    for (bool minor : kModes) {
      for (std::uint16_t bars : kLengths) {
        const HarnessFixture fx = buildFixture(FormType::PreludeAndFugue, seed, minor, bars);
        const ComposeResult result = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
        const std::string where = "P&F seed " + std::to_string(seed) +
                                  (minor ? " minor" : " major") + " bars " + std::to_string(bars);
        const test::BeatReader reader(result.notes);
        Tick fugue_start = reader.end();
        for (const auto& span : fx.voice_plan.spans) {
          if (span.intent == VoiceIntent::SubjectCarrier)
            fugue_start = std::min(fugue_start, span.start_tick);
        }
        const auto& [prelude, fugue] = kUnprepared[piece++];
        expectBeatsWithin(reader, 0, fugue_start, {kPreludeUntreatedBeats, 0.0, prelude},
                          where + " prelude");
        expectBeatsWithin(reader, fugue_start, reader.end(), {kUntreatedBeats, kBareBeats, fugue},
                          where + " fugue");
        expectDeclaredSuspensionsHold(fx, result, where);
      }
    }
  }
}

TEST(FormFuguePreludeAndFugueTest, PreludeBeatsAreChordToneAnchored) {
  const HarnessFixture fx =
      buildFixture(FormType::PreludeAndFugue, 5, false, naturalBars(FormType::PreludeAndFugue));

  // Find the prelude boundary (first thematic carrier tick).
  Tick first_theme_tick = static_cast<Tick>(fx.material.subject.empty() ? 0 : 1) * 0;
  first_theme_tick = static_cast<Tick>(-1);
  for (const auto& span : fx.voice_plan.spans) {
    if (span.intent == VoiceIntent::SubjectCarrier || span.intent == VoiceIntent::AnswerCarrier) {
      first_theme_tick = std::min(first_theme_tick, span.start_tick);
    }
  }

  // Build a tick -> chord lookup from the harmonic plan.
  auto chord_at = [&](Tick tick) -> const ChordEvent* {
    const ChordEvent* active = nullptr;
    for (const auto& chord : fx.harmony.chords) {
      if (chord.start_tick <= tick) {
        active = &chord;
      }
    }
    return active;
  };

  // Every prelude figuration section bar's downbeat note must be a chord tone.
  // The parallel-aware scalar-wave figuration anchors the bar downbeat on a
  // genuine chord tone (as figuration_harmonic_consistency requires) while
  // off-downbeat beats relax to consonant diatonic tones, which widens the
  // parallel-free anchor options so the three figuration voices over one triad
  // are not forced into parallel fifths/octaves.
  for (const auto& section : fx.material.figuration_sections) {
    if (section.start_tick >= first_theme_tick) {
      continue;  // fugue-region figuration accompaniment.
    }
    for (const auto& note : section.notes) {
      // Only the bar downbeat is harmonically anchored to a chord tone.
      if (note.start_tick % kTicksPerBar != 0) {
        continue;
      }
      const ChordEvent* chord = chord_at(note.start_tick);
      ASSERT_NE(chord, nullptr);
      const int third = (chord->quality == ChordQuality::Minor) ? 3 : 4;
      const int pc = note.pitch % 12;
      const bool is_tone = pc == chord->root_pc % 12 || pc == (chord->root_pc + third) % 12 ||
                           pc == (chord->root_pc + 7) % 12;
      EXPECT_TRUE(is_tone) << "prelude downbeat note pc " << pc << " is not a chord tone of root "
                           << static_cast<int>(chord->root_pc);
    }
  }
}

TEST(FormFuguePreludeAndFugueTest, FigurationStaysDiatonic) {
  // The scalar-wave figuration walks scaleUp / scaleDown, so every figuration
  // note must stay inside the diatonic set of the key its bar belongs to. A
  // descending walk expressed as the negation trick -scaleUp(-pitch) walked the
  // inverted (non-diatonic) pitch class set and emitted chromatic runs
  // (D#/C#/A#/G# in C major); this pins the diatonic contract across seeds and
  // modes. A stated key area re-spells part of the accompaniment in its own
  // collection, so a note is admitted when it belongs to the key of its bar OR
  // to the home key -- what the contract forbids is a tone that belongs to
  // neither, which is what the negation trick produced. In minor the bar chords
  // come from kHarmonyPatternsMinor whose major dominant raises the 6th and 7th
  // (detail::spellScale), so those degrees are admitted under the chord at the
  // note for the home key and for the key of the bar alike;
  // the held Picardy third (pc 4) in the final bar's inner voice is likewise a
  // sanctioned chromatic colour.
  for (std::uint32_t seed : kSeeds) {
    for (bool minor : {false, true}) {
      const std::uint16_t bars = naturalBars(FormType::PreludeAndFugue);
      const HarnessFixture fx = buildFixture(FormType::PreludeAndFugue, seed, minor, bars);
      const Tick last_bar_tick = static_cast<Tick>(bars - 1) * kBar;
      for (const auto& section : fx.material.figuration_sections) {
        for (const auto& note : section.notes) {
          const KeyContext key = localKeyAt(fx.harmony, note.start_tick);
          const KeyContext home{static_cast<std::uint8_t>(fx.harmony.tonic_pc % 12),
                                fx.harmony.is_minor};
          const bool picardy_third =
              minor && note.pitch % 12 == 4 && note.start_tick >= last_bar_tick;
          // Minor degrees 6 and 7 take the spelling of the chord at the note
          // (detail::spellScale): raised over the dominant.
          const detail::PcMask harmony = rule_helpers::chordPcsAt(fx.harmony, note.start_tick);
          const auto spelled = [&](const KeyContext& in) {
            return detail::inSpelledScale(note.pitch, in.tonic_pc,
                                          in.is_minor ? detail::Mode::Minor : detail::Mode::Major,
                                          harmony);
          };
          const bool leading_tone =
              (home.is_minor && note.pitch % 12 == (home.tonic_pc + 11) % 12) ||
              (key.is_minor && note.pitch % 12 == (key.tonic_pc + 11) % 12);
          const bool diatonic = inKey(note.pitch, key) || inKey(note.pitch, home) || spelled(key) ||
                                spelled(home) || leading_tone || picardy_third;
          EXPECT_TRUE(diatonic) << "seed " << seed << (minor ? " minor" : " major")
                                << " figuration note pitch " << note.pitch << " (pc "
                                << note.pitch % 12 << ") at tick " << note.start_tick
                                << " is outside the diatonic set";
        }
      }
    }
  }
}

// --- 9. Dissonance-fix regressions ------------------------------------------
// These lock in three fixes to the figuration/canon machinery:
//   1. the climax stretto follower is transposed into the leader's related key
//      so the overlap is a single-key octave canon (form_fugue.cpp);
//   2. the coda replays the V0 subject head into theme_tones, adds a V1 alto
//      figuration, and anchors the V2 bass consonantly under both;
//   3. consonantChordTone's window_pitches tie-breaker keeps a sustained anchor
//      consonant against mid-beat attacks of faster lines already placed
//      (texture_helpers.cpp).

// The climax-cycle stretto follower restates the subject transposed by exactly
// interval_semis (the validated verbatim relation), and because the follower
// sits in the leader's canon key the leader/follower form a single-key canon:
// strong-beat (downbeat) overlaps are consonant apart from the couple of
// passing seconds a self-canon legitimately produces.
TEST(FormFugueTest, StrettoFollowerSharesLeaderKey) {
  const HarnessFixture fx = buildFixture(FormType::Fugue, 42, false, 84);
  ASSERT_FALSE(fx.material.stretto_entries.empty()) << "no stretto declared";
  const StrettoDecl& stretto = fx.material.stretto_entries.front();

  // (a) Every follower note is the subject transposed by interval_semis exactly
  //     (the relation the validator's stretto_overlap_valid rule enforces).
  ASSERT_GE(fx.material.subject.size(), stretto.follower_notes.size());
  for (std::size_t i = 0; i < stretto.follower_notes.size(); ++i) {
    EXPECT_EQ(static_cast<int>(stretto.follower_notes[i].pitch),
              static_cast<int>(fx.material.subject[i].pitch) + stretto.interval_semis)
        << "follower note " << i << " is not the subject transposed by interval_semis";
  }

  // (b) On strong beats where leader and follower both sound, the vertical
  //     interval class is consonant. A self-canon legitimately yields a couple
  //     of passing seconds, so allow at most two dissonant overlaps rather
  //     than demanding 100%.
  const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
  const Tick overlap_end = stretto.leader_entry_tick + stretto.leader_length_ticks;
  int overlaps = 0;
  int dissonant = 0;
  for (Tick tick = (stretto.follower_entry_tick / kBar) * kBar; tick < overlap_end; tick += kBar) {
    if (tick < stretto.follower_entry_tick) {
      continue;  // before the follower enters there is no overlap.
    }
    const int leader = latestSoundingPitch(r.notes, stretto.leader_voice, tick);
    const int follower = latestSoundingPitch(r.notes, stretto.follower_voice, tick);
    if (leader < 0 || follower < 0) {
      continue;
    }
    ++overlaps;
    if (!consonantInterval(leader - follower)) {
      ++dissonant;
    }
  }
  EXPECT_GT(overlaps, 0) << "no strong-beat leader/follower overlaps in the stretto";
  EXPECT_LE(dissonant, 2) << "stretto has " << dissonant << " dissonant strong-beat overlaps of "
                          << overlaps << " (follower not in the leader's key?)";
}

// What the stretto overlap costs, read on the same sixteenth grid the builder
// chooses its canon on. Both lines are verbatim Material -- the validator skips
// every vertical rule on Material x Material pairs -- so the choice of canon
// configuration is the only place either fault can be answered, and it is made
// while the whole overlap is still readable. The two faults are ranked there,
// not pooled: a configuration that sounds a true parallel is refused even when
// it is the only one free of a beat-long m2/M7, because the parallel is the
// prohibition and the dissonance is a matter of degree.
struct StrettoOverlapCost {
  std::size_t parallels = 0;
  std::size_t sustained_sharps = 0;
};

StrettoOverlapCost measureStrettoOverlaps() {
  constexpr std::array<SubjectCharacter, 4> kCharacters = {
      SubjectCharacter::Severe, SubjectCharacter::Playful, SubjectCharacter::Noble,
      SubjectCharacter::Restless};
  const Tick sixteenth = kBar / 16;
  const int sustain_limit = 4;  // four sixteenth slots = one quarter.
  StrettoOverlapCost cost;
  for (const SubjectCharacter character : kCharacters) {
    for (const std::uint32_t seed : kSeeds) {
      for (const bool minor : {false, true}) {
        ComposeRequest req;
        req.form = FormType::Fugue;
        req.seed = seed;
        req.is_minor = minor;
        req.character = character;
        req.target_bars = 84;
        HarnessFixture fx;
        buildFormFixture(req, &fx);
        const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
        for (const StrettoDecl& stretto : fx.material.stretto_entries) {
          const Tick overlap_end = stretto.leader_entry_tick + stretto.leader_length_ticks;
          int run = 0;
          int previous_leader = -1;
          int previous_follower = -1;
          for (Tick tick = stretto.follower_entry_tick; tick < overlap_end; tick += sixteenth) {
            const int leader = latestSoundingPitch(r.notes, stretto.leader_voice, tick);
            const int follower = latestSoundingPitch(r.notes, stretto.follower_voice, tick);
            bool sharp = false;
            if (leader >= 0 && follower >= 0) {
              const int ic = std::abs(leader - follower) % 12;
              sharp = (ic == 1 || ic == 6 || ic == 11);
              if (formsStrictPerfectParallel(previous_leader, leader, previous_follower,
                                             follower)) {
                ++cost.parallels;
              }
            }
            previous_leader = leader;
            previous_follower = follower;
            run = sharp ? run + 1 : 0;
            if (run == sustain_limit) {
              ++cost.sustained_sharps;
            }
          }
        }
      }
    }
  }
  return cost;
}

TEST(FormFugueTest, StrettoOverlapNeverSoundsATrueParallel) {
  EXPECT_EQ(measureStrettoOverlaps().parallels, 0u)
      << "a canon configuration that sounds a true parallel was committed";
}

// The counterpart to the guarantee above, and the price of it. A canon free of
// the parallel is not always free of the dissonance, and where both cannot be
// had the parallel is what gets refused. Counted rather than forbidden, so the
// trade stays visible: a rise here means parallel-free configurations are
// getting scarcer, which is a fact about the subject catalog and not a fault in
// the choice.
TEST(FormFugueTest, StrettoOverlapSustainsASharpOnlyWhereTheParallelWasRefused) {
  EXPECT_EQ(measureStrettoOverlaps().sustained_sharps, 6u)
      << "the beat-long m2/M7 count in the stretto overlap moved";
}

// The coda keeps a full three-voice texture under the final V0 subject head: a
// V1 alto figuration sounds over the first two coda bars, and the V2 bass stays
// consonant with V0 -- never the sustained minor-ninth / major-seventh (ic 1/11)
// that the pre-fix coda produced when the bass ignored the subject head.
TEST(FormFugueTest, CodaKeepsThreeVoiceTextureAndConsonantBass) {
  // Seed 42 carries a V1 alto across the whole 2-bar coda-subject window; the
  // consonant-bass assertion below holds for every seed regardless.
  const std::uint16_t bars = 84;
  const HarnessFixture fx = buildFixture(FormType::Fugue, 42, false, bars);
  const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);

  const int coda_bars = 4;
  const int coda_start_bar = bars - coda_bars;
  const Tick window_lo = static_cast<Tick>(coda_start_bar) * kBar;
  const Tick window_hi = static_cast<Tick>(coda_start_bar + 2) * kBar;

  // (a) The V1 alto sounds across the whole two coda-subject bars: some V1
  //     pitch is sounding at every beat onset of the window. Consecutive
  //     same-pitch figuration quarters coalesce into held notes, so sounding
  //     coverage (not onset count) is the three-voice-texture invariant.
  for (Tick tick = window_lo; tick < window_hi; tick += kTicksPerBeat) {
    EXPECT_GE(latestSoundingPitch(r.notes, 1, tick), 0)
        << "coda subject window lacks the V1 alto at tick " << tick;
  }

  // (b) Every strong beat where V0 and V2 both sound is consonant, and in
  //     particular never the old sustained m9/M7 (interval class 1 or 11).
  int strong_beats = 0;
  for (Tick tick = window_lo; tick < window_hi; tick += kBar) {
    const int upper = latestSoundingPitch(r.notes, 0, tick);
    const int bass = latestSoundingPitch(r.notes, 2, tick);
    if (upper < 0 || bass < 0) {
      continue;
    }
    ++strong_beats;
    const int ic = ((std::abs(upper - bass) % 12) + 12) % 12;
    EXPECT_NE(ic, 1) << "coda V0xV2 minor ninth at tick " << tick;
    EXPECT_NE(ic, 11) << "coda V0xV2 major seventh at tick " << tick;
  }
  EXPECT_GT(strong_beats, 0) << "no V0/V2 overlap in the coda subject window";
}

// The window-aware anchor (consonantChordTone's window_pitches tie-breaker)
// keeps a sustained per-beat bass consonant against the mid-beat attacks of the
// faster figuration placed above it, so the development never accumulates a run
// of consecutive dissonant V1xV2 slots on the eighth-note grid. The pre-fix
// build produced 4-slot dissonant chains; the bound below is tight enough to
// have caught that (observed max on this seed is 1).
//
// A slot where BOTH tones belong to the chord in force is not a clash: over a
// dominant seventh the third and the seventh sound a tritone for as long as the
// harmony lasts, and counting that as an accumulating chain would make the
// guard fire on the one sonority the dominant exists to state. The exclusion is
// inert over a triad, where every pair of chord tones is already consonant.
TEST(FormFugueTest, DevelopmentAvoidsParallelDissonanceChains) {
  const HarnessFixture fx = buildFixture(FormType::Fugue, 42, false, 84);
  const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);

  Tick total = 0;
  for (const auto& note : r.notes) {
    total = std::max(total, note.start_tick + note.duration);
  }

  constexpr Tick kEighth = kTicksPerBeat / 2;  // eighth-note sampling grid.
  int run = 0;
  int max_run = 0;
  for (Tick tick = 0; tick < total; tick += kEighth) {
    const int alto = latestSoundingPitch(r.notes, 1, tick);
    const int bass = latestSoundingPitch(r.notes, 2, tick);
    const ChordEvent* active = chordAt(fx, tick);
    const bool states_the_chord = isChordTone(active, alto) && isChordTone(active, bass);
    if (alto >= 0 && bass >= 0 && !consonantInterval(alto - bass) && !states_the_chord) {
      ++run;
      max_run = std::max(max_run, run);
    } else {
      run = 0;
    }
  }
  // Bound is observed_max (1) + 1; well below the pre-fix 4-slot chains, so a
  // regression that restores them fails here.
  EXPECT_LE(max_run, 2) << "V1xV2 dissonant chain of length " << max_run
                        << " (window-aware anchor regressed?)";
}

// A countersubject drawn too low for the third entry's voice is drawn again above that voice's
// floor, so the third entry returns it. Where the higher line would lose its room at a later entry,
// as in these major pieces, the first one stands and those entries keep returning it.
TEST(FormFugueTest, CountersubjectIsDrawnWhereTheThirdEntryCanReturnIt) {
  const auto returned = [](const HarnessFixture& fx) {
    const auto& answer =
        fx.material.use_tonal_answer ? fx.material.tonal_answer : fx.material.answer;
    const Tick stated = answer.front().start_tick;
    const std::vector<int> canonical =
        degreeIntervals(fx, countersubjectNotesIn(fx, stated, stated + 4 * kBar));
    EXPECT_FALSE(canonical.empty());
    std::vector<bool> entries;
    for (const auto& span : fx.voice_plan.spans) {
      if (span.intent == VoiceIntent::CountersubjectCarrier && span.start_tick > stated)
        entries.push_back(degreeIntervals(fx, countersubjectNotesIn(fx, span.start_tick,
                                                                    span.end_tick)) == canonical);
    }
    return entries;
  };
  const auto fixture = [](SubjectCharacter character, bool is_minor, std::uint32_t seed,
                          std::uint16_t bars) {
    ComposeRequest req;
    req.form = FormType::PreludeAndFugue;
    req.seed = seed;
    req.is_minor = is_minor;
    req.character = character;
    req.target_bars = bars;
    HarnessFixture fx;
    buildFormFixture(req, &fx);
    return fx;
  };
  for (std::uint32_t seed : {1u, 2u, 3u, 16u}) {
    const std::vector<bool> entries = returned(fixture(SubjectCharacter::Playful, true, seed, 48));
    ASSERT_FALSE(entries.empty()) << "seed " << seed;
    EXPECT_TRUE(entries.front()) << "seed " << seed;
  }
  for (std::uint32_t seed = 8; seed < 12; ++seed) {
    const std::vector<bool> entries = returned(fixture(SubjectCharacter::Noble, false, seed, 64));
    ASSERT_EQ(entries.size(), 3u) << "seed " << seed;
    EXPECT_TRUE(entries[1]) << "seed " << seed;
  }
}

/// @brief The composed notes of one shipped request in the key its seed rotates to.
std::vector<NoteEvent> composedNotesOf(FormType form, SubjectCharacter character,
                                       std::uint16_t bars, std::uint32_t seed,
                                       bool is_minor = false) {
  ComposeRequest request;
  request.form = form;
  request.character = character;
  request.target_bars = bars;
  request.seed = seed;
  request.tonic = test::shippedTonic(seed);
  request.is_minor = is_minor;
  return test::runProductGate(request).composed.notes;
}

// A tone moved together with its neighbour also leaves a bar head to the bass: under C the bass
// takes E, the chord's fifth; under F it could only strike a fourth.
TEST(FormFugueTest, PairMoveLeavesTheBassACleanToneAtTheBarHead) {
  for (const auto character : {SubjectCharacter::Noble, SubjectCharacter::Severe}) {
    for (std::uint16_t bars : {std::uint16_t{96}, std::uint16_t{128}}) {
      const std::vector<NoteEvent> notes =
          composedNotesOf(FormType::PreludeAndFugue, character, bars, 16);
      const VoiceOnsetIndex index(notes);
      const Tick head = 44 * kBar;
      ASSERT_GE(index.pitchAt(0, head), 0);
      ASSERT_GE(index.pitchAt(2, head), 0);
      EXPECT_NE((index.pitchAt(0, head) - index.pitchAt(2, head)) % 12, 5) << bars;
    }
  }
}

// The bass's passing sixth of A minor is raised beside a statement's raised seventh and lowered
// beside its lowered one, whatever the chord alone would spell.
TEST(FormFugueTest, BassPassesTheSixthInTheInflectionOfTheStatementsSeventh) {
  struct Place {
    SubjectCharacter character;
    std::uint16_t bars;
    std::uint32_t seed;
    Tick tick;
    VoiceId stated;
    int seventh;
  };
  for (const Place& place :
       {Place{SubjectCharacter::Noble, 88, 14, 42 * kBar + 3 * kTicksPerBeat / 2, 1, 8},
        Place{SubjectCharacter::Restless, 124, 2, 108 * kBar + kTicksPerBeat / 2, 0, 7}}) {
    const std::vector<NoteEvent> notes =
        composedNotesOf(FormType::Fugue, place.character, place.bars, place.seed);
    const VoiceOnsetIndex index(notes);
    EXPECT_EQ(index.pitchAt(place.stated, place.tick) % 12, place.seventh);
    EXPECT_EQ(index.pitchAt(2, place.tick) % 12, place.seventh - 2);
  }
}

// Where another voice sounds the raised seventh of a local major key, the figuration's bass passes
// by a tone consonant with both voices and not by the lowered seventh.
TEST(FormFugueTest, BassPassesByNoLoweredSeventhUnderTheRaisedOneInMajor) {
  struct Place {
    FormType form;
    SubjectCharacter character;
    std::uint16_t bars;
    std::uint32_t seed;
    Tick tick;
    VoiceId raised;
  };
  constexpr Tick kLastEighth = 7 * kTicksPerBeat / 2;
  for (const Place& place :
       {Place{FormType::Fugue, SubjectCharacter::Playful, 88, 4, 55 * kBar + kLastEighth, 1},
        Place{FormType::Fugue, SubjectCharacter::Restless, 124, 4, 89 * kBar + kLastEighth, 1},
        Place{FormType::Fugue, SubjectCharacter::Noble, 88, 15, 57 * kBar + 5 * kTicksPerBeat / 2,
              1},
        Place{FormType::PreludeAndFugue, SubjectCharacter::Noble, 128, 10, 72 * kBar + kLastEighth,
              0}}) {
    const std::vector<NoteEvent> notes =
        composedNotesOf(place.form, place.character, place.bars, place.seed);
    const VoiceOnsetIndex index(notes);
    ASSERT_EQ(index.pitchAt(place.raised, place.tick) % 12, 6) << place.bars;
    const int bass = index.pitchAt(2, place.tick);
    ASSERT_GE(bass, 0) << place.bars;
    for (VoiceId upper = 0; upper < 2; ++upper) {
      const int over = index.pitchAt(upper, place.tick);
      EXPECT_TRUE(over < 0 || rule_helpers::isBassSensitiveConsonance(
                                  static_cast<std::uint8_t>(over), static_cast<std::uint8_t>(bass),
                                  static_cast<std::uint8_t>(bass)))
          << place.bars << " over " << bass;
    }
  }
}

// Where every scale tone near by would double the leading tone, repeat a neighbour, clash, strike a
// fourth or reach a perfect interval worse than it does, the bass keeps the lowered seventh.
TEST(FormFugueTest, BassKeepsTheLoweredSeventhWhereNoToneServes) {
  struct Place {
    FormType form;
    SubjectCharacter character;
    std::uint16_t bars;
    std::uint32_t seed;
    Tick tick;
  };
  constexpr Tick kEighth = kTicksPerBeat / 2;
  for (const Place& place :
       {Place{FormType::Fugue, SubjectCharacter::Playful, 88, 12, 47 * kBar + 5 * kEighth},
        Place{FormType::Fugue, SubjectCharacter::Noble, 124, 2, 90 * kBar + 6 * kEighth},
        Place{FormType::Fugue, SubjectCharacter::Noble, 88, 11, 57 * kBar + 3 * kEighth},
        Place{FormType::PreludeAndFugue, SubjectCharacter::Playful, 128, 11,
              72 * kBar + 7 * kEighth}}) {
    const std::vector<NoteEvent> notes =
        composedNotesOf(place.form, place.character, place.bars, place.seed);
    EXPECT_EQ(VoiceOnsetIndex(notes).pitchAt(2, place.tick), 41) << place.bars << " " << place.seed;
  }
}

// The middle voice's figuration steps off the seventh its local major key does not sound beside it:
// to the scale tone on the shortest way between its neighbours where one serves, else it keeps its
// own.
TEST(FormFugueTest, MiddleVoiceStepsOffTheOtherSeventhInMajor) {
  struct Place {
    FormType form;
    SubjectCharacter character;
    std::uint16_t bars;
    std::uint32_t seed;
    Tick tick;
    int pitch;
  };
  constexpr Tick kEighth = kTicksPerBeat / 2;
  constexpr int kLowD = 50;
  constexpr int kLowA = 57;
  constexpr int kHighFSharp = 66;
  for (const Place& place :
       {Place{FormType::Fugue, SubjectCharacter::Playful, 124, 2, 119 * kBar + kEighth, kLowD},
        Place{FormType::Fugue, SubjectCharacter::Noble, 88, 12, 74 * kBar + 3 * kEighth, kLowD},
        Place{FormType::PreludeAndFugue, SubjectCharacter::Playful, 128, 16,
              113 * kBar + 3 * kEighth, kLowD},
        // A3 is a fourth under the top voice, with the bass below them both.
        Place{FormType::Fugue, SubjectCharacter::Playful, 44, 13, 12 * kBar + 6 * kEighth, kLowA},
        Place{FormType::Fugue, SubjectCharacter::Playful, 88, 12, 47 * kBar + 4 * kEighth, kLowA},
        // A3 would lead to a hidden fifth over the bass, A4 lies over the voice's band.
        Place{FormType::Fugue, SubjectCharacter::Playful, 88, 14, 56 * kBar + 4 * kEighth,
              kHighFSharp}}) {
    const std::vector<NoteEvent> notes =
        composedNotesOf(place.form, place.character, place.bars, place.seed);
    EXPECT_EQ(VoiceOnsetIndex(notes).pitchAt(1, place.tick), place.pitch)
        << place.bars << " " << place.seed;
  }
}

/// @brief The top voice's composed pitches over the four bars from `first_bar`, in onset order.
std::vector<int> topLineOverFourBars(const std::vector<NoteEvent>& notes, int first_bar) {
  std::vector<std::pair<Tick, int>> timed;
  for (const NoteEvent& note : notes) {
    if (note.voice == 0 && note.start_tick >= first_bar * kBar &&
        note.start_tick < (first_bar + 4) * kBar)
      timed.emplace_back(note.start_tick, note.pitch);
  }
  std::sort(timed.begin(), timed.end());
  std::vector<int> pitches;
  for (const auto& [tick, pitch] : timed)
    pitches.push_back(pitch);
  EXPECT_FALSE(pitches.empty());
  return pitches;
}

// The line over the answer goes below what the third entry's restatement reaches. A line kept
// higher would not come back there either, so the line stays as first drawn, low tone and all.
TEST(FormFugueTest, CountersubjectIsNotRedrawnHigherWithoutGainingItsReturn) {
  const std::vector<int> line = topLineOverFourBars(
      composedNotesOf(FormType::Fugue, SubjectCharacter::Noble, 44, 8, /*is_minor=*/true), 4);
  ASSERT_FALSE(line.empty());
  EXPECT_LT(*std::min_element(line.begin(), line.end()), 70);
}

// A higher line that would return is still refused where it sings worse than the first one: by one
// more leap of a fifth, by a tritone, or by one more repeated tone.
TEST(FormFugueTest, CountersubjectIsNotRedrawnIntoAWorseLine) {
  const auto count = [](const std::vector<int>& line, auto matches) {
    int found = 0;
    for (std::size_t idx = 1; idx < line.size(); ++idx)
      found += matches(std::abs(line[idx] - line[idx - 1])) ? 1 : 0;
    return found;
  };
  const auto over_answer = [](std::uint16_t bars, std::uint32_t seed, int first_bar,
                              bool is_minor) {
    return topLineOverFourBars(
        composedNotesOf(FormType::PreludeAndFugue, SubjectCharacter::Noble, bars, seed, is_minor),
        first_bar);
  };
  EXPECT_LE(count(over_answer(24, 3, 8, false), [](int size) { return size >= 7; }), 1);
  EXPECT_EQ(count(over_answer(96, 3, 36, false), [](int size) { return size == 6; }), 0);
  EXPECT_LE(count(over_answer(24, 3, 8, true), [](int size) { return size == 0; }), 3);
}

// A middle entry's inflections can open an augmented second in the restated countersubject.
// One tone of the A flat to B is still there, so the place has not moved from under the test.
TEST(FormFugueTest, RestatedCountersubjectStatesNoAugmentedSecond) {
  const std::vector<NoteEvent> notes =
      composedNotesOf(FormType::PreludeAndFugue, SubjectCharacter::Noble, 96, 4, /*is_minor=*/true);
  const VoiceOnsetIndex index(notes);
  const int from = index.pitchAt(1, 41 * kBar + 15 * kTicksPerBeat / 4);
  const int onto = index.pitchAt(1, 42 * kBar);
  ASSERT_GE(from, 0);
  ASSERT_GE(onto, 0);
  EXPECT_NE(from % 12 == 8, onto % 12 == 11) << from << " to " << onto;
}

// Where two lines bring a leading tone of the countersubject to its tonic equally well, they differ
// in the order of D and the B flat above it, and the piece's seed draws one.
TEST(FormFugueTest, SeedDrawsTheExitOfTheCountersubjectsLeadingTone) {
  struct Place {
    FormType form;
    SubjectCharacter character;
    std::uint16_t bars;
    std::uint32_t rising_seed;
    std::uint32_t falling_seed;
    int answer_bar;
    Tick into_answer;
  };
  constexpr Tick kSixteenth = kTicksPerBeat / 4;
  for (const Place& place :
       {Place{FormType::Fugue, SubjectCharacter::Noble, 44, 7, 5, 4, 41 * kSixteenth},
        Place{FormType::PreludeAndFugue, SubjectCharacter::Noble, 72, 7, 5, 28, 41 * kSixteenth},
        Place{FormType::FantasiaAndFugue, SubjectCharacter::Restless, 64, 3, 2, 28,
              53 * kSixteenth},
        Place{FormType::ToccataAndFugue, SubjectCharacter::Restless, 64, 3, 2, 28,
              53 * kSixteenth}}) {
    SCOPED_TRACE(static_cast<int>(place.form));
    const auto pair_drawn_by = [&](std::uint32_t seed) {
      const std::vector<NoteEvent> notes =
          composedNotesOf(place.form, place.character, place.bars, seed, /*is_minor=*/true);
      const VoiceOnsetIndex index(notes);
      const Tick tick = place.answer_bar * kBar + place.into_answer;
      return std::pair<int, int>{index.pitchAt(0, tick), index.pitchAt(0, tick + kSixteenth)};
    };
    EXPECT_EQ(pair_drawn_by(place.rising_seed), (std::pair{74, 82}));
    EXPECT_EQ(pair_drawn_by(place.falling_seed), (std::pair{82, 74}));
  }
}

// The line that goes on from a countersubject with a moved exit opens on the G nearest under its
// own tone: the D as near above it would fall to the A flat by a tritone.
TEST(FormFugueTest, LineAfterAMovedCountersubjectOpensOnNoAwkwardLeap) {
  const std::vector<NoteEvent> notes =
      composedNotesOf(FormType::Fugue, SubjectCharacter::Playful, 44, 4, /*is_minor=*/true);
  const VoiceOnsetIndex index(notes);
  EXPECT_EQ(index.pitchAt(1, 12 * kBar), 55);
  EXPECT_EQ(index.pitchAt(1, 12 * kBar + 3 * kTicksPerBeat / 2), 56);
}

// Over the third entry the moved countersubject comes back, and the figuration beside it leaves
// the leading tone B to that line.
TEST(FormFugueTest, FigurationBesideARestatedMovedLineDoublesNoLeadingTone) {
  const std::vector<NoteEvent> notes =
      composedNotesOf(FormType::Fugue, SubjectCharacter::Noble, 44, 5, /*is_minor=*/true);
  const VoiceOnsetIndex index(notes);
  ASSERT_EQ(index.pitchAt(1, 10 * kBar) % 12, 11);
  for (const int sixteenth : {1, 2, 3})
    EXPECT_NE(index.pitchAt(0, 10 * kBar + sixteenth * kTicksPerBeat / 4) % 12, 11) << sixteenth;
}

// The free section before the tail keeps its tones: its last figure stands on the high C though a
// tone of the tail beside it is settled.
TEST(FormFugueTest, FreeSectionBeforeTheTailKeepsItsTones) {
  const std::vector<NoteEvent> notes = composedNotesOf(
      FormType::FantasiaAndFugue, SubjectCharacter::Noble, 96, 6, /*is_minor=*/true);
  EXPECT_EQ(VoiceOnsetIndex(notes).pitchAt(0, 44 * kBar), 84);
}

// The restatement keeps the figure the countersubject had over the answer: no tone of it is moved
// merely because it doubles the entry's leading tone.
TEST(FormFugueTest, RestatedCountersubjectKeepsItsFigureBesideADoubling) {
  const std::vector<NoteEvent> notes =
      composedNotesOf(FormType::Fugue, SubjectCharacter::Restless, 44, 16, /*is_minor=*/true);
  const VoiceOnsetIndex index(notes);
  const auto step = [&](VoiceId voice, int bar) {
    return index.pitchAt(voice, bar * kBar + 3 * kTicksPerBeat) -
           index.pitchAt(voice, bar * kBar + 5 * kTicksPerBeat / 2);
  };
  const int stated = step(0, 6);
  const int restated = step(1, 10);
  // A third of the scale is three semitones or four, by its place in the key.
  EXPECT_TRUE(std::abs(stated) == 3 || std::abs(stated) == 4) << stated;
  EXPECT_TRUE(std::abs(restated) == 3 || std::abs(restated) == 4) << restated;
  EXPECT_EQ(stated > 0, restated > 0) << stated << " and " << restated;
}

// The canonical countersubject is derived against the ANSWER -- the subject a
// fifth above the home statement -- so restating it against the home-pitch
// third entry shifts it up three scale degrees (the diatonic equivalent of a
// fifth) plus one whole-line octave fit, which preserves the vertical relations
// already sounded in the answer window. Contract: over the third-entry window
// [bar 8, bar 12) no countersubject note may sustain a minor second / major
// seventh (interval class 1 or 11) against the third-entry subject for a
// quarter note or longer -- true on every seed, whether the committed
// restatement or the reactive fallback counterline is chosen. A degree-0
// restatement (keeping the countersubject's absolute pitch) would instead flip
// half those consonances into sustained sevenths.
TEST(FormFugueTest, CountersubjectThirdEntryRestatementAvoidsSustainedSevenths) {
  const Tick answer_lo = 4 * kBar;
  const Tick answer_hi = 8 * kBar;
  const Tick window_lo = 8 * kBar;
  const Tick window_hi = 12 * kBar;
  const auto windowNotes = [](const std::vector<MaterialNote>& src, Tick lo, Tick hi) {
    std::vector<MaterialNote> out;
    for (const auto& note : src) {
      if (note.start_tick >= lo && note.start_tick < hi) {
        out.push_back(note);
      }
    }
    return out;
  };

  int committed_seeds = 0;
  for (std::uint32_t seed = 1; seed <= 8; ++seed) {
    const HarnessFixture fx = buildFixture(FormType::Fugue, seed, /*is_minor=*/false, 64);
    const std::vector<MaterialNote> cs_window =
        windowNotes(fx.material.countersubject, window_lo, window_hi);
    const std::vector<MaterialNote> entry_window =
        windowNotes(fx.material.subject, window_lo, window_hi);
    ASSERT_FALSE(cs_window.empty())
        << "seed " << seed << ": no countersubject note in the third-entry window";
    ASSERT_FALSE(entry_window.empty())
        << "seed " << seed << ": no third-entry subject note in the window";

    // No countersubject/entry pair overlaps in time by a quarter note or more
    // with an ic-1/ic-11 (minor second / major seventh) vertical.
    for (const auto& cs : cs_window) {
      const long long cs_start = static_cast<long long>(cs.start_tick);
      const long long cs_end = cs_start + static_cast<long long>(cs.duration);
      for (const auto& entry : entry_window) {
        const long long entry_start = static_cast<long long>(entry.start_tick);
        const long long entry_end = entry_start + static_cast<long long>(entry.duration);
        const long long lo = std::max(cs_start, entry_start);
        const long long hi = std::min(cs_end, entry_end);
        if (hi <= lo) {
          continue;  // no temporal overlap.
        }
        const int ic =
            ((std::abs(static_cast<int>(cs.pitch) - static_cast<int>(entry.pitch)) % 12) + 12) % 12;
        if (ic == 1 || ic == 11) {
          EXPECT_LT(hi - lo, static_cast<long long>(kTicksPerBeat))
              << "seed " << seed << ": countersubject pitch " << static_cast<int>(cs.pitch)
              << " sustains ic " << ic << " against third-entry pitch "
              << static_cast<int>(entry.pitch) << " for " << (hi - lo) << " ticks";
        }
      }
    }

    // Feature-alive guard: recognise the committed degree-3 restatement. The
    // answer-window countersubject is the canonical line; the committed third
    // entry restates it up three scale degrees plus one constant whole-line
    // octave shift (the same k*12 for every note), preserving the note count and
    // duration sequence.
    const std::vector<MaterialNote> answer_cs =
        windowNotes(fx.material.countersubject, answer_lo, answer_hi);
    bool committed = !answer_cs.empty() && answer_cs.size() == cs_window.size();
    if (committed) {
      const int shift =
          static_cast<int>(cs_window.front().pitch) -
          detail::scaleUp(static_cast<int>(answer_cs.front().pitch), 3, detail::Mode::Major);
      committed = (shift % 12 == 0);
      for (std::size_t i = 0; committed && i < cs_window.size(); ++i) {
        const int expected =
            detail::scaleUp(static_cast<int>(answer_cs[i].pitch), 3, detail::Mode::Major) + shift;
        if (cs_window[i].duration != answer_cs[i].duration ||
            static_cast<int>(cs_window[i].pitch) != expected) {
          committed = false;
        }
      }
    }
    if (committed) {
      ++committed_seeds;
    }
  }
  EXPECT_GE(committed_seeds, 4) << "the degree-3 countersubject restatement is dead: only "
                                << committed_seeds << " of seeds 1..8 committed it";
}

// --- Episode counterline vocabulary rotation ---------------------------------

// Successive development episodes alternate the V1 counterline's subdivision
// tier (eighths / sixteenths), locked from the material: among the voice-1
// figuration sections of a long fugue, both a uniform-eighth section and a
// uniform-sixteenth section must exist.
// The V1 episode counterlines alternate their subdivision tier across
// episodes (eighths / sixteenths), keeping the development's counterlines
// audibly varied and the piece's sixteenth-note duration mass intact under
// the full-coverage V0 sequence.
TEST(FormFugueTest, ThinnedEpisodeLowerVoiceMovesFasterThanUnderAnEntry) {
  // A thinned episode is a two-part texture and whichever voice is under the
  // Fortspinnung is half of it, so it moves faster than it would under a
  // three-voice entry: the bass off its quarter-note walk, and the middle voice
  // in sixteenths where the bass is the one resting. A line that keeps the
  // slower tread there parks under the Fortspinnung, and a parked lowest voice
  // is what turns a passing fourth above it into a standing second inversion.
  //
  // The bass alternates its own tier across those episodes the way the middle
  // voice does, so its sections carry eighths and sixteenths in turn rather than
  // one rate throughout, and both must appear.
  int bass_eighth_sections = 0;
  int bass_sixteenth_sections = 0;
  for (std::uint32_t seed : {1u, 5u, 42u}) {
    const HarnessFixture fx = buildFixture(FormType::Fugue, seed, /*is_minor=*/false, 64);
    Tick last_episode_start = 0;
    bool saw_episode = false;
    for (const auto& span : fx.voice_plan.spans) {
      if (span.intent == VoiceIntent::FortspinnungSpan) {
        last_episode_start =
            saw_episode ? std::max(last_episode_start, span.start_tick) : span.start_tick;
        saw_episode = true;
      }
    }
    ASSERT_TRUE(saw_episode) << "seed " << seed;

    int bass_under_episodes = 0;
    int middle_under_episodes = 0;
    for (const auto& span : fx.voice_plan.spans) {
      if (span.intent != VoiceIntent::FortspinnungSpan || span.start_tick == last_episode_start) {
        continue;
      }
      for (const auto& section : fx.material.figuration_sections) {
        if (section.notes.empty() || section.start_tick != span.start_tick ||
            section.end_tick != span.end_tick) {
          continue;
        }
        // Coalescing only lengthens notes, so the subdivision tier survives
        // as the section's MINIMUM duration.
        Tick min_dur = section.notes.front().duration;
        for (const auto& note : section.notes) {
          min_dur = std::min(min_dur, note.duration);
        }
        if (section.voice == 2) {
          EXPECT_LE(min_dur, kTicksPerBeat / 2)
              << "seed " << seed << " bass under the episode at bar " << (span.start_tick / kBar);
          if (min_dur == kTicksPerBeat / 2) {
            ++bass_eighth_sections;
          } else if (min_dur == kTicksPerBeat / 4) {
            ++bass_sixteenth_sections;
          }
          ++bass_under_episodes;
        } else if (section.voice == 1) {
          EXPECT_EQ(min_dur, kTicksPerBeat / 4)
              << "seed " << seed << " middle voice covering the bass at bar "
              << (span.start_tick / kBar);
          ++middle_under_episodes;
        }
      }
    }
    EXPECT_GT(bass_under_episodes, 0) << "seed " << seed;
    EXPECT_GT(middle_under_episodes, 0) << "seed " << seed;
  }
  EXPECT_GT(bass_eighth_sections, 0) << "the thinned-episode bass never keeps its eighth tier";
  EXPECT_GT(bass_sixteenth_sections, 0) << "the thinned-episode bass never takes the running tier";
}

// --- Long-form parallel ceiling (full pipeline incl. ornament pass) ----------

namespace {

// Sounding pitch of `voice` at `tick` (latest onset wins), or -1 when silent.
int pfSoundingPitch(const std::vector<NoteEvent>& notes, int voice, Tick tick) {
  int pitch = -1;
  long long best_start = -1;
  for (const auto& note : notes) {
    if (static_cast<int>(note.voice) != voice) {
      continue;
    }
    if (note.start_tick <= tick &&
        tick<note.start_tick + note.duration&& static_cast<long long>(note.start_tick)>
            best_start) {
      best_start = static_cast<long long>(note.start_tick);
      pitch = static_cast<int>(note.pitch);
    }
  }
  return pitch;
}

// Count parallel perfect fifths/octaves across all voice pairs by union-onset
// sampling, identical to the texture-gate's compute_parallel_counts.
int pfCountParallelPerfects(const std::vector<NoteEvent>& notes) {
  std::vector<int> voices;
  std::vector<Tick> onsets;
  for (const auto& note : notes) {
    const int voice = static_cast<int>(note.voice);
    if (std::find(voices.begin(), voices.end(), voice) == voices.end()) {
      voices.push_back(voice);
    }
    if (std::find(onsets.begin(), onsets.end(), note.start_tick) == onsets.end()) {
      onsets.push_back(note.start_tick);
    }
  }
  std::sort(voices.begin(), voices.end());
  std::sort(onsets.begin(), onsets.end());
  int parallel = 0;
  for (std::size_t lo = 0; lo < voices.size(); ++lo) {
    for (std::size_t up = lo + 1; up < voices.size(); ++up) {
      bool have_prev = false;
      int prev_a = 0;
      int prev_b = 0;
      for (Tick tick : onsets) {
        const int pitch_a = pfSoundingPitch(notes, voices[lo], tick);
        const int pitch_b = pfSoundingPitch(notes, voices[up], tick);
        if (pitch_a < 0 || pitch_b < 0) {
          have_prev = false;
          continue;
        }
        if (have_prev) {
          const int delta_a = pitch_a - prev_a;
          const int delta_b = pitch_b - prev_b;
          const bool same_dir = (delta_a > 0 && delta_b > 0) || (delta_a < 0 && delta_b < 0);
          const int curr_ic = std::abs(pitch_a - pitch_b) % 12;
          if (delta_a != 0 && delta_b != 0 && same_dir && (curr_ic == 0 || curr_ic == 7) &&
              std::abs(prev_a - prev_b) % 12 == curr_ic) {
            ++parallel;
          }
        }
        have_prev = true;
        prev_a = pitch_a;
        prev_b = pitch_b;
      }
    }
  }
  return parallel;
}

}  // namespace

// A 64-bar prelude-and-fugue keeps its union-onset parallel perfect count near
// zero through the FULL production pipeline (Composer::run + ornament pass).
// This pins four parallel-avoidance behaviours at once: the figuration wave's
// sixteenth-grain motion sampling, the section-seam anchor seeding from the
// registry, the parallel-free-over-consonance anchor tier, and the ornament
// pass's motion-level suppression (an ornament run must not track another
// voice into a parallel chain).
TEST(FormFuguePreludeAndFugueTest, LongFormStaysParallelFreeThroughOrnamentPass) {
  for (std::uint32_t seed : {1u, 2u, 3u, 4u, 5u}) {
    const HarnessFixture fx = buildFixture(FormType::PreludeAndFugue, seed, /*is_minor=*/false, 64);
    ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
    ASSERT_TRUE(r.validation.failures.empty()) << "seed " << seed;
    OrnamentParams params;
    params.character = SubjectCharacter::Severe;
    params.mode = detail::Mode::Major;
    params.seed = seed;
    params.ticks_per_bar = fx.harmony.ticksPerBar();
    applyOrnamentPass(r, params, fx.material.suspension_patterns);
    EXPECT_LE(pfCountParallelPerfects(r.notes), 2) << "seed " << seed;
  }
}

// --- 12. Wave reactive-layer budget -------------------------------------------
// The figuration wave's reactive layers (parallel displacement, wobble
// breaker, harsh/parallel step adjustment, order clamp) are escape hatches: a
// layer that fires often means the DESIGN handed the wave a hostile context.
// This pins the per-piece firing budget so design changes that starve the
// wave are caught, and documents the baseline the cell-realization work
// shrinks toward zero.
TEST(FormFugueTest, WaveVetoLayersStayWithinDesignBudget) {
  // The layer that ships a fault rather than fixing one. Every other counter
  // here records a veto that fired, so a displacement with nothing admissible
  // in reach reads as a quiet layer; this one has to be seen firing or the
  // budget above describes only the onsets that went well.
  long total_held = 0;
  for (FormType form : {FormType::Fugue, FormType::PreludeAndFugue}) {
    for (std::uint32_t seed : {1u, 8u, 12u, 42u, 99u}) {
      waveVetoStats().reset();
      const HarnessFixture fx = buildFixture(form, seed, /*is_minor=*/false, 128);
      ASSERT_FALSE(fx.material.figuration_sections.empty());
      const WaveVetoStats stats = waveVetoStats();
      // Budgets are the measured per-piece maxima (128 bars) plus ~30%
      // headroom. The anchor-displacement and order-clamp layers measure
      // ZERO under the designed chord plans -- pinned tight so any design
      // change that re-awakens them is flagged.
      EXPECT_LE(stats.anchor_parallel_displaced, 2)
          << "form " << static_cast<int>(form) << " seed " << seed;
      EXPECT_LE(stats.order_clamp_changed, 2)
          << "form " << static_cast<int>(form) << " seed " << seed;
      EXPECT_LE(stats.wobble_breaker_fired, 30)
          << "form " << static_cast<int>(form) << " seed " << seed;
      EXPECT_LE(stats.step_parallel_adjusted, 55)
          << "form " << static_cast<int>(form) << " seed " << seed;
      EXPECT_LE(stats.step_harsh_adjusted, 175)
          << "form " << static_cast<int>(form) << " seed " << seed;
      EXPECT_LE(stats.window_expanded, 175)
          << "form " << static_cast<int>(form) << " seed " << seed;
      total_held += stats.anchor_fault_held;
    }
  }
  EXPECT_GT(total_held, 0) << "the held-fault counter stopped being reachable";
  waveVetoStats().reset();
}

// --- 13. Tonal-plan regressions ----------------------------------------------
// The fugue's per-bar chord plan is a piece-level tonal design: middle-entry
// bars open on the entry's related-key chord (dominant prolongation in the
// pedal cycle), and every episode bar is one link of a diatonic
// descending-fifths chain built backward from the chord on the bar right
// after the episode, so each episode drives into the next station.
TEST(FormFugueTest, TonalPlanChainsEpisodesIntoStations) {
  constexpr std::array<std::uint8_t, 3> voice_keys = {7, 9, 5};  // V0->V, V1->vi, V2->IV.

  for (bool minor : {false, true}) {
    for (std::uint32_t seed : {8u, 42u}) {
      for (std::uint16_t bars : {static_cast<std::uint16_t>(84), static_cast<std::uint16_t>(128)}) {
        const HarnessFixture fx = buildFixture(FormType::Fugue, seed, minor, bars);
        const Tick pedal_window_lo =
            fx.material.pedal_points.empty() ? 0 : fx.material.pedal_points.front().start_tick;

        // The answer bars sit on the dominant.
        EXPECT_EQ(chordRootAt(fx, 4 * kBar), 7)
            << "seed " << seed << (minor ? " minor" : " major") << ": answer bars not dominant";

        for (const auto& span : fx.voice_plan.spans) {
          if (span.intent == VoiceIntent::MiddleEntryCarrier) {
            const bool pedal_window =
                !fx.material.pedal_points.empty() && span.start_tick == pedal_window_lo;
            const int expected =
                pedal_window
                    ? 7
                    : ((minor && span.voice != 2)
                           ? 7  // minor V and vi entries take dominant-set support.
                           : static_cast<int>(voice_keys[static_cast<std::size_t>(span.voice)]));
            EXPECT_EQ(chordRootAt(fx, span.start_tick), expected)
                << "seed " << seed << (minor ? " minor" : " major") << " bars " << bars
                << ": entry at bar " << (span.start_tick / kBar)
                << " does not open on its station chord";
          }
          if (span.intent == VoiceIntent::FortspinnungSpan) {
            const int first_bar = static_cast<int>(span.start_tick / kBar);
            const int last_bar = static_cast<int>(span.end_tick / kBar) - 1;
            std::array<bool, 12> episode_roots{};
            int unprepared_bars = 0;
            for (int bar = first_bar; bar <= last_bar; ++bar) {
              // The final two episode bars may be retargeted by the V/X -> X
              // preparation for the following entry. Their exact roots are
              // therefore owned by the secondary-dominant contract below,
              // rather than the otherwise uninterrupted chain.
              if (bar >= last_bar - 1)
                continue;
              const Tick tick = static_cast<Tick>(bar) * kBar;
              episode_roots[static_cast<std::size_t>(chordRootAt(fx, tick))] = true;
              ++unprepared_bars;
              const auto pivot_in =
                  std::find_if(fx.harmony.modulations.begin(), fx.harmony.modulations.end(),
                               [tick](const ModulationEvent& modulation) {
                                 return modulation.type == ModulationType::Pivot &&
                                        modulation.tick == tick + 2 * kBar;
                               });
              const auto pivot_next =
                  std::find_if(fx.harmony.modulations.begin(), fx.harmony.modulations.end(),
                               [tick](const ModulationEvent& modulation) {
                                 return modulation.type == ModulationType::Pivot &&
                                        modulation.tick == tick + kBar;
                               });
              if (pivot_in != fx.harmony.modulations.end()) {
                EXPECT_EQ(chordRootAt(fx, tick), (pivot_in->to_tonic_pc + 7) % 12)
                    << "seed " << seed << (minor ? " minor" : " major") << " bars " << bars
                    << ": pre-pivot bar must be V/X";
                continue;
              }
              if (pivot_next != fx.harmony.modulations.end()) {
                EXPECT_EQ(chordRootAt(fx, tick), pivot_next->to_tonic_pc)
                    << "seed " << seed << (minor ? " minor" : " major") << " bars " << bars
                    << ": pivot bar must state X";
                continue;
              }
            }
            // An episode must move through at least two harmonic roots. The
            // exact joins are owned by its local V/X -> X preparation.
            if (unprepared_bars >= 2) {
              EXPECT_GE(std::count(episode_roots.begin(), episode_roots.end(), true), 2)
                  << "seed " << seed << (minor ? " minor" : " major") << " bars " << bars
                  << ": episode is harmonically static";
            }
          }
        }
      }
    }
  }
}

// --- Ornament/expression fixture metadata ----------------------------------

// A value-initialised HarnessFixture carries no ornament metadata: the fields
// are defaulted so fixture builders that only fill material/harmony/voice_plan
// stay byte-identical.
TEST(FormFugueTest, ValueInitialisedFixtureHasEmptyOrnamentMetadata) {
  const HarnessFixture fx;
  EXPECT_TRUE(fx.section_cadence_ticks.empty());
  EXPECT_EQ(fx.climax_start_tick, 0u);
  EXPECT_EQ(fx.climax_end_tick, 0u);
}

// The fugue builder resolves the exposition close as a section cadence and
// the climax cycle as the climax window, both inside the piece span.
TEST(FormFugueTest, FugueFixtureCarriesSectionCadenceAndClimaxWindow) {
  for (std::uint32_t seed : kSeeds) {
    const std::uint16_t bars = naturalBars(FormType::Fugue);
    const HarnessFixture fx = buildFixture(FormType::Fugue, seed, /*is_minor=*/false, bars);
    const Tick piece_end = static_cast<Tick>(bars) * kBar;

    ASSERT_FALSE(fx.section_cadence_ticks.empty()) << "seed " << seed;
    // The exposition of a natural-length fugue spans 12 bars; its final bar
    // (bar 11) is the declared section cadence.
    EXPECT_EQ(fx.section_cadence_ticks.front(), 11u * kBar) << "seed " << seed;

    EXPECT_GT(fx.climax_end_tick, fx.climax_start_tick) << "seed " << seed;
    EXPECT_LE(fx.climax_end_tick, piece_end) << "seed " << seed;
    // The climax window sits past the exposition (inside the development).
    EXPECT_GE(fx.climax_start_tick, 12u * kBar) << "seed " << seed;
  }
}

// The prelude+fugue pair declares the prelude close and the following fugue
// entry boundary for ornaments, tempo, and registration.
TEST(FormFugueTest, PreludeAndFugueDeclaresSectionBoundary) {
  for (std::uint32_t seed : kSeeds) {
    const std::uint16_t bars = naturalBars(FormType::PreludeAndFugue);
    const HarnessFixture fx =
        buildFixture(FormType::PreludeAndFugue, seed, /*is_minor=*/false, bars);
    ASSERT_FALSE(fx.section_cadence_ticks.empty()) << "seed " << seed;
    // A minimum-length pair reserves 20 bars for the complete fugue, leaving
    // a three-bar prelude; longer layouts retain the usual larger opening.
    EXPECT_GE(fx.section_cadence_ticks.front(), 3u * kBar) << "seed " << seed;
    EXPECT_LT(fx.section_cadence_ticks.front(), static_cast<Tick>(bars) * kBar) << "seed " << seed;
    ASSERT_FALSE(fx.registration_step_ticks.empty()) << "seed " << seed;
    EXPECT_EQ(fx.registration_step_ticks.front(), fx.section_cadence_ticks.front() + kBar);
  }
}

// The exposition's section cadence lands on the V0 figuration span's final bar
// (bars 8-11 of a full-form fugue). That bar's second half closes on a held
// mid-bar anchor (a half note on the strong beat) so the ornament pass has a
// strong-beat quarter-or-longer top note for the mandatory section-cadence
// trill; a running eighth wave alone carries no such note. The held tone falls
// back to the normal wave when no consonant candidate exists (graceful
// degradation), so the assertion is a "feature is alive" guard: the held tone
// must appear for at least half of the tested seeds.
TEST(FormFugueTest, ExpositionFigurationDoesNotSettleIntoTwoPitches) {
  // The wave escapes a parallel, and a sharp clash, by reversing its step, and
  // reversing on every other note IS a two-pitch shake -- so the escape has to
  // prefer the third-skip where the reversal would make one.
  //
  // The ceiling is what the reference fugues write over a line this short: the
  // share depends on how long the line is (a four-bar span has room for one
  // figure and little else, so a single ordinary shake fills a large fraction
  // of it), and at twenty-odd notes their ninety-fifth percentile is 0.583.
  constexpr double kCorpusShakeShare = 0.583;
  const std::uint16_t bars = naturalBars(FormType::Fugue);
  const Tick span_start = 8u * kBar;
  const Tick span_end = 12u * kBar;
  // Twenty seeds rather than the eight most of these tests take: the span is
  // four bars, so a seed's figuration either falls into the pattern or does not,
  // and eight seeds is too few for one of them to.
  for (std::uint32_t seed = 1; seed <= 20; ++seed) {
    const HarnessFixture fx = buildFixture(FormType::Fugue, seed, /*is_minor=*/false, bars);
    const std::vector<MaterialNote> notes = bassSupportNotes(fx, /*voice=*/0, span_start, span_end);
    ASSERT_FALSE(notes.empty()) << "seed " << seed << " has no V0 exposition figuration";
    EXPECT_LE(shakeShare(notes), kCorpusShakeShare)
        << "seed " << seed << ": the exposition figuration is mostly a two-pitch shake";
  }
}

TEST(FormFugueTest, ExpositionFiguresCloseOnStrongBeatHalfNote) {
  const std::uint16_t bars = naturalBars(FormType::Fugue);
  // The plain fugue starts at bar 0, so the V0 exposition figuration span is
  // [bar 8, bar 12) on voice 0 and the exposition's final bar is bar 11.
  const Tick span_start = 8u * kBar;
  const Tick span_end = 12u * kBar;
  const Tick final_bar_start = 11u * kBar;
  int held_seen = 0;
  int seeds_tested = 0;
  for (std::uint32_t seed = 1; seed <= 8; ++seed) {
    const HarnessFixture fx = buildFixture(FormType::Fugue, seed, /*is_minor=*/false, bars);
    const std::vector<MaterialNote> notes = bassSupportNotes(fx, /*voice=*/0, span_start, span_end);
    ASSERT_FALSE(notes.empty()) << "seed " << seed << " has no V0 exposition figuration";
    ++seeds_tested;
    bool held = false;
    bool has_final_bar_notes = false;
    for (const auto& note : notes) {
      if (note.start_tick < final_bar_start || note.start_tick >= span_end) {
        continue;
      }
      has_final_bar_notes = true;
      const Tick pos_in_bar = note.start_tick % kBar;
      if (pos_in_bar == kBar / 2 && note.duration >= static_cast<Tick>(kTicksPerBeat)) {
        held = true;
      }
    }
    // Whether or not the held tone fired, the final bar must still be voiced
    // (the graceful-degradation fallback re-emits the running wave).
    EXPECT_TRUE(has_final_bar_notes) << "seed " << seed << " has an empty exposition final bar";
    if (held) {
      ++held_seen;
    }
  }
  EXPECT_GE(held_seen, (seeds_tested + 1) / 2)
      << "cadential-close half note is dead: only " << held_seen << " of " << seeds_tested
      << " seeds produced a strong-beat held tone in the exposition final bar";
}

// The pedal has to run. Across the reference organ fugues that write a pedal
// part, all but two let it take the piece's fastest value and the middle one
// spends better than a third of its own notes there; a bass that only ever walks
// under the others is what separates this texture from theirs. The bass under a
// two-voice episode alternates its subdivision tier, so it carries the running
// figure through every other episode.
TEST(FormFugueTest, PedalTakesTheRunningFigure) {
  // The floor is well under the reference's own third, because the tier
  // alternates and a natural-length fugue holds few enough episodes that a seed
  // can land only one running one. What it guards is that the figure reaches the
  // bass at all -- before it did, every fast note in the piece belonged to the
  // two upper voices and this share was exactly zero for every seed.
  constexpr double kRunningFloor = 0.10;
  const std::uint16_t bars = naturalBars(FormType::Fugue);
  for (std::uint32_t seed : kSeeds) {
    const HarnessFixture fx = buildFixture(FormType::Fugue, seed, /*is_minor=*/false, bars);
    int bass_notes = 0;
    int bass_running = 0;
    for (const auto& section : fx.material.figuration_sections) {
      if (section.voice != 2) {
        continue;
      }
      for (const MaterialNote& note : section.notes) {
        ++bass_notes;
        if (note.duration <= duration::kSixteenthNote) {
          ++bass_running;
        }
      }
    }
    ASSERT_GT(bass_notes, 0) << "seed " << seed << " writes no bass figuration at all";
    EXPECT_GE(static_cast<double>(bass_running) / bass_notes, kRunningFloor)
        << "seed " << seed << ": the pedal never takes the running figure (" << bass_running
        << " of " << bass_notes << " notes)";
  }
}

namespace {

struct HandoffCase {
  HarnessFixture fixture;
  ComposeResult score;
  Tick seam = 0;
  const MiddleEntryDecl* entry = nullptr;
  const FigurationSection* outgoing = nullptr;
  const FigurationSection* incoming_bass = nullptr;
};

bool buildHandoffCase(FormType form, std::uint32_t seed, std::uint16_t bars, HandoffCase* handoff) {
  ComposeRequest request;
  request.form = form;
  request.seed = seed;
  request.is_minor = true;
  request.character = SubjectCharacter::Playful;
  request.target_bars = bars;
  if (buildFormFixture(request, &handoff->fixture) != FormDirectorStatus::Ok)
    return false;

  const Span* first_middle = nullptr;
  for (const Span& span : handoff->fixture.voice_plan.spans) {
    if (span.intent == VoiceIntent::MiddleEntryCarrier &&
        (first_middle == nullptr || span.start_tick < first_middle->start_tick)) {
      first_middle = &span;
    }
  }
  if (first_middle == nullptr)
    return false;
  handoff->seam = first_middle->start_tick;

  for (const MiddleEntryDecl& entry : handoff->fixture.material.middle_entries) {
    if (entry.voice == first_middle->voice && !entry.notes.empty() &&
        entry.notes.front().start_tick == handoff->seam) {
      handoff->entry = &entry;
      break;
    }
  }
  for (const FigurationSection& section : handoff->fixture.material.figuration_sections) {
    if (section.notes.empty())
      continue;
    if (section.voice == first_middle->voice && section.end_tick == handoff->seam)
      handoff->outgoing = &section;
    if (section.voice == 2 && section.start_tick == handoff->seam)
      handoff->incoming_bass = &section;
  }
  if (handoff->entry == nullptr || handoff->outgoing == nullptr ||
      handoff->incoming_bass == nullptr || handoff->incoming_bass->notes.empty()) {
    return false;
  }
  handoff->score = Composer{}.run(handoff->fixture.material, handoff->fixture.harmony,
                                  handoff->fixture.voice_plan);
  return true;
}

bool hasUnresolvedBassFourthAtHandoff(const HandoffCase& handoff) {
  const Tick tick = handoff.seam;
  std::set<VoiceId> voices;
  for (const NoteEvent& note : handoff.score.notes)
    voices.insert(note.voice);
  int bass = std::numeric_limits<int>::max();
  int next_bass = std::numeric_limits<int>::max();
  for (VoiceId voice : voices) {
    const int pitch = latestSoundingPitch(handoff.score.notes, voice, tick);
    const int next_pitch = latestSoundingPitch(handoff.score.notes, voice, tick + kTicksPerBeat);
    if (pitch >= 0)
      bass = std::min(bass, pitch);
    if (next_pitch >= 0)
      next_bass = std::min(next_bass, next_pitch);
  }
  if (bass == std::numeric_limits<int>::max() || next_bass != bass)
    return false;

  for (VoiceId voice : voices) {
    const int upper = latestSoundingPitch(handoff.score.notes, voice, tick);
    if (upper <= bass || (upper - bass) % 12 != 5)
      continue;
    const int next_upper = latestSoundingPitch(handoff.score.notes, voice, tick + kTicksPerBeat);
    const bool resolves_down = next_upper == upper - 1 || next_upper == upper - 2;
    if (!resolves_down)
      return true;
  }
  return false;
}

}  // namespace

// The seam read here is the top voice's figuration over the third entry handing
// into its own middle entry while the bass support starts beneath it, so the
// case needs a development that opens on V0. Seed 5 selects the subject whose
// seam once moved by battuta; at 48 bars its rotation opens on V0, which it
// does not at the default length.
TEST(FormFugueHandoffTest, PlayfulMinorFugueAvoidsBattutaAtFirstMiddleEntry) {
  HandoffCase handoff;
  ASSERT_TRUE(buildHandoffCase(FormType::Fugue, /*seed=*/5, /*bars=*/48, &handoff));
  ASSERT_EQ(handoff.entry->voice, 0);
  ASSERT_FALSE(handoff.outgoing->notes.empty());

  Tick previous_onset = 0;
  bool found_previous_onset = false;
  for (const NoteEvent& note : handoff.score.notes) {
    if ((note.voice == handoff.entry->voice || note.voice == 2) && note.start_tick < handoff.seam &&
        (!found_previous_onset || note.start_tick > previous_onset)) {
      previous_onset = note.start_tick;
      found_previous_onset = true;
    }
  }
  ASSERT_TRUE(found_previous_onset);
  const int upper_before =
      latestSoundingPitch(handoff.score.notes, handoff.entry->voice, previous_onset);
  const int upper_after =
      latestSoundingPitch(handoff.score.notes, handoff.entry->voice, handoff.seam);
  const int lower_before = latestSoundingPitch(handoff.score.notes, /*voice=*/2, previous_onset);
  const int lower_after = latestSoundingPitch(handoff.score.notes, /*voice=*/2, handoff.seam);
  ASSERT_GE(upper_before, 0);
  ASSERT_GE(upper_after, 0);
  ASSERT_GE(lower_before, 0);
  ASSERT_GE(lower_after, 0);

  EXPECT_FALSE(isBattutaMotion(upper_before, upper_after, lower_before, lower_after))
      << "bar " << handoff.seam / kBar << " hands " << upper_before << "→" << upper_after
      << " against bass " << lower_before << "→" << lower_after;
}

TEST(FormFugueHandoffTest, PlayfulMinorHandoffDoesNotLeaveAFourthOverTheIncomingBass) {
  for (const auto& [form, seed, bars] :
       {std::tuple{FormType::Fugue, std::uint32_t{3}, std::uint16_t{44}},
        std::tuple{FormType::PreludeAndFugue, std::uint32_t{3}, std::uint16_t{24}},
        std::tuple{FormType::PreludeAndFugue, std::uint32_t{1}, std::uint16_t{72}}}) {
    HandoffCase handoff;
    ASSERT_TRUE(buildHandoffCase(form, seed, bars, &handoff));
    EXPECT_FALSE(hasUnresolvedBassFourthAtHandoff(handoff))
        << formTypeToString(form) << " seed " << seed << " bar " << handoff.seam / kBar;
  }
}

// --- Development entries and the exposition / coda boundaries --------------

namespace {

// The first bar of the fugue section: its V0 exposition subject span.
Tick fugueSectionStart(const HarnessFixture& fx) {
  Tick start = std::numeric_limits<Tick>::max();
  for (const Span& span : fx.voice_plan.spans) {
    if (span.intent == VoiceIntent::SubjectCarrier && span.voice == 0)
      start = std::min(start, span.start_tick);
  }
  return start;
}

const ChordEvent* chordAt(const HarmonicPlan& plan, Tick tick) {
  for (const ChordEvent& chord : plan.chords) {
    if (chord.start_tick == tick)
      return &chord;
  }
  return nullptr;
}

}  // namespace

// The first middle entry follows the exposition directly, with no episode in
// front of it, so no related-key approach may be written over the exposition's
// closing bars: the third entry there affirms the home key exactly as the
// subject's own bars do.
TEST(FormFugueBoundaryTest, NoRelatedKeyApproachOverTheExposition) {
  for (FormType form : {FormType::Fugue, FormType::PreludeAndFugue}) {
    for (bool minor : {false, true}) {
      for (std::uint32_t seed : kSeeds) {
        for (std::uint16_t bars : {std::uint16_t{44}, std::uint16_t{72}, std::uint16_t{128}}) {
          const HarnessFixture fx = buildFixture(form, seed, minor, bars);
          const Tick expo_start = fugueSectionStart(fx);
          ASSERT_NE(expo_start, std::numeric_limits<Tick>::max());
          const Tick expo_end = expo_start + 12 * kBar;
          for (const ChordEvent& chord : fx.harmony.chords) {
            if (chord.start_tick < expo_start || chord.start_tick >= expo_end)
              continue;
            EXPECT_FALSE(chord.has_secondary_of)
                << formTypeToString(form) << (minor ? " minor" : " major") << " seed " << seed
                << " bars " << bars << " bar " << chord.start_tick / kBar;
          }
          for (int local = 0; local < 4; ++local) {
            const ChordEvent* subject_bar = chordAt(fx.harmony, expo_start + local * kBar);
            const ChordEvent* third_entry_bar =
                chordAt(fx.harmony, expo_start + (8 + local) * kBar);
            ASSERT_NE(subject_bar, nullptr);
            ASSERT_NE(third_entry_bar, nullptr);
            EXPECT_EQ(third_entry_bar->root_pc, subject_bar->root_pc)
                << formTypeToString(form) << (minor ? " minor" : " major") << " seed " << seed
                << " bars " << bars << " third-entry bar " << local;
          }
        }
      }
    }
  }
}

// The dominant-pedal entry is spelled in the dominant key in major, so it
// declares that key over its window like every other spelled station, while the
// pedal harmony underneath stays the V / I6/4 alternation.
TEST(FormFugueBoundaryTest, PedalCycleEntryDeclaresItsKeyArea) {
  int checked = 0;
  for (FormType form : {FormType::Fugue, FormType::PreludeAndFugue}) {
    for (std::uint32_t seed : kSeeds) {
      const HarnessFixture fx = buildFixture(form, seed, /*is_minor=*/false, 128);
      for (const PedalPointDecl& pedal : fx.material.pedal_points) {
        bool entry_on_v0 = false;
        for (const Span& span : fx.voice_plan.spans) {
          entry_on_v0 = entry_on_v0 || (span.intent == VoiceIntent::MiddleEntryCarrier &&
                                        span.voice == 0 && span.start_tick == pedal.start_tick);
        }
        if (!entry_on_v0)
          continue;
        ++checked;
        bool pivot = false;
        bool restored = false;
        for (const ModulationEvent& modulation : fx.harmony.modulations) {
          pivot = pivot || (modulation.tick == pedal.start_tick && modulation.to_tonic_pc == 7 &&
                            !modulation.to_is_minor && modulation.type == ModulationType::Pivot);
          restored = restored || (modulation.tick == pedal.start_tick + 4 * kBar &&
                                  modulation.from_tonic_pc == 7 && modulation.to_tonic_pc == 0);
        }
        EXPECT_TRUE(pivot) << formTypeToString(form) << " seed " << seed;
        EXPECT_TRUE(restored) << formTypeToString(form) << " seed " << seed;
        const std::array<std::uint8_t, 4> pedal_roots = {7, 0, 7, 0};
        for (int local = 0; local < 4; ++local) {
          const ChordEvent* chord = chordAt(fx.harmony, pedal.start_tick + local * kBar);
          ASSERT_NE(chord, nullptr);
          EXPECT_EQ(chord->root_pc, pedal_roots[static_cast<std::size_t>(local)])
              << formTypeToString(form) << " seed " << seed << " pedal bar " << local;
        }
      }
    }
  }
  EXPECT_GT(checked, 0);
}

// The coda's final entry states the subject head at doubled values, so it is a
// subject variant: replayed from subject_variants under the augmented intent,
// every note stamped SubjectVariantApplied, and nothing left on plain
// SubjectCarrier inside the coda.
TEST(FormFugueBoundaryTest, CodaAugmentedHeadIsDeclaredAsAnAugmentation) {
  for (FormType form : {FormType::Fugue, FormType::PreludeAndFugue}) {
    for (bool minor : {false, true}) {
      const HarnessFixture fx = buildFixture(form, 1, minor, 128);
      const Tick coda_start = (128 - 4) * kBar;
      int augmented_spans = 0;
      for (const Span& span : fx.voice_plan.spans) {
        if (span.start_tick < coda_start)
          continue;
        EXPECT_NE(span.intent, VoiceIntent::SubjectCarrier) << formTypeToString(form);
        if (span.intent == VoiceIntent::SubjectCarrierAugmented)
          ++augmented_spans;
      }
      EXPECT_EQ(augmented_spans, 1) << formTypeToString(form);
      ASSERT_EQ(fx.material.subject_variants.size(), 1u);
      const SubjectVariantDecl& head = fx.material.subject_variants.front();
      EXPECT_EQ(head.voice, 0);
      EXPECT_EQ(head.transform,
                static_cast<std::uint8_t>(motif_ops::EpisodeMotifTransform::Augment));
      ASSERT_FALSE(head.notes.empty());
      for (std::size_t idx = 0; idx < head.notes.size(); ++idx) {
        EXPECT_GE(head.notes[idx].start_tick, coda_start);
        if (idx + 1 < head.notes.size()) {
          EXPECT_EQ(head.notes[idx].duration, 2 * fx.material.subject[idx].duration)
              << formTypeToString(form) << " head note " << idx;
        }
      }
      for (const MaterialNote& note : fx.material.subject)
        EXPECT_LT(note.start_tick, coda_start) << formTypeToString(form);

      const ComposeResult result = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
      int stamped = 0;
      for (std::size_t idx = 0; idx < result.notes.size(); ++idx) {
        if (result.notes[idx].voice != 0 || result.notes[idx].start_tick < coda_start ||
            result.provenance[idx].voice_intent != VoiceIntent::SubjectCarrierAugmented) {
          continue;
        }
        EXPECT_TRUE(result.provenance[idx].satisfied_rules &
                    ruleBitMask(RuleBit::SubjectVariantApplied));
        ++stamped;
      }
      EXPECT_EQ(stamped, static_cast<int>(head.notes.size())) << formTypeToString(form);
    }
  }
}

namespace {

// Full texture of the four bars from `start`: every voice's notes as
// (voice, offset, duration, pitch relative to the carrying voice's first tone).
std::vector<std::array<int, 4>> entryTexture(const std::vector<NoteEvent>& notes, Tick start,
                                             VoiceId carry_voice) {
  std::vector<const NoteEvent*> inside;
  for (const NoteEvent& note : notes) {
    if (note.start_tick >= start && note.start_tick < start + 4 * kBar) {
      inside.push_back(&note);
    }
  }
  std::sort(inside.begin(), inside.end(), [](const NoteEvent* lhs, const NoteEvent* rhs) {
    return std::tie(lhs->start_tick, lhs->voice, lhs->pitch) <
           std::tie(rhs->start_tick, rhs->voice, rhs->pitch);
  });
  int reference = 0;
  for (const NoteEvent* note : inside) {
    if (note->voice == carry_voice) {
      reference = note->pitch;
      break;
    }
  }
  std::vector<std::array<int, 4>> texture;
  for (const NoteEvent* note : inside) {
    texture.push_back({static_cast<int>(note->voice), static_cast<int>(note->start_tick - start),
                       static_cast<int>(note->duration),
                       static_cast<int>(note->pitch) - reference});
  }
  return texture;
}

// True for a suspension declared on an episode's V0 sequence (a chain link) rather than on
// a figuration line.
bool isEpisodeChainPattern(const HarnessFixture& fx, const SuspensionPattern& pattern) {
  for (const Span& span : fx.voice_plan.spans) {
    if (span.voice == pattern.voice && span.intent == VoiceIntent::FortspinnungSpan &&
        span.start_tick <= pattern.suspension_tick && pattern.suspension_tick < span.end_tick)
      return true;
  }
  return false;
}

}  // namespace

// Consecutive middle entries carried by the same voice take their free line at
// different subdivisions, so the later one never restates the earlier texture.
TEST(FormFugueTest, ConsecutiveSameVoiceMiddleEntriesDoNotRestateTheirTexture) {
  const std::uint16_t bars = resolveBars(FormType::Fugue, DurationScale::Medium, 0);
  int compared = 0;
  for (std::uint32_t seed : {1u, 5u, 42u, 99u}) {
    const HarnessFixture fx = buildFixture(FormType::Fugue, seed, /*is_minor=*/false, bars);
    const ComposeResult result = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
    std::map<VoiceId, std::vector<Tick>> starts_by_voice;
    for (const auto& span : fx.voice_plan.spans) {
      if (span.intent == VoiceIntent::MiddleEntryCarrier) {
        starts_by_voice[span.voice].push_back(span.start_tick);
      }
    }
    for (auto& [voice, starts] : starts_by_voice) {
      std::sort(starts.begin(), starts.end());
      starts.erase(std::unique(starts.begin(), starts.end()), starts.end());
      for (std::size_t second = 1; second < starts.size(); ++second) {
        ++compared;
        EXPECT_NE(entryTexture(result.notes, starts[second - 1], voice),
                  entryTexture(result.notes, starts[second], voice))
            << "seed " << seed << " voice " << static_cast<int>(voice) << " entries at bars "
            << starts[second - 1] / kBar << " and " << starts[second] / kBar;
      }
    }
  }
  EXPECT_GT(compared, 0);
}

// Two figuration lines are both free material, so neither may arrive at a perfect
// class by contrary motion from that same class against the other. At the
// twenty-bar floor the climax stretto's waiting follower and the bass under it
// are both figuration, each laid without reading the other; the seeds below
// placed exactly that arrival on the downbeat after the follower's first bar.
TEST(FormFugueTest, FigurationLinesNeverArriveContraryOnTheirPerfectClass) {
  int figuration_successions = 0;
  for (SubjectCharacter character : {SubjectCharacter::Playful, SubjectCharacter::Restless}) {
    for (std::uint32_t seed : {9u, 10u, 11u, 13u}) {
      ComposeRequest req;
      req.form = FormType::Fugue;
      req.seed = seed;
      req.character = character;
      req.target_bars = 20;
      HarnessFixture fx;
      ASSERT_EQ(buildFormFixture(req, &fx), FormDirectorStatus::Ok) << seed;
      const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
      constexpr std::size_t kSilent = static_cast<std::size_t>(-1);
      const auto sounding = [&](VoiceId voice, Tick tick) {
        std::size_t found = kSilent;
        for (std::size_t idx = 0; idx < r.notes.size(); ++idx) {
          const NoteEvent& note = r.notes[idx];
          if (note.voice == voice && note.start_tick <= tick &&
              tick < note.start_tick + note.duration &&
              (found == kSilent || note.start_tick >= r.notes[found].start_tick))
            found = idx;
        }
        return found;
      };
      const auto figuration = [&](std::size_t idx) {
        return r.provenance[idx].voice_intent == VoiceIntent::FigurationCarrier;
      };
      std::set<Tick> onsets;
      for (const NoteEvent& note : r.notes)
        onsets.insert(note.start_tick);
      for (VoiceId upper = 0; upper < 3; ++upper) {
        for (VoiceId lower = upper + 1; lower < 3; ++lower) {
          std::size_t prev_upper = kSilent;
          std::size_t prev_lower = kSilent;
          for (Tick tick : onsets) {
            const std::size_t now_upper = sounding(upper, tick);
            const std::size_t now_lower = sounding(lower, tick);
            const auto reaches = [&](std::size_t idx) {
              return idx != kSilent && r.notes[idx].start_tick + r.notes[idx].duration >= tick;
            };
            if (now_upper != kSilent && now_lower != kSilent && reaches(prev_upper) &&
                reaches(prev_lower) && figuration(now_upper) && figuration(now_lower) &&
                r.notes[now_upper].start_tick == tick && r.notes[now_lower].start_tick == tick) {
              ++figuration_successions;
              EXPECT_FALSE(
                  isAntiParallelPerfectMotion(r.notes[prev_upper].pitch, r.notes[now_upper].pitch,
                                              r.notes[prev_lower].pitch, r.notes[now_lower].pitch))
                  << subjectCharacterToString(character) << " seed " << seed << " voices "
                  << static_cast<int>(upper) << "-" << static_cast<int>(lower) << " bar "
                  << (tick / kTicksPerBar);
            }
            prev_upper = now_upper;
            prev_lower = now_lower;
          }
        }
      }
    }
  }
  EXPECT_GT(figuration_successions, 0);
}

// A figuration tail handing over into a statement head once lost its only relief
// to the bass-fourth guard: the relieving tone stood a fourth over a bass that
// stepped away on the next beat, a passing fourth the shipped count never reads.
// The seam kept its parallel fifth and the request failed to generate. Each case
// is a handover that reached it; the seam must ship free of the parallel.
TEST(FormFugueTest, SeamReliefIsNotRefusedForAPassingFourthOverTheBass) {
  struct Case {
    FormType form;
    SubjectCharacter character;
    bool minor;
    std::uint16_t bars;
    std::uint32_t seed;
    Key tonic;
    VoiceId voice;
    Tick seam;
  };
  const std::uint16_t fugue_short = resolveBars(FormType::Fugue, DurationScale::Short, 0);
  const std::uint16_t prelude_short =
      resolveBars(FormType::PreludeAndFugue, DurationScale::Short, 0);
  const Case cases[] = {
      {FormType::Fugue, SubjectCharacter::Restless, false, fugue_short, 1, Key::G, 0, 42240},
      {FormType::Fugue, SubjectCharacter::Severe, false, fugue_short, 4, Key::E, 0, 42240},
      {FormType::PreludeAndFugue, SubjectCharacter::Playful, true, prelude_short, 3, Key::A, 1,
       42240},
      {FormType::PreludeAndFugue, SubjectCharacter::Restless, false, 128, 1, Key::C, 0, 201600},
  };
  for (const Case& entry : cases) {
    ComposeRequest req;
    req.form = entry.form;
    req.character = entry.character;
    req.is_minor = entry.minor;
    req.target_bars = entry.bars;
    req.seed = entry.seed;
    req.tonic = entry.tonic;
    SCOPED_TRACE(std::string(formTypeToString(entry.form)) + " " +
                 subjectCharacterToString(entry.character) + " seed " + std::to_string(entry.seed));
    const test::ProductGateResult gate = test::runProductGate(req);
    ASSERT_TRUE(gate.ships());
    const std::vector<NoteEvent>& notes = gate.composed.notes;
    const auto sounding = [&](VoiceId voice, Tick tick) {
      int pitch = -1;
      Tick latest = 0;
      for (const NoteEvent& note : notes) {
        if (note.voice == voice && note.start_tick <= tick &&
            tick < note.start_tick + note.duration && (pitch < 0 || note.start_tick >= latest)) {
          pitch = note.pitch;
          latest = note.start_tick;
        }
      }
      return pitch;
    };
    const int tail = sounding(entry.voice, entry.seam - 1);
    const int head = sounding(entry.voice, entry.seam);
    ASSERT_GE(tail, 0);
    ASSERT_GE(head, 0);
    for (VoiceId other = 0; other < 3; ++other) {
      if (other == entry.voice)
        continue;
      EXPECT_LT(perfectMotionRank(tail, head, sounding(other, entry.seam - 1),
                                  sounding(other, entry.seam)),
                kMotionRankParallel)
          << "against voice " << static_cast<int>(other);
    }
  }
}

namespace {

HarnessFixture buildChainFixture(FormType form, SubjectCharacter character, bool is_minor,
                                 std::uint32_t seed, DurationScale scale = DurationScale::Medium,
                                 std::uint16_t bars = 0, Key tonic = Key::C) {
  ComposeRequest req;
  req.tonic = tonic;
  req.form = form;
  req.seed = seed;
  req.is_minor = is_minor;
  req.character = character;
  req.target_bars = resolveBars(form, scale, bars);
  HarnessFixture fx;
  EXPECT_EQ(buildFormFixture(req, &fx), FormDirectorStatus::Ok);
  return fx;
}

// V0 episode spans in tick order; the k-th one is development cycle k.
std::vector<Span> episodeSpans(const HarnessFixture& fx) {
  std::vector<Span> spans;
  for (const Span& span : fx.voice_plan.spans) {
    if (span.voice == 0 && span.intent == VoiceIntent::FortspinnungSpan)
      spans.push_back(span);
  }
  std::sort(spans.begin(), spans.end(),
            [](const Span& lhs, const Span& rhs) { return lhs.start_tick < rhs.start_tick; });
  return spans;
}

// Chain links of a fixture, paired: a barline link and, where it continues, the half-bar
// link whose preparation is the barline link's resolution (nullptr otherwise).
std::vector<std::pair<SuspensionPattern, const SuspensionPattern*>> chainLinks(
    const HarnessFixture& fx) {
  std::vector<std::pair<SuspensionPattern, const SuspensionPattern*>> links;
  for (const SuspensionPattern& first : fx.material.suspension_patterns) {
    if (!isEpisodeChainPattern(fx, first) || first.suspension_tick % kBar != 0)
      continue;
    const SuspensionPattern* second = nullptr;
    for (const SuspensionPattern& next : fx.material.suspension_patterns) {
      if (isEpisodeChainPattern(fx, next) && next.preparation_tick == first.resolution_tick)
        second = &next;
    }
    links.emplace_back(first, second);
  }
  return links;
}

constexpr std::array<SubjectCharacter, 4> kChainCharacters = {
    SubjectCharacter::Severe, SubjectCharacter::Playful, SubjectCharacter::Noble,
    SubjectCharacter::Restless};

}  // namespace

// A hosted episode stride chains a 7-6 over the barline into a half-bar 7-6: each link is
// one held V0 note that classifies as the declared 7-6 against the lowest accompanying
// voice, the first link resolves onto the second's preparation, and a two-link chain steps
// out to the next head by at most a fourth.
TEST(FormFugueChainTest, HostedEpisodesChainTwoSevenSixLinks) {
  constexpr Tick kBeat = static_cast<Tick>(kTicksPerBeat);
  for (FormType form : {FormType::Fugue, FormType::PreludeAndFugue}) {
    int two_link_chains = 0;
    for (SubjectCharacter character : kChainCharacters) {
      for (bool minor : {false, true}) {
        for (std::uint32_t seed : kSeeds) {
          for (DurationScale scale :
               {DurationScale::Short, DurationScale::Medium, DurationScale::Full}) {
            const HarnessFixture fx = buildChainFixture(form, character, minor, seed, scale);
            const ComposeResult result = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
            const std::string where = std::string(formTypeToString(form)) + " " +
                                      subjectCharacterToString(character) +
                                      (minor ? " minor" : " major") + " seed " +
                                      std::to_string(seed) + " " + durationScaleToString(scale);
            EXPECT_TRUE(result.validation.failures.empty()) << where;
            const VoiceOnsetIndex index(result.notes);
            for (const auto& [first, second] : chainLinks(fx)) {
              std::vector<SuspensionPattern> chain = {first};
              if (second != nullptr)
                chain.push_back(*second);
              for (const SuspensionPattern& link : chain) {
                const std::string at = where + " link at " + std::to_string(link.suspension_tick);
                EXPECT_EQ(link.voice, 0) << at;
                EXPECT_EQ(link.type, SuspensionType::Sus7_6) << at;
                EXPECT_EQ(link.preparation_pitch, link.suspension_pitch) << at;
                EXPECT_EQ(link.resolution_tick - link.suspension_tick, kBeat) << at;
                SuspensionType classified = SuspensionType::Sus4_3;
                EXPECT_TRUE(classifyDeclaredSuspension(
                    fx.harmony, test::declaredReading(index, link), &classified))
                    << at << ": no suspension type holds";
                EXPECT_EQ(classified, SuspensionType::Sus7_6) << at;
                bool held = false;
                bool resolved = false;
                for (const NoteEvent& note : result.notes) {
                  if (note.voice != 0)
                    continue;
                  held = held || (note.start_tick == link.preparation_tick &&
                                  note.start_tick + note.duration == link.resolution_tick &&
                                  note.pitch == link.suspension_pitch);
                  resolved = resolved || (note.start_tick == link.resolution_tick &&
                                          note.pitch == link.resolution_pitch);
                }
                EXPECT_TRUE(held) << at << ": the held tone is not one note";
                EXPECT_TRUE(resolved) << at << ": no resolution onset";
              }
              if (second == nullptr)
                continue;
              ++two_link_chains;
              const std::string at = where + " chain at " + std::to_string(first.suspension_tick);
              EXPECT_EQ(first.resolution_tick, second->preparation_tick) << at;
              EXPECT_EQ(first.resolution_pitch, second->preparation_pitch) << at;
              EXPECT_EQ(second->suspension_tick, first.suspension_tick + 2 * kBeat) << at;
              const Tick head_tick = second->resolution_tick + kBeat;
              for (const NoteEvent& note : result.notes) {
                if (note.voice == 0 && note.start_tick == head_tick)
                  EXPECT_LE(std::abs(static_cast<int>(note.pitch) -
                                     static_cast<int>(second->resolution_pitch)),
                            5)
                      << at << ": the chain leaves for the next head by more than a fourth";
              }
            }
          }
        }
      }
    }
    EXPECT_GT(two_link_chains, 0) << formTypeToString(form);
  }
}

// A chain under two accompanying voices re-voices the middle one, whose bar heads must stay on
// the chord; each of these pieces hosts such a stride.
TEST(FormFugueChainTest, MiddleVoiceUnderAChainOpensItsBarsOnTheChord) {
  struct Piece {
    FormType form;
    bool minor;
    std::uint32_t seed;
  };
  constexpr std::array<Piece, 9> kPieces = {{{FormType::Fugue, false, 96},
                                             {FormType::PreludeAndFugue, false, 12},
                                             {FormType::PreludeAndFugue, false, 26},
                                             {FormType::PreludeAndFugue, false, 55},
                                             {FormType::PreludeAndFugue, false, 82},
                                             {FormType::PreludeAndFugue, true, 5},
                                             {FormType::PreludeAndFugue, true, 16},
                                             {FormType::PreludeAndFugue, true, 61},
                                             {FormType::PreludeAndFugue, true, 87}}};
  int set_off_chord_heads = 0;
  for (const Piece& piece : kPieces) {
    const std::uint16_t bars = piece.form == FormType::Fugue ? 44 : 48;
    const HarnessFixture fx = buildChainFixture(piece.form, SubjectCharacter::Severe, piece.minor,
                                                piece.seed, DurationScale::Medium, bars);
    const ComposeResult result = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
    const std::string where = std::string(formTypeToString(piece.form)) +
                              (piece.minor ? " minor" : " major") + " seed " +
                              std::to_string(piece.seed);
    EXPECT_TRUE(result.validation.failures.empty()) << where;
    // The last episode keeps all three voices.
    const Tick last_episode = episodeSpans(fx).back().start_tick;
    const auto links = chainLinks(fx);
    EXPECT_TRUE(
        std::any_of(links.begin(), links.end(),
                    [&](const auto& link) { return link.first.suspension_tick >= last_episode; }))
        << where << ": no chain under two accompanying voices";
    // A head its own selector set off the chord carries the stamp; a chain moved no such head.
    const auto set_off_chord = [&](VoiceId voice, Tick tick) {
      for (std::size_t idx = 0; idx < result.notes.size(); ++idx) {
        const NoteProvenance& prov = result.provenance[idx];
        if (result.notes[idx].voice == voice && prov.has_authored_note &&
            prov.authored_start_tick == tick &&
            (prov.satisfied_rules & ruleBitMask(RuleBit::FigurationAnchorOffChord)).any())
          return true;
      }
      return false;
    };
    for (const FigurationSection& section : fx.material.figuration_sections) {
      for (const MaterialNote& note : section.notes) {
        const auto& relaxed = section.relaxed_anchor_ticks;
        if (note.start_tick % kBar != 0 || section.is_pedal_prep ||
            std::find(relaxed.begin(), relaxed.end(), note.start_tick) != relaxed.end())
          continue;
        if (set_off_chord(section.voice, note.start_tick)) {
          ++set_off_chord_heads;
          continue;
        }
        EXPECT_TRUE(rule_helpers::isFigurationAnchorTone(fx.harmony, note.start_tick, note.pitch))
            << where << " voice " << static_cast<int>(section.voice) << " tick " << note.start_tick;
      }
    }
  }
  std::printf("[figuration] bar heads set off the chord under a chain: %d\n", set_off_chord_heads);
}

// The sixteenths leading into a chain start on a beat, so the first of them never stands an
// unresolved fourth above a bass that holds; each of these pieces offers such a stride.
TEST(FormFugueChainTest, TheLeadIntoAChainWritesNoFourthOverAHeldBass) {
  struct Piece {
    Key tonic;
    bool minor;
    std::uint16_t bars;
    std::uint32_t seed;
  };
  constexpr std::array<Piece, 4> kPieces = {{{Key::Eb, false, 124, 9},
                                             {Key::E, false, 124, 16},
                                             {Key::Ab, true, 124, 8},
                                             {Key::F, false, 128, 11}}};
  int chains = 0;
  for (const Piece& piece : kPieces) {
    ComposeRequest req;
    req.form = FormType::Fugue;
    req.character = SubjectCharacter::Noble;
    req.tonic = piece.tonic;
    req.is_minor = piece.minor;
    req.target_bars = piece.bars;
    req.seed = piece.seed;
    HarnessFixture fx;
    ASSERT_EQ(buildFormFixture(req, &fx), FormDirectorStatus::Ok);
    const ComposeResult result = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
    const VoiceOnsetIndex index(result.notes);
    const auto lowest = [&](Tick tick) {
      int pitch = -1;
      for (VoiceId voice = 0; voice < 3; ++voice) {
        index.forEachSoundingAt(voice, tick, [&](std::size_t idx) {
          const int tone = result.notes[idx].pitch;
          pitch = pitch < 0 ? tone : std::min(pitch, tone);
          return true;
        });
      }
      return pitch;
    };
    for (const auto& [first, second] : chainLinks(fx)) {
      ++chains;
      constexpr Tick kOneBeat = kTicksPerBeat;
      const Tick beat = first.preparation_tick - kOneBeat;
      const auto top_at = [&](Tick tick) {
        const std::size_t idx = index.soundingAt(0, tick);
        return idx < result.notes.size() ? static_cast<int>(result.notes[idx].pitch) : -1;
      };
      const int lead = top_at(beat);
      const int bass = lowest(beat);
      const int fall = lead - top_at(beat + kOneBeat / 4);
      EXPECT_FALSE((lead - bass) % 12 == interval::kPerfect4th && fall != 1 && fall != 2 &&
                   lowest(beat + kOneBeat) == bass)
          << "seed " << piece.seed << " tick " << beat << " pitch " << lead << " over " << bass;
    }
  }
  EXPECT_GT(chains, 0);
}

// A voice that rests a bar after a chain is heard to come back from the chain's last tone; its
// re-entry makes no hidden perfect with the other upper voice.
TEST(FormFugueChainTest, AChainLeavesNoHiddenPerfectAcrossABarOfRest) {
  for (SubjectCharacter character : {SubjectCharacter::Noble, SubjectCharacter::Severe}) {
    ComposeRequest req;
    req.form = FormType::PreludeAndFugue;
    req.character = character;
    req.tonic = Key::G;
    req.is_minor = true;
    req.target_bars = 96;
    req.seed = 13;
    HarnessFixture fx;
    ASSERT_EQ(buildFormFixture(req, &fx), FormDirectorStatus::Ok);
    const ComposeResult result = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
    const Tick entry = 72 * kBar;
    std::array<int, 2> before = {{-1, -1}};
    std::array<int, 2> after = {{-1, -1}};
    std::array<Tick, 2> latest = {{0, 0}};
    for (const NoteEvent& note : result.notes) {
      if (note.voice > 1)
        continue;
      if (note.start_tick == entry)
        after[note.voice] = note.pitch;
      if (note.start_tick < entry && note.start_tick >= latest[note.voice]) {
        latest[note.voice] = note.start_tick;
        before[note.voice] = note.pitch;
      }
    }
    ASSERT_GE(after[0], 0);
    ASSERT_GE(after[1], 0);
    EXPECT_NE(perfectMotionRank(before[0], after[0], before[1], after[1]), kMotionRankHidden);
  }
}

// The tones a chain is free to choose hear the other voices: the walk into the preparation forms
// no cross relation, and the last resolution forms one only where its other inflection would
// form one too, leave for the next head by an augmented step, or no longer be a 7-6. The held
// tones and the first resolution take the pitch the next head gives them; those are counted.
TEST(FormFugueChainTest, AChainsFreeTonesFormNoCrossRelation) {
  constexpr Tick kBeat = static_cast<Tick>(kTicksPerBeat);
  constexpr Tick kSixteenth = kBeat / 4;
  struct Expected {
    FormType form;
    int chains;
    int fixed_sites;
  };
  // What the sweep composes: seeds 1 to 16, both modes, 88 and 124 bars.
  constexpr std::array<Expected, 2> kExpected = {
      {{FormType::Fugue, 158, 4}, {FormType::PreludeAndFugue, 115, 1}}};
  for (const Expected& expected : kExpected) {
    int chains = 0;
    int fixed_sites = 0;
    for (bool minor : {false, true}) {
      for (std::uint32_t seed = 1; seed <= 16; ++seed) {
        for (std::uint16_t bars : {std::uint16_t{88}, std::uint16_t{124}}) {
          const HarnessFixture fx = buildChainFixture(expected.form, SubjectCharacter::Severe,
                                                      minor, seed, DurationScale::Medium, bars);
          const ComposeResult result = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
          ThemeToneRegistry sounding;
          for (const NoteEvent& note : result.notes)
            sounding.record(note.start_tick, note.voice, note.pitch, note.duration);
          const VoiceOnsetIndex index(result.notes);
          const auto crosses = [&](Tick onset, Tick duration, int pitch) {
            std::vector<HeardTone> heard;
            sounding.tonesHeardAgainst(onset, duration, /*voice=*/0, /*num_voices=*/3, heard);
            return formsCrossRelation(pitch, heard, fx.harmony);
          };
          const std::string where = std::string(formTypeToString(expected.form)) +
                                    (minor ? " minor" : " major") + " seed " +
                                    std::to_string(seed) + " bars " + std::to_string(bars);
          for (const auto& [first, second] : chainLinks(fx)) {
            ++chains;
            const std::string at = where + " chain at " + std::to_string(first.suspension_tick);
            for (Tick onset = first.preparation_tick - kBeat; onset < first.preparation_tick;
                 onset += kSixteenth) {
              EXPECT_FALSE(crosses(onset, kSixteenth, index.pitchAt(0, onset)))
                  << at << ": walk tone at " << onset;
            }
            fixed_sites += crosses(first.preparation_tick, 2 * kBeat, first.suspension_pitch);
            fixed_sites += crosses(first.resolution_tick, second != nullptr ? 2 * kBeat : kBeat,
                                   first.resolution_pitch);
            if (second == nullptr ||
                !crosses(second->resolution_tick, kBeat, second->resolution_pitch))
              continue;
            ++fixed_sites;
            const int step = second->suspension_pitch - second->resolution_pitch;
            const int inflected = second->suspension_pitch - (3 - step);
            const Tick head_tick = second->resolution_tick + kBeat;
            DeclaredSuspensionReading reading = test::declaredReading(index, *second);
            reading.resolution_pitch = inflected;
            EXPECT_TRUE(
                crosses(second->resolution_tick, kBeat, inflected) ||
                isAugmentedStep(inflected, index.pitchAt(0, head_tick), fx.harmony, head_tick) ||
                !declaredSuspensionHolds(fx.harmony, reading, SuspensionType::Sus7_6))
                << at << ": the last resolution has an inflection that agrees";
          }
        }
      }
    }
    EXPECT_EQ(chains, expected.chains) << formTypeToString(expected.form);
    EXPECT_EQ(fixed_sites, expected.fixed_sites) << formTypeToString(expected.form);
  }
}

// An accompanying tone that a chain drives into a perfect fault is not moved to a tone in a
// cross relation. In this piece no other tone was left before bar 124, so that stride keeps its
// figure and the lowest voice its own tones.
TEST(FormFugueChainTest, AToneMovedForAChainFormsNoCrossRelation) {
  const HarnessFixture fx =
      buildChainFixture(FormType::Fugue, SubjectCharacter::Severe, /*is_minor=*/true, 11,
                        DurationScale::Medium, 128, Key::F);
  const ComposeResult result = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
  EXPECT_TRUE(result.validation.failures.empty());
  ThemeToneRegistry sounding;
  for (const NoteEvent& note : result.notes)
    sounding.record(note.start_tick, note.voice, note.pitch, note.duration);
  int examined = 0;
  for (const NoteEvent& note : result.notes) {
    if (note.voice != 2 || note.start_tick < barToTick(121) || note.start_tick >= barToTick(123))
      continue;
    ++examined;
    std::vector<HeardTone> heard;
    sounding.tonesHeardAgainst(note.start_tick, note.duration, note.voice, /*num_voices=*/3, heard);
    EXPECT_FALSE(formsCrossRelation(note.pitch, heard, fx.harmony))
        << static_cast<int>(note.pitch) << " at " << note.start_tick;
  }
  EXPECT_GT(examined, 0);
}

TEST(FormFugueChainTest, ABlockOfSeedsDrawsEachReferenceRateOnce) {
  const std::vector<int> kReference = {0,  0,  0,  0,  0,   0,   0,   0,   0,   0,   0,   23,  34,
                                       45, 59, 61, 97, 107, 114, 177, 204, 234, 239, 252, 261, 440};
  const auto block_size = static_cast<std::uint32_t>(kReference.size());
  for (std::uint32_t block = 0; block < 4; ++block) {
    std::vector<int> drawn;
    for (std::uint32_t seed = block * block_size; seed < (block + 1) * block_size; ++seed)
      drawn.push_back(episodeChainRate(seed));
    std::sort(drawn.begin(), drawn.end());
    EXPECT_EQ(drawn, kReference) << "block " << block;
  }
}

TEST(FormFugueChainTest, APieceHostsAsManyChainsAsItsRateGives) {
  constexpr int kFullyHostedRate = 335;
  for (std::uint32_t seed = 0; seed < 52; ++seed) {
    const int rate = episodeChainRate(seed);
    for (int episodes = 1; episodes <= 14; ++episodes) {
      int hosting = 0;
      for (int episode = 0; episode < episodes; ++episode)
        hosting += episodeHostsChain(seed, episode, episodes) ? 1 : 0;
      const std::string at = "seed " + std::to_string(seed) + " of " + std::to_string(episodes);
      EXPECT_EQ(hosting, episodeChainHosts(seed, episodes)) << at;
      EXPECT_EQ(hosting == 0, rate == 0) << at;
      if (hosting > 1 && hosting < episodes)
        EXPECT_LE(std::abs(2 * hosting * kFullyHostedRate - 2 * rate * episodes), kFullyHostedRate)
            << at;
    }
    EXPECT_FALSE(episodeHostsChain(seed, 0, 0));
  }
}

// The top voice rests a bar between an episode and its re-entry. The re-entry is a designed
// statement and so may be the one below it, so the episode's last tone is the one that can
// keep the pair from arriving on the octave it left.
TEST(FormFugueTest, EpisodeEndTakesNoParallelIntoTheReentryAfterARest) {
  int read = 0;
  for (SubjectCharacter character : {SubjectCharacter::Severe, SubjectCharacter::Noble}) {
    for (std::uint16_t bars : {72, 96}) {
      const HarnessFixture fx =
          buildChainFixture(FormType::PreludeAndFugue, character, /*is_minor=*/true, /*seed=*/12,
                            DurationScale::Medium, bars);
      const ComposeResult result = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
      const std::string where = "character " + std::to_string(static_cast<int>(character)) +
                                " bars " + std::to_string(bars);
      EXPECT_TRUE(result.validation.failures.empty()) << where;
      const auto pitch_at = [&](VoiceId voice, Tick tick) {
        for (const NoteEvent& note : result.notes) {
          if (note.voice == voice && note.start_tick <= tick &&
              tick < note.start_tick + note.duration)
            return static_cast<int>(note.pitch);
        }
        return -1;
      };
      for (const Span& span : episodeSpans(fx)) {
        const int last = pitch_at(0, span.end_tick - 1);
        const Tick entry = span.end_tick + kBar;
        if (pitch_at(0, span.end_tick) >= 0 || pitch_at(0, entry) < 0)
          continue;
        ++read;
        for (VoiceId other = 1; other < 3; ++other) {
          EXPECT_FALSE(formsStrictPerfectParallel(
              last, pitch_at(0, entry), pitch_at(other, entry - 1), pitch_at(other, entry)))
              << where << " voice " << static_cast<int>(other) << " tick " << entry;
        }
      }
    }
  }
  EXPECT_GE(read, 4) << "the pieces no longer rest before a re-entry";
}

// An episode outside the drawn set keeps every full stride's sixteen-note model and declares
// nothing, so a piece of rate 0 has no chain; a hosting one rewrites a single stride at most.
TEST(FormFugueChainTest, OnlyHostingEpisodesRewriteAStride) {
  constexpr Tick kStride = 2 * kBar;
  for (FormType form : {FormType::Fugue, FormType::PreludeAndFugue}) {
    int rewritten_episodes = 0;
    for (bool minor : {false, true}) {
      for (std::uint32_t seed : kSeeds) {
        const HarnessFixture fx = buildChainFixture(form, SubjectCharacter::Severe, minor, seed);
        const std::vector<Span> spans = episodeSpans(fx);
        const int episodes =
            static_cast<int>(std::count_if(spans.begin(), spans.end(), [](const Span& span) {
              return span.end_tick - span.start_tick >= kStride;
            }));
        for (int episode = 0; episode < static_cast<int>(spans.size()); ++episode) {
          const Span& span = spans[static_cast<std::size_t>(episode)];
          int rewritten = 0;
          for (const SequenceTemplate& tmpl : fx.material.sequence_templates) {
            if (tmpl.voice == 0 && tmpl.target_start_tick >= span.start_tick &&
                tmpl.target_start_tick < span.end_tick && tmpl.step_length_ticks == kStride &&
                tmpl.seed_pitches.size() != 16)
              ++rewritten;
          }
          int links = 0;
          for (const SuspensionPattern& pattern : fx.material.suspension_patterns) {
            if (pattern.voice == 0 && pattern.suspension_tick >= span.start_tick &&
                pattern.suspension_tick < span.end_tick && pattern.suspension_tick % kBar == 0)
              ++links;
          }
          const std::string at = std::string(formTypeToString(form)) +
                                 (minor ? " minor" : " major") + " seed " + std::to_string(seed) +
                                 " episode at " + std::to_string(span.start_tick);
          EXPECT_EQ(rewritten, links) << at;
          EXPECT_LE(links, episodeHostsChain(seed, episode, episodes) ? 1 : 0) << at;
          rewritten_episodes += rewritten != 0 ? 1 : 0;
        }
      }
    }
    EXPECT_GT(rewritten_episodes, 0) << formTypeToString(form);
  }
}

// Eleven of the 26 reference fugues hold no episode chain, and one block of seeds draws each
// reference rate once. The rest of the pieces differ widely in how many episodes host one.
TEST(FormFugueChainTest, PiecesDifferInHowManyEpisodesHostAChain) {
  constexpr std::uint32_t kBlock = 26;
  int without = 0;
  std::set<std::size_t> counts;
  for (std::uint32_t seed = kBlock; seed < 2 * kBlock; ++seed) {
    const std::size_t chains =
        chainLinks(buildChainFixture(FormType::Fugue, SubjectCharacter::Severe, /*is_minor=*/false,
                                     seed, DurationScale::Full))
            .size();
    without += chains == 0 ? 1 : 0;
    counts.insert(chains);
  }
  EXPECT_GE(without, 11);
  EXPECT_LE(without, 16);
  EXPECT_GE(counts.size(), 5u);
}

TEST(FormFugueChainTest, ChainsAreDeterministicPerSeed) {
  for (std::uint32_t seed : kSeeds) {
    const HarnessFixture lhs = buildChainFixture(FormType::Fugue, SubjectCharacter::Noble,
                                                 /*is_minor=*/true, seed);
    const HarnessFixture rhs = buildChainFixture(FormType::Fugue, SubjectCharacter::Noble,
                                                 /*is_minor=*/true, seed);
    ASSERT_EQ(lhs.material.suspension_patterns.size(), rhs.material.suspension_patterns.size());
    for (std::size_t idx = 0; idx < lhs.material.suspension_patterns.size(); ++idx) {
      const SuspensionPattern& left = lhs.material.suspension_patterns[idx];
      const SuspensionPattern& right = rhs.material.suspension_patterns[idx];
      EXPECT_EQ(std::tie(left.voice, left.preparation_tick, left.suspension_tick,
                         left.resolution_tick, left.suspension_pitch, left.resolution_pitch),
                std::tie(right.voice, right.preparation_tick, right.suspension_tick,
                         right.resolution_tick, right.suspension_pitch, right.resolution_pitch))
          << "seed " << seed << " pattern " << idx;
    }
    ASSERT_EQ(lhs.material.sequence_templates.size(), rhs.material.sequence_templates.size());
    for (std::size_t idx = 0; idx < lhs.material.sequence_templates.size(); ++idx) {
      EXPECT_EQ(lhs.material.sequence_templates[idx].seed_pitches,
                rhs.material.sequence_templates[idx].seed_pitches)
          << "seed " << seed << " template " << idx;
      EXPECT_EQ(lhs.material.sequence_templates[idx].seed_durations,
                rhs.material.sequence_templates[idx].seed_durations)
          << "seed " << seed << " template " << idx;
    }
  }
}

// The start stride is drawn per episode, so the chain does not sit on the same stride of
// every episode in every piece.
TEST(FormFugueChainTest, SeedsPlaceChainsOnDifferentStrides) {
  std::set<Tick> strides;
  for (std::uint32_t seed = 1; seed <= 8; ++seed) {
    const HarnessFixture fx =
        buildChainFixture(FormType::Fugue, SubjectCharacter::Severe, /*is_minor=*/false, seed);
    const std::vector<Span> spans = episodeSpans(fx);
    for (const auto& [first, second] : chainLinks(fx)) {
      for (const Span& span : spans) {
        if (span.start_tick <= first.suspension_tick && first.suspension_tick < span.end_tick)
          strides.insert((first.suspension_tick - span.start_tick) / (2 * kBar));
      }
    }
  }
  EXPECT_GE(strides.size(), 2u);
}

// A figuration line that stepped down onto beat 1 or 3 may hold its upper tone over the beat.
// Each such suspension is one held note that passes the declared rules as composed, lies in
// one figuration span, and overlaps no other declared suspension.
TEST(FormFugueSuspensionTest, FigurationStepsHoldOverStrongBeats) {
  constexpr Tick kBeat = static_cast<Tick>(kTicksPerBeat);
  for (FormType form : {FormType::Fugue, FormType::PreludeAndFugue}) {
    std::size_t holds = 0;
    for (SubjectCharacter character : kChainCharacters) {
      for (bool minor : {false, true}) {
        for (std::uint32_t seed : kSeeds) {
          const HarnessFixture fx = buildChainFixture(form, character, minor, seed);
          const ComposeResult result = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
          const std::string where = std::string(formTypeToString(form)) + " " +
                                    subjectCharacterToString(character) +
                                    (minor ? " minor" : " major") + " seed " + std::to_string(seed);
          EXPECT_TRUE(result.validation.failures.empty()) << where;
          const std::vector<SuspensionPattern>& patterns = fx.material.suspension_patterns;
          EXPECT_EQ(test::holdingSuspensions(fx.harmony, result.notes, patterns).size(),
                    patterns.size())
              << where << ": a declared suspension does not hold";
          for (const SuspensionPattern& pattern : patterns) {
            if (isEpisodeChainPattern(fx, pattern))
              continue;
            ++holds;
            const std::string at = where + " voice " + std::to_string(pattern.voice) + " tick " +
                                   std::to_string(pattern.suspension_tick);
            EXPECT_EQ(pattern.suspension_tick % (2 * kBeat), 0u) << at;
            const Tick delay = pattern.resolution_tick - pattern.suspension_tick;
            EXPECT_TRUE(delay == kBeat || delay == kBeat / 2) << at << ": delay " << delay;
            EXPECT_TRUE(std::any_of(result.notes.begin(), result.notes.end(),
                                    [&](const NoteEvent& note) {
                                      return note.voice == pattern.voice &&
                                             note.start_tick == pattern.preparation_tick &&
                                             note.start_tick + note.duration ==
                                                 pattern.resolution_tick &&
                                             note.pitch == pattern.suspension_pitch;
                                    }))
                << at << ": the held tone is not one note";
            EXPECT_TRUE(std::any_of(fx.voice_plan.spans.begin(), fx.voice_plan.spans.end(),
                                    [&](const Span& span) {
                                      return span.voice == pattern.voice &&
                                             span.intent == VoiceIntent::FigurationCarrier &&
                                             span.start_tick <= pattern.preparation_tick &&
                                             pattern.resolution_tick < span.end_tick;
                                    }))
                << at << ": not inside one figuration span";
            for (const SuspensionPattern& other : patterns) {
              EXPECT_FALSE(other.suspension_tick != pattern.suspension_tick &&
                           other.preparation_tick < pattern.resolution_tick &&
                           pattern.preparation_tick < other.resolution_tick)
                  << at << ": overlaps the one at " << other.suspension_tick;
            }
          }
        }
      }
    }
    EXPECT_GT(holds, 0u) << formTypeToString(form);
  }
}

namespace {

struct SceneTone {
  double beat;
  double beats;
  int pitch;
};

// Three 4/4 bars of a settled fugue texture in C: an upper line no pass may move and a figured
// bass, the middle voice silent. The second bar's chord is G7.
struct BassSeventhScene {
  std::vector<SceneTone> upper;
  std::vector<SceneTone> bass;
  std::uint8_t first_root = 0;
  std::vector<SuspensionPattern> suspensions = {};
};

std::vector<int> settledBass(const BassSeventhScene& scene) {
  constexpr Tick kBar = static_cast<Tick>(kTicksPerBar);
  const auto ticks = [](double beats) { return static_cast<Tick>(beats * kTicksPerBeat); };
  HarnessFixture out;
  SpanId next_id = 0;
  out.voice_plan.num_voices = 3;
  Span span;
  span.voice = 0;
  span.end_tick = 3 * kBar;
  span.intent = VoiceIntent::HarmonicSupport;
  out.voice_plan.spans.push_back(span);
  const std::uint8_t roots[] = {scene.first_root, 7, 0};
  for (Tick bar = 0; bar < 3; ++bar) {
    ChordEvent chord;
    chord.start_tick = bar * kBar;
    chord.root_pc = roots[bar];
    chord.quality = bar == 1 ? ChordQuality::Dominant7 : ChordQuality::Major;
    out.harmony.chords.push_back(chord);
  }
  out.material.suspension_patterns = scene.suspensions;
  FugueAssembly asm_ctx{&out, &next_id, {}};
  for (const SceneTone& tone : scene.upper) {
    asm_ctx.theme_tones.record(ticks(tone.beat), 0, tone.pitch, ticks(tone.beats));
  }
  FigurationSection section;
  section.voice = 2;
  section.end_tick = 3 * kBar;
  for (const SceneTone& tone : scene.bass) {
    asm_ctx.theme_tones.record(ticks(tone.beat), 2, tone.pitch, ticks(tone.beats));
    section.notes.push_back(
        {ticks(tone.beat), ticks(tone.beats), static_cast<std::uint8_t>(tone.pitch)});
  }
  out.material.figuration_sections.push_back(section);
  settleFugueSection(asm_ctx, /*first_bar=*/0);
  std::vector<int> pitches;
  for (const FigurationSection& settled : out.material.figuration_sections) {
    for (const MaterialNote& note : settled.notes)
      pitches.push_back(note.pitch);
  }
  return pitches;
}

}  // namespace

TEST(FormFugueBassSeventhTest, AFreshSeventhIsPreparedReplacedOrResolvedInThatOrder) {
  // F major before it holds the F: the tone before becomes the seventh, the next one its step.
  EXPECT_EQ(settledBass({{{0, 4, 72}, {4, 4, 67}, {8, 4, 76}},
                         {{0, 2, 45}, {2, 2, 48}, {4, 2, 41}, {6, 2, 43}, {8, 4, 36}},
                         5}),
            (std::vector<int>{45, 41, 41, 40, 36}));
  // C major before it does not, and G is clean under B.
  EXPECT_EQ(settledBass({{{0, 4, 72}, {4, 4, 71}, {8, 4, 72}},
                         {{0, 2, 45}, {2, 2, 45}, {4, 2, 41}, {6, 2, 43}, {8, 4, 48}}}),
            (std::vector<int>{45, 45, 43, 43, 48}));
  // No other tone of the chord is clean under G.
  EXPECT_EQ(settledBass({{{0, 4, 72}, {4, 4, 67}, {8, 4, 76}},
                         {{0, 2, 36}, {2, 2, 40}, {4, 2, 41}, {6, 2, 43}, {8, 4, 36}}}),
            (std::vector<int>{36, 40, 41, 40, 36}));
}

TEST(FormFugueBassSeventhTest, APreparedSeventhStepsDownOrGivesWayUnlessTied) {
  // Struck again: its next tone becomes the step below.
  EXPECT_EQ(settledBass({{{0, 4, 72}, {4, 4, 71}, {8, 4, 72}},
                         {{0, 2, 45}, {2, 2, 41}, {4, 2, 41}, {6, 2, 43}, {8, 4, 36}},
                         5}),
            (std::vector<int>{45, 41, 41, 40, 36}));
  // Under D the step would strike a seventh, so another chord tone opens the bar.
  const std::vector<SceneTone> upper = {{0, 4, 72}, {4, 2, 71}, {6, 2, 74}, {8, 4, 72}};
  EXPECT_EQ(settledBass({upper, {{0, 2, 45}, {2, 2, 41}, {4, 2, 41}, {6, 2, 43}, {8, 4, 48}}, 5}),
            (std::vector<int>{45, 41, 43, 43, 48}));
  // Tied over the bar line it is one tone and stays.
  EXPECT_EQ(settledBass({upper, {{0, 2, 45}, {2, 4, 41}, {6, 2, 43}, {8, 4, 48}}, 5}),
            (std::vector<int>{45, 41, 43, 48}));
  // One that steps down already is never touched.
  EXPECT_EQ(settledBass({{{0, 4, 72}, {4, 4, 71}, {8, 4, 72}},
                         {{0, 2, 45}, {2, 2, 41}, {4, 2, 41}, {6, 2, 40}, {8, 4, 36}},
                         5}),
            (std::vector<int>{45, 41, 41, 40, 36}));
}

TEST(FormFugueBassSeventhTest, AThirdMayReplaceAStepButNoSecondLeapFollowsALeap) {
  // Every step of the line is a second; G is reached by a third.
  EXPECT_EQ(settledBass({{{0, 4, 72}, {4, 4, 71}, {8, 4, 72}},
                         {{0, 2, 38}, {2, 2, 40}, {4, 2, 41}, {6, 2, 43}, {8, 4, 45}}}),
            (std::vector<int>{38, 40, 43, 43, 45}));
  // A fourth up into D already: a second fourth up to G is refused, and nothing else is clean.
  const std::vector<int> two_leaps = {33, 38, 41, 45, 48};
  EXPECT_EQ(settledBass({{{0, 4, 72}, {4, 4, 71}, {8, 4, 72}},
                         {{0, 2, 33}, {2, 2, 38}, {4, 2, 41}, {6, 2, 45}, {8, 4, 48}}}),
            two_leaps);
}

TEST(FormFugueBassSeventhTest, NoFourthIsLeftOnTheBeatBeforeNorOnABeatNobodyStrikes) {
  // C over G on beat 4 is left by the bass; with G at the bar head it would stand.
  const std::vector<int> fourth_before = {45, 43, 41, 43, 48};
  EXPECT_EQ(settledBass({{{0, 4, 72}, {4, 4, 74}, {8, 4, 72}},
                         {{0, 3, 45}, {3, 1, 43}, {4, 2, 41}, {6, 2, 43}, {8, 4, 48}}}),
            fourth_before);
  // The upper tone enters half a beat after beat 2 and sounds on over beat 3: C there would be a
  // fourth over G, D is a fifth.
  const std::vector<SceneTone> bass = {{0, 2, 40}, {2, 2, 40}, {4, 4, 41}, {8, 4, 43}};
  EXPECT_EQ(settledBass({{{0, 4, 72}, {4, 1.5, 71}, {5.5, 2.5, 72}, {8, 4, 72}}, bass}),
            (std::vector<int>{40, 40, 41, 40}));
  EXPECT_EQ(settledBass({{{0, 4, 72}, {4, 1.5, 71}, {5.5, 2.5, 74}, {8, 4, 72}}, bass}),
            (std::vector<int>{40, 40, 43, 43}));
}

TEST(FormFugueBassSeventhTest, ARestInEitherLineDoesNotHideAPerfectMotion) {
  // The upper line rests and comes back a fourth higher: over E to G that is a hidden fifth.
  const std::vector<SceneTone> bass = {{0, 2, 40}, {2, 2, 40}, {4, 2, 41}, {6, 2, 43}, {8, 4, 48}};
  EXPECT_EQ(settledBass({{{0, 2, 69}, {4, 4, 74}, {8, 4, 72}}, bass}),
            (std::vector<int>{40, 40, 41, 43, 48}));
  // Back on the tone it left, it does not move at all.
  EXPECT_EQ(settledBass({{{0, 2, 74}, {4, 4, 74}, {8, 4, 72}}, bass}),
            (std::vector<int>{40, 40, 43, 43, 48}));
  // The bass itself rests before the bar head.
  const std::vector<SceneTone> entering = {{0, 2, 40}, {4, 2, 41}, {6, 2, 43}, {8, 4, 48}};
  EXPECT_EQ(settledBass({{{0, 4, 69}, {4, 4, 74}, {8, 4, 72}}, entering}),
            (std::vector<int>{40, 41, 43, 48}));
  EXPECT_EQ(settledBass({{{0, 8, 74}, {8, 4, 72}}, entering}), (std::vector<int>{40, 43, 43, 48}));
  // It rests after the bar-head tone: G to C under B rising to G is a hidden fifth, under B
  // falling to G it is contrary motion.
  const std::vector<SceneTone> leaving = {{0, 2, 45}, {2, 2, 45}, {4, 2, 41}, {8, 4, 48}};
  EXPECT_EQ(settledBass({{{0, 4, 72}, {4, 4, 71}, {8, 4, 79}}, leaving}),
            (std::vector<int>{45, 45, 41, 48}));
  EXPECT_EQ(settledBass({{{0, 4, 72}, {4, 4, 71}, {8, 4, 67}}, leaving}),
            (std::vector<int>{45, 45, 43, 48}));
}

TEST(FormFugueBassSeventhTest, NoToneIsLeftUnderAnAppoggiaturaThatCannotResolve) {
  const std::vector<SceneTone> upper = {{0, 4, 71}, {4, 4, 67}, {8, 4, 71}};
  // A leaning on G would clash with the bass G and resolve only over the D a fourth below it.
  EXPECT_EQ(settledBass({upper, {{0, 2, 45}, {2, 2, 43}, {4, 1, 41}, {5, 3, 38}, {8, 4, 43}}}),
            (std::vector<int>{45, 43, 41, 40, 43}));
  // The bass goes on by step.
  EXPECT_EQ(settledBass({upper, {{0, 2, 45}, {2, 2, 43}, {4, 1, 41}, {5, 3, 45}, {8, 4, 43}}}),
            (std::vector<int>{45, 43, 43, 45, 43}));
  // The bass still sounds as the appoggiatura resolves.
  EXPECT_EQ(settledBass({upper, {{0, 2, 45}, {2, 2, 43}, {4, 3, 41}, {7, 1, 38}, {8, 4, 43}}}),
            (std::vector<int>{45, 43, 43, 38, 43}));
  // The upper G is not struck with the bass tone.
  EXPECT_EQ(settledBass({{{0, 3, 71}, {3, 5, 67}, {8, 4, 71}},
                         {{0, 2, 45}, {2, 2, 43}, {4, 1, 41}, {5, 3, 38}, {8, 4, 43}}}),
            (std::vector<int>{45, 43, 43, 38, 43}));
}

TEST(FormFugueBassSeventhTest, ADeclaredSuspensionKeepsItsTones) {
  constexpr Tick kBeat = static_cast<Tick>(kTicksPerBeat);
  BassSeventhScene scene{{{0, 4, 72}, {4, 4, 71}, {8, 4, 72}},
                         {{0, 2, 45}, {2, 2, 45}, {4, 2, 41}, {6, 2, 43}, {8, 4, 48}}};
  SuspensionPattern pattern;
  pattern.voice = 2;
  pattern.preparation_tick = 2 * kBeat;
  pattern.suspension_tick = 4 * kBeat;
  pattern.resolution_tick = 6 * kBeat;
  scene.suspensions.push_back(pattern);
  EXPECT_EQ(settledBass(scene), (std::vector<int>{45, 45, 41, 43, 48}));
}

// Where the lowest line's figuration stands on the declared seventh at a bar head, a seventh it
// strikes again falls by step in most cases. Statement tones on the seventh are left as they are.
TEST(FormFugueBassSeventhTest, RepeatedSeventhsInTheLowestLineMostlyStepDown) {
  constexpr Tick kBar = static_cast<Tick>(kTicksPerBar);
  struct Expected {
    FormType form;
    int fewest_falling;
    int most_others;
  };
  for (const Expected& expected :
       {Expected{FormType::Fugue, 50, 12}, Expected{FormType::PreludeAndFugue, 50, 10}}) {
    SCOPED_TRACE(formTypeToString(expected.form));
    test::ShippedSurface surface;
    surface.forms = {expected.form};
    surface.lengths = test::LengthAxis::Longest;
    int falling = 0;
    int others = 0;
    int statements = 0;
    for (const test::ShippedCell& cell : test::shippedRequestCells(surface)) {
      HarnessFixture fx;
      ASSERT_EQ(buildFormFixture(cell.request, &fx), FormDirectorStatus::Ok);
      const ComposeResult result = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
      ASSERT_EQ(result.notes.size(), result.provenance.size());
      std::array<std::vector<std::size_t>, 3> lines;
      for (std::size_t idx = 0; idx < result.notes.size(); ++idx) {
        ASSERT_LT(result.notes[idx].voice, lines.size());
        lines[result.notes[idx].voice].push_back(idx);
      }
      for (std::vector<std::size_t>& line : lines) {
        std::sort(line.begin(), line.end(), [&](std::size_t lhs, std::size_t rhs) {
          return result.notes[lhs].start_tick < result.notes[rhs].start_tick;
        });
      }
      const auto end_of = [&](std::size_t idx) {
        return result.notes[idx].start_tick + result.notes[idx].duration;
      };
      const Tick piece_end = static_cast<Tick>(cell.request.target_bars) * kBar;
      for (Tick head = kBar; head < piece_end; head += kBar) {
        const ChordEvent* chord = rule_helpers::chordAt(fx.harmony, head);
        if (chord == nullptr || !hasSeventh(chord->quality))
          continue;
        int sounding = 0;
        const std::vector<std::size_t>* lowest = nullptr;
        std::size_t at = 0;
        for (const std::vector<std::size_t>& line : lines) {
          for (std::size_t pos = 0; pos < line.size(); ++pos) {
            if (result.notes[line[pos]].start_tick > head || end_of(line[pos]) <= head)
              continue;
            ++sounding;
            if (lowest == nullptr ||
                result.notes[line[pos]].pitch < result.notes[(*lowest)[at]].pitch) {
              lowest = &line;
              at = pos;
            }
          }
        }
        if (sounding < 2)
          continue;
        const std::size_t tone = (*lowest)[at];
        const int pitch = result.notes[tone].pitch;
        if (pitch % 12 != (chord->root_pc + seventhOffset(chord->quality)) % 12)
          continue;
        if (result.provenance[tone].voice_intent != VoiceIntent::FigurationCarrier) {
          ++statements;
          continue;
        }
        if (result.notes[tone].start_tick < head || at == 0 || at + 1 >= lowest->size())
          continue;
        const std::size_t before = (*lowest)[at - 1];
        const std::size_t after = (*lowest)[at + 1];
        if (result.notes[before].pitch != pitch || end_of(before) != head)
          continue;
        const int fall = pitch - static_cast<int>(result.notes[after].pitch);
        const bool steps = result.notes[after].start_tick == end_of(tone) && fall >= 1 && fall <= 2;
        ++(steps ? falling : others);
      }
    }
    EXPECT_GE(falling, expected.fewest_falling);
    EXPECT_LE(others, expected.most_others);
    EXPECT_GT(statements, 0);
  }
}

// The seventh this bass strikes again at bar 17 already falls by step.
TEST(FormFugueBassSeventhTest, ASeventhThatAlreadyFallsStaysInItsPiece) {
  constexpr Tick kHead = 16 * static_cast<Tick>(kTicksPerBar);
  constexpr Tick kSixteenth = static_cast<Tick>(kTicksPerBeat) / 4;
  int examined = 0;
  for (SubjectCharacter character : {SubjectCharacter::Noble, SubjectCharacter::Severe}) {
    for (std::uint16_t bars :
         {resolveBars(FormType::Fugue, DurationScale::Full, 0),
          test::shippedLengths(FormType::Fugue, test::LengthAxis::Longest)[0]}) {
      SCOPED_TRACE(std::string(subjectCharacterToString(character)) + " " + std::to_string(bars));
      const HarnessFixture fx = buildChainFixture(FormType::Fugue, character, /*is_minor=*/false,
                                                  /*seed=*/1, DurationScale::Medium, bars, Key::G);
      const ComposeResult result = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
      const auto bass_strikes = [&](Tick tick, int pitch) {
        return std::any_of(result.notes.begin(), result.notes.end(), [&](const NoteEvent& note) {
          return note.voice == 2 && note.start_tick == tick && note.pitch == pitch;
        });
      };
      EXPECT_TRUE(bass_strikes(kHead - 2 * static_cast<Tick>(kTicksPerBeat), 41));
      EXPECT_TRUE(bass_strikes(kHead, 41));
      EXPECT_TRUE(bass_strikes(kHead + kSixteenth, 40));
      ++examined;
    }
  }
  EXPECT_EQ(examined, 4);
}

}  // namespace bach::composer
