// ToccataAndFugue and FantasiaAndFugue form-builder tests.
//
// These cover the two sectional builders in form_sectional.cpp
// (buildToccataAndFugueForm / buildFantasiaAndFugueForm), driven through the
// form-director entry point (buildFormFixture) and the full Composer pipeline.
// Each form is a FREE opening section (toccata or fantasia) led by V0, supported
// by a V2 pedal-point layer and a V1 head-punctuation layer (BWV565 / BWV538
// pedal idiom), then a 3-voice fugue tail confined to disjoint per-voice
// register bands; the only inter-voice rule that can fire is voice_crossing.
//
// Coverage:
//   - both forms validate Ok and are deterministic across
//     seeds {1,5,42,99} x {Major,Minor} x bars {16, 32, 64, 128}.
//   - the free section carries V2 pedal + V1 punctuation before the fugue
//     boundary, and the exposition entries appear after it (V0 subject, V1
//     answer -5, V2 re-entry -12).
//   - the V0 subject first 16 quarters == the selected catalog slot.
//   - a stretto is present when fugue_bars >= 12.
//   - the final ChordEvent / coda lands on the tonic (Picardy when minor + even
//     seed).
//   - toccata: the Material ToccataSection archetype == seed % 4.
//   - fantasia: adjacent FantasiaSection density / register contrast clears the
//     section_contrast_required threshold.
//   - the arc climax bar index lands inside the fugue part for N >= 24.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "composer/arc.h"
#include "composer/character_profile.h"
#include "composer/composer.h"
#include "composer/figuration.h"
#include "composer/form_director.h"
#include "composer/harmonic_plan.h"
#include "composer/harness_fixture.h"
#include "composer/material.h"
#include "composer/minor_material.h"
#include "composer/rule_helpers.h"
#include "composer/subject_catalog.h"
#include "composer/texture_helpers.h"
#include "composer/validation.h"
#include "composer/voice_intent.h"
#include "core/basic_types.h"
#include "core/pitch_utils.h"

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

// Build a resolved request for a form via the public director path.
HarnessFixture buildFixture(FormType form, std::uint32_t seed, bool is_minor,
                            std::uint16_t target_bars, FormDirectorStatus* status_out = nullptr,
                            SubjectCharacter character = SubjectCharacter::Severe) {
  ComposeRequest req;
  req.form = form;
  req.seed = seed;
  req.is_minor = is_minor;
  req.character = character;
  req.target_bars = target_bars;
  HarnessFixture fixture;
  const FormDirectorStatus status = buildFormFixture(req, &fixture);
  if (status_out != nullptr) {
    *status_out = status;
  }
  return fixture;
}

// Mirror the builder's split policy so tests can locate the fugue boundary.
int freeBarsFor(int total) {
  int free_bars = ((total * 3 / 8 + 2) / 4) * 4;
  free_bars = std::max(8, free_bars);
  // Keep a full four-bar answer plus the two-bar cadence in the fugue tail.
  // At the 16-bar minimum this caps the preferred 8-bar opening at 6 bars;
  // longer forms retain their established split.
  return std::min(free_bars, total - 10);
}

const std::array<std::uint32_t, 4> kSeeds = {1, 5, 42, 99};
const std::array<std::uint16_t, 4> kBarLengths = {16, 32, 64, 128};
const std::array<FormType, 2> kForms = {FormType::ToccataAndFugue, FormType::FantasiaAndFugue};

const char* formName(FormType form) {
  return form == FormType::ToccataAndFugue ? "toccata" : "fantasia";
}

}  // namespace

// --- 1. Validation + determinism across the full matrix ---------------------

TEST(FormSectionalTest, BothFormsValidateAndAreDeterministic) {
  for (FormType form : kForms) {
    for (std::uint32_t seed : kSeeds) {
      for (bool minor : {false, true}) {
        for (std::uint16_t bars : kBarLengths) {
          FormDirectorStatus status = FormDirectorStatus::UnknownForm;
          const HarnessFixture fx = buildFixture(form, seed, minor, bars, &status);
          ASSERT_EQ(status, FormDirectorStatus::Ok)
              << formName(form) << " seed " << seed << " bars " << bars << " director not Ok";
          const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
          const Span* failed_span = nullptr;
          if (!r.validation.failures.empty()) {
            const SpanId failed_id = r.validation.failures.front().span_id;
            const auto it = std::find_if(fx.voice_plan.spans.begin(), fx.voice_plan.spans.end(),
                                         [&](const Span& span) { return span.id == failed_id; });
            if (it != fx.voice_plan.spans.end())
              failed_span = &*it;
          }
          EXPECT_TRUE(r.validation.failures.empty())
              << formName(form) << " seed " << seed << (minor ? " minor" : " major") << " bars "
              << bars << " first failure="
              << (r.validation.failures.empty() ? "" : r.validation.failures.front().rule_id)
              << " span="
              << (r.validation.failures.empty() ? kInvalidSpanId
                                                : r.validation.failures.front().span_id)
              << " voice=" << (failed_span == nullptr ? 255 : failed_span->voice)
              << " ticks=" << (failed_span == nullptr ? 0 : failed_span->start_tick) << ".."
              << (failed_span == nullptr ? 0 : failed_span->end_tick);
          EXPECT_FALSE(hasRule(r.validation, "voice_crossing"))
              << formName(form) << " seed " << seed << " bars " << bars << " has voice crossing";
          ASSERT_FALSE(r.notes.empty());

          // Determinism: a second build is byte-identical in note content.
          const HarnessFixture fx2 = buildFixture(form, seed, minor, bars);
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
}

// --- Registration terrace (fixture metadata only, never a note) -------------

TEST(FormSectionalTest, ToccataDeclaresOneRegistrationTerraceAtFugueBoundary) {
  for (std::uint16_t bars : kBarLengths) {
    const HarnessFixture fx = buildFixture(FormType::ToccataAndFugue, 5, false, bars);
    ASSERT_EQ(fx.registration_step_ticks.size(), 1u) << "bars " << bars;
    const Tick boundary = static_cast<Tick>(freeBarsFor(bars)) * kBar;
    EXPECT_EQ(fx.registration_step_ticks.front(), boundary) << "bars " << bars;
  }
}

TEST(FormSectionalTest, FantasiaDeclaresSectionCadenceAndRegistrationAtFreeBoundary) {
  for (std::uint32_t seed : {3u, 42u}) {
    for (std::uint16_t bars : kBarLengths) {
      const HarnessFixture fx = buildFixture(FormType::FantasiaAndFugue, seed, false, bars);
      const int free_bars = freeBarsFor(bars);
      // The free fantasia section closes at its final bar before the fugue.
      ASSERT_EQ(fx.section_cadence_ticks.size(), 1u) << "seed " << seed << " bars " << bars;
      EXPECT_EQ(fx.section_cadence_ticks.front(), static_cast<Tick>(free_bars - 1) * kBar)
          << "seed " << seed << " bars " << bars;
      // The organ steps up a stop at the fantasia->fugue boundary.
      ASSERT_EQ(fx.registration_step_ticks.size(), 1u) << "seed " << seed << " bars " << bars;
      EXPECT_EQ(fx.registration_step_ticks.front(), static_cast<Tick>(free_bars) * kBar)
          << "seed " << seed << " bars " << bars;
      // The declared cadence sits strictly inside the piece, before the fugue.
      EXPECT_GT(fx.section_cadence_ticks.front(), 0);
      EXPECT_LT(fx.section_cadence_ticks.front(), fx.registration_step_ticks.front());
    }
  }
}

TEST(FormSectionalTest, FreeCloseAndAnswerEntryDeclareFunctionalHarmony) {
  for (FormType form : kForms) {
    for (bool minor : {false, true}) {
      const int bars = 32;
      const int free_bars = freeBarsFor(bars);
      const int answer_bar = free_bars + 4;
      const HarnessFixture fx = buildFixture(form, 42, minor, bars);

      const auto chord_at_bar = [&](int bar) -> const ChordEvent* {
        const Tick tick = static_cast<Tick>(bar) * kBar;
        const auto it =
            std::find_if(fx.harmony.chords.begin(), fx.harmony.chords.end(),
                         [&](const ChordEvent& chord) { return chord.start_tick == tick; });
        return it == fx.harmony.chords.end() ? nullptr : &*it;
      };
      const ChordEvent* free_close = chord_at_bar(free_bars - 1);
      ASSERT_NE(free_close, nullptr);
      EXPECT_EQ(free_close->root_pc % 12, 7);
      // The answer follows the solo subject directly, so no related-key
      // approach is written over the subject's bars: they keep the home key.
      for (int bar = free_bars; bar < answer_bar; ++bar) {
        const ChordEvent* chord = chord_at_bar(bar);
        ASSERT_NE(chord, nullptr);
        EXPECT_FALSE(chord->has_secondary_of)
            << formTypeToString(form) << (minor ? " minor" : " major") << " subject bar "
            << bar - free_bars;
        EXPECT_FALSE(chord->root_pc % 12 == 2 && chord->quality == ChordQuality::Major)
            << formTypeToString(form) << (minor ? " minor" : " major") << " subject bar "
            << bar - free_bars << " carries V/V";
      }

      const Tick half_tick = static_cast<Tick>(free_bars - 1) * kBar;
      EXPECT_TRUE(std::any_of(
          fx.harmony.cadences.begin(), fx.harmony.cadences.end(), [&](const CadenceEvent& cadence) {
            return cadence.tick == half_tick && cadence.type == CadenceType::Half;
          }));
      const Tick pivot_tick = static_cast<Tick>(answer_bar) * kBar;
      EXPECT_TRUE(std::any_of(fx.harmony.modulations.begin(), fx.harmony.modulations.end(),
                              [&](const ModulationEvent& modulation) {
                                return modulation.tick == pivot_tick &&
                                       modulation.type == ModulationType::Pivot &&
                                       modulation.to_tonic_pc == 7;
                              }));
      EXPECT_TRUE(std::any_of(fx.harmony.modulations.begin(), fx.harmony.modulations.end(),
                              [&](const ModulationEvent& modulation) {
                                return modulation.tick ==
                                           static_cast<Tick>(answer_bar + 4) * kBar &&
                                       modulation.to_tonic_pc == 0;
                              }));
    }
  }
}

// --- 2. Free section is multi-voice (V0 lead + V2 pedal + V1 punctuation) and
//        the fugue exposition still enters after the boundary ----------------

TEST(FormSectionalTest, FreeSectionCarriesPedalAndPunctuationThenExpositionEntersAfterBoundary) {
  for (FormType form : kForms) {
    for (std::uint16_t bars : kBarLengths) {
      const HarnessFixture fx = buildFixture(form, 42, false, bars);
      const Tick boundary = static_cast<Tick>(freeBarsFor(bars)) * kBar;

      // The free section is now accompanied: at least one V2 pedal note and one
      // V1 punctuation note sound before the fugue boundary (BWV565 / BWV538
      // pedal idiom). The accompaniment layers carry the FigurationCommitted
      // bit (FigurationCarrier dispatch); V0 carries the toccata / fantasia
      // section bit.
      const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
      bool v1_before = false;
      bool v2_before = false;
      for (const auto& note : r.notes) {
        if (note.start_tick < boundary) {
          if (note.voice == 1) {
            v1_before = true;
          } else if (note.voice == 2) {
            v2_before = true;
          }
          // Strict register order V0 >= V1 >= V2 is enforced by the validator's
          // voice_crossing rule (asserted absent below); no extra check here.
        }
      }
      EXPECT_TRUE(v2_before) << formName(form) << " bars " << bars
                             << " has no V2 pedal in the free section";
      EXPECT_TRUE(v1_before) << formName(form) << " bars " << bars
                             << " has no V1 punctuation in the free section";

      // The added layers must not introduce any validation failure, in
      // particular no voice crossing between the new free-section voices.
      EXPECT_TRUE(r.validation.failures.empty())
          << formName(form) << " bars " << bars << " free-section layers fail validation: "
          << (r.validation.failures.empty() ? "" : r.validation.failures.front().rule_id);

      // The exposition opens with V0 subject / V1 answer / V2 re-entry after the
      // boundary, at the proven 4-bar stagger.
      const int free_bars = freeBarsFor(bars);
      bool v0_subject = false;
      bool v1_answer = false;
      bool v2_subject = false;
      for (const auto& span : fx.voice_plan.spans) {
        const int start_bar = static_cast<int>(span.start_tick / kBar);
        if (span.voice == 0 && span.intent == VoiceIntent::SubjectCarrier &&
            start_bar == free_bars) {
          v0_subject = true;
        }
        if (span.voice == 1 && span.intent == VoiceIntent::AnswerCarrier &&
            start_bar == free_bars + 4) {
          v1_answer = true;
        }
        if (span.voice == 2 && span.intent == VoiceIntent::SubjectCarrier &&
            start_bar == free_bars + 8) {
          v2_subject = true;
        }
      }
      EXPECT_TRUE(v0_subject) << formName(form) << " bars " << bars << " missing V0 subject";
      EXPECT_TRUE(v1_answer) << formName(form) << " bars " << bars << " missing V1 answer";
      // V2 re-entry only when the fugue tail carries the full 12-bar exposition.
      if (bars - free_bars >= 12) {
        EXPECT_TRUE(v2_subject) << formName(form) << " bars " << bars << " missing V2 re-entry";
      }
    }
  }
}

// --- 3. Entry transposition relationships (-5 answer, -12 re-entry) ----------

// The tail's devices by length, as the README states them: a bass entry from
// 24 bars, a stretto from 32.
TEST(FormSectionalTest, FugueTailDevicesFollowTheDocumentedLengths) {
  for (FormType form : kForms) {
    for (std::uint16_t bars : {16, 20, 24, 28, 32, 64}) {
      for (bool minor : {false, true}) {
        const HarnessFixture fx = buildFixture(form, 1, minor, bars);
        const int free_bars = freeBarsFor(bars);
        bool bass_entry = false;
        for (const auto& span : fx.voice_plan.spans) {
          bass_entry =
              bass_entry || (span.voice == 2 && span.intent == VoiceIntent::SubjectCarrier &&
                             static_cast<int>(span.start_tick / kBar) == free_bars + 8);
        }
        EXPECT_EQ(bass_entry, bars >= 24) << formName(form) << " bars " << bars;
        EXPECT_EQ(!fx.material.stretto_entries.empty(), bars >= 32)
            << formName(form) << " bars " << bars;
      }
    }
  }
}

TEST(FormSectionalTest, ExpositionEntryTranspositionsAreCorrect) {
  for (FormType form : kForms) {
    for (bool minor : {false, true}) {
      const HarnessFixture fx = buildFixture(form, 42, minor, 64);
      const std::uint8_t slot = detail::subjectIndexFor(SubjectCharacter::Severe, minor, 42);
      const std::array<std::uint8_t, 16>& expected =
          minor ? tables::kSubjectCatalogMinor[slot] : tables::kSubjectCatalogMajor[slot];

      // The V0 subject (first 16 subject notes) is an octave transposition of the
      // catalog slot.
      ASSERT_GE(fx.material.subject.size(), 16u);
      const int v0_off =
          static_cast<int>(fx.material.subject[0].pitch) - static_cast<int>(expected[0]);
      EXPECT_EQ(v0_off % 12, 0) << formName(form) << " V0 subject is not an octave transposition";

      // The V1 answer is the subject - P4 (octave-shifted into the V1 band): each
      // answer note minus its subject note (modulo octaves) is -5 mod 12.
      ASSERT_GE(fx.material.answer.size(), 16u);
      const int answer_total =
          static_cast<int>(fx.material.answer[0].pitch) - static_cast<int>(expected[0]);
      for (int note = 0; note < 16; ++note) {
        const int answer_pitch = static_cast<int>(fx.material.answer[note].pitch);
        const int diff = static_cast<int>(fx.material.answer[note].pitch) -
                         (static_cast<int>(expected[note]) + v0_off);
        EXPECT_EQ(((diff % 12) + 12) % 12, ((-5 % 12) + 12) % 12)
            << formName(form) << " answer note " << note << " not a -P4 transposition";
        EXPECT_EQ(answer_pitch - static_cast<int>(expected[note]), answer_total)
            << formName(form) << " answer note " << note
            << " has a different octave placement than its entry";
        EXPECT_GE(answer_pitch, 53) << formName(form) << " answer entered V2 register";
        EXPECT_LE(answer_pitch, 71) << formName(form) << " answer exceeded V1 register";
      }
    }
  }
}

TEST(FormSectionalTest, MinimumTailKeepsTheCompleteCanonicalAnswer) {
  ASSERT_EQ(freeBarsFor(16), 6);
  for (FormType form : kForms) {
    for (bool minor : {false, true}) {
      // Select one catalog subject that requires a tonal answer and one that
      // does not in each mode. The answer policy depends on the mode-specific
      // catalog row, so a seed known to be dominant-headed in major is not
      // assumed to select the same answer type in minor.
      struct SubjectSelection {
        SubjectCharacter character;
        std::uint32_t seed;
      };
      std::array<SubjectSelection, 2> answer_selections{};
      std::array<bool, 2> found_answer_type{};
      for (SubjectCharacter character : {SubjectCharacter::Severe, SubjectCharacter::Playful}) {
        for (std::uint32_t candidate_seed = 0;
             candidate_seed < 256 && !(found_answer_type[0] && found_answer_type[1]);
             ++candidate_seed) {
          const std::uint8_t candidate_slot =
              detail::subjectIndexFor(character, minor, candidate_seed);
          const auto& candidate_subject = minor ? tables::kSubjectCatalogMinor[candidate_slot]
                                                : tables::kSubjectCatalogMajor[candidate_slot];
          const std::size_t answer_type = shouldUseTonalAnswer(candidate_subject, 0) ? 1u : 0u;
          if (!found_answer_type[answer_type]) {
            answer_selections[answer_type] = {character, candidate_seed};
            found_answer_type[answer_type] = true;
          }
        }
      }
      ASSERT_TRUE(found_answer_type[0]) << (minor ? "minor" : "major");
      ASSERT_TRUE(found_answer_type[1]) << (minor ? "minor" : "major");

      for (std::size_t answer_type = 0; answer_type < 2; ++answer_type) {
        const SubjectCharacter character = answer_selections[answer_type].character;
        const std::uint32_t seed = answer_selections[answer_type].seed;
        const bool expect_tonal = answer_type == 1u;
        const std::uint8_t slot = detail::subjectIndexFor(character, minor, seed);
        const auto& subject_pattern =
            minor ? tables::kSubjectCatalogMinor[slot] : tables::kSubjectCatalogMajor[slot];
        ASSERT_EQ(shouldUseTonalAnswer(subject_pattern, 0), expect_tonal)
            << formName(form) << " seed " << seed << (minor ? " minor" : " major");
        FormDirectorStatus status = FormDirectorStatus::UnknownForm;
        const HarnessFixture fx = buildFixture(form, seed, minor, 16, &status, character);
        ASSERT_EQ(status, FormDirectorStatus::Ok)
            << formName(form) << " seed " << seed << (minor ? " minor" : " major");
        ASSERT_EQ(fx.material.use_tonal_answer, expect_tonal)
            << formName(form) << " seed " << seed << (minor ? " minor" : " major");
        ASSERT_EQ(fx.material.canonical_subject_note_count, 16u);
        ASSERT_EQ(fx.material.imitation_entries.size(), 1u);

        const auto& rhythm = minor ? tables::kSubjectCatalogMinorRhythms[slot]
                                   : tables::kSubjectCatalogMajorRhythms[slot];
        const std::vector<MaterialNote>& answer =
            expect_tonal ? fx.material.tonal_answer : fx.material.answer;
        ASSERT_EQ(fx.material.subject.size(), 16u)
            << formName(form) << " seed " << seed << (minor ? " minor" : " major");
        ASSERT_EQ(answer.size(), 16u)
            << formName(form) << " seed " << seed << (minor ? " minor" : " major");

        const int subject_offset = static_cast<int>(fx.material.subject.front().pitch) -
                                   static_cast<int>(subject_pattern.front());
        EXPECT_EQ(subject_offset % 12, 0) << formName(form) << " seed " << seed;
        const int real_answer_interval = fx.material.imitation_entries.front().interval_semis;
        Tick expected_answer_tick = fx.material.subject.front().start_tick + 4 * kBar;
        for (std::size_t i = 0; i < 16; ++i) {
          EXPECT_EQ(fx.material.subject[i].pitch,
                    static_cast<int>(subject_pattern[i]) + subject_offset)
              << formName(form) << " seed " << seed << " subject note " << i;
          EXPECT_EQ(fx.material.subject[i].duration, rhythm[i]) << "subject note " << i;
          EXPECT_EQ(answer[i].start_tick, expected_answer_tick)
              << formName(form) << " seed " << seed << " answer note " << i;
          EXPECT_EQ(answer[i].duration, rhythm[i])
              << formName(form) << " seed " << seed << " answer note " << i;
          if (!expect_tonal) {
            EXPECT_EQ(answer[i].pitch,
                      static_cast<int>(fx.material.subject[i].pitch) + real_answer_interval)
                << formName(form) << " seed " << seed << " real answer note " << i;
          }
          expected_answer_tick += rhythm[i];
        }
        EXPECT_EQ(expected_answer_tick - (fx.material.subject.front().start_tick + 4 * kBar),
                  4 * kBar)
            << formName(form) << " seed " << seed;

        const ImitationEntry& entry = fx.material.imitation_entries.front();
        EXPECT_EQ(entry.note_count, 16u) << formName(form) << " seed " << seed;
        EXPECT_EQ(entry.follower_fragment,
                  expect_tonal ? MaterialFragment::TonalAnswer : MaterialFragment::Answer)
            << formName(form) << " seed " << seed;

        const ComposeResult result = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
        ASSERT_TRUE(result.validation.failures.empty())
            << formName(form) << " seed " << seed << (minor ? " minor" : " major")
            << " first failure="
            << (result.validation.failures.empty() ? ""
                                                   : result.validation.failures.front().rule_id);
        ASSERT_EQ(result.notes.size(), result.provenance.size());

        std::array<bool, 16> emitted_answer_notes{};
        std::size_t answer_carrier_notes = 0;
        for (std::size_t output_index = 0; output_index < result.notes.size(); ++output_index) {
          const NoteEvent& output_note = result.notes[output_index];
          const NoteProvenance& provenance = result.provenance[output_index];
          if (provenance.voice_intent != VoiceIntent::AnswerCarrier ||
              provenance.source != NoteSource::Material || !provenance.has_authored_note) {
            continue;
          }
          ++answer_carrier_notes;
          const auto found =
              std::find_if(answer.begin(), answer.end(), [&](const MaterialNote& note) {
                return note.start_tick == provenance.authored_start_tick;
              });
          ASSERT_NE(found, answer.end())
              << "unexpected authored answer onset " << provenance.authored_start_tick;
          const std::size_t answer_index = static_cast<std::size_t>(found - answer.begin());
          EXPECT_FALSE(emitted_answer_notes[answer_index])
              << "duplicate answer note " << answer_index;
          emitted_answer_notes[answer_index] = true;
          EXPECT_EQ(provenance.authored_duration, answer[answer_index].duration)
              << "answer provenance duration " << answer_index;
          EXPECT_EQ(provenance.authored_pitch, answer[answer_index].pitch)
              << "answer provenance pitch " << answer_index;
          EXPECT_EQ(output_note.voice, 1u);
          EXPECT_EQ(output_note.start_tick, answer[answer_index].start_tick);
          EXPECT_EQ(output_note.duration, answer[answer_index].duration);
          EXPECT_EQ(output_note.pitch, answer[answer_index].pitch);
        }
        EXPECT_EQ(answer_carrier_notes, 16u) << formName(form) << " seed " << seed;
        EXPECT_TRUE(std::all_of(emitted_answer_notes.begin(), emitted_answer_notes.end(),
                                [](bool emitted) { return emitted; }))
            << formName(form) << " seed " << seed << " did not emit all answer notes";

        const Tick cadence_start = static_cast<Tick>(14) * kBar;
        EXPECT_EQ(expected_answer_tick, cadence_start) << formName(form) << " seed " << seed;
        const auto answer_span = std::find_if(
            fx.voice_plan.spans.begin(), fx.voice_plan.spans.end(), [](const Span& span) {
              return span.voice == 1 && span.intent == VoiceIntent::AnswerCarrier;
            });
        ASSERT_NE(answer_span, fx.voice_plan.spans.end());
        EXPECT_EQ(answer_span->start_tick, static_cast<Tick>(10) * kBar);
        EXPECT_EQ(answer_span->end_tick, cadence_start);
        const bool has_one_bar_free_excursion = std::any_of(
            fx.harmony.modulations.begin(), fx.harmony.modulations.end(), [](const auto& event) {
              return event.tick == 4 * kBar && event.type == ModulationType::Phrase &&
                     event.to_tonic_pc == 7;
            });
        EXPECT_FALSE(has_one_bar_free_excursion) << formName(form) << " seed " << seed;
        const bool fullAnswerPivot = std::any_of(
            fx.harmony.modulations.begin(), fx.harmony.modulations.end(), [](const auto& event) {
              return event.tick == 10 * kBar && event.type == ModulationType::Pivot &&
                     event.to_tonic_pc == 7;
            });
        EXPECT_TRUE(fullAnswerPivot) << formName(form) << " seed " << seed;
        const bool returnAfterAnswer = std::any_of(
            fx.harmony.modulations.begin(), fx.harmony.modulations.end(), [](const auto& event) {
              return event.tick == 14 * kBar && event.type == ModulationType::Phrase &&
                     event.to_tonic_pc == 0;
            });
        EXPECT_TRUE(returnAfterAnswer) << formName(form) << " seed " << seed;
        const bool cadence_starts_after_answer = std::any_of(
            fx.voice_plan.spans.begin(), fx.voice_plan.spans.end(), [&](const Span& span) {
              return span.intent == VoiceIntent::CodaCarrier && span.start_tick == cadence_start;
            });
        EXPECT_TRUE(cadence_starts_after_answer) << formName(form) << " seed " << seed;

        Tick piece_end = 0;
        for (const NoteEvent& note : result.notes)
          piece_end = std::max(piece_end, note.start_tick + note.duration);
        EXPECT_EQ(piece_end, static_cast<Tick>(16) * kBar) << formName(form) << " seed " << seed;
      }
    }
  }
}

TEST(FormSectionalTest, LastAnswerRhythmMismatchFailsAtTheTail) {
  for (FormType form : kForms) {
    for (bool minor : {false, true}) {
      HarnessFixture fx = buildFixture(form, 42, minor, 16);
      ASSERT_FALSE(fx.material.use_tonal_answer);
      ASSERT_EQ(fx.material.imitation_entries.size(), 1u);
      ASSERT_EQ(fx.material.answer.size(), 16u);
      ASSERT_EQ(fx.material.imitation_entries.front().note_count, 16u);

      const ComposeResult valid = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
      ASSERT_TRUE(valid.validation.failures.empty());
      ++fx.material.answer.back().duration;
      EXPECT_EQ(fx.material.answer.size(), 16u);

      const ComposeResult malformed = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
      EXPECT_TRUE(hasRule(malformed.validation, "imitation_entry_match"))
          << formName(form) << (minor ? " minor" : " major");
    }
  }
}

TEST(FormSectionalTest, MinimumAndEstablishedSplitsKeepTheirFreeSectionLengths) {
  const std::array<std::pair<std::uint16_t, int>, 5> cases = {
      std::pair<std::uint16_t, int>{16, 6}, {20, 8}, {32, 12}, {64, 24}, {128, 48}};
  for (FormType form : kForms) {
    for (const auto& [bars, free_bars] : cases) {
      const HarnessFixture fx = buildFixture(form, 42, false, bars);
      ASSERT_EQ(fx.registration_step_ticks.size(), 1u) << formName(form) << " bars " << bars;
      EXPECT_EQ(fx.registration_step_ticks.front(), static_cast<Tick>(free_bars) * kBar)
          << formName(form) << " bars " << bars;
    }
  }
}

// --- 4. Subject first 16 quarters == selected catalog slot ------------------

TEST(FormSectionalTest, SubjectMelodyMatchesCatalogSlot) {
  for (FormType form : kForms) {
    for (std::uint32_t seed : kSeeds) {
      for (bool minor : {false, true}) {
        const HarnessFixture fx = buildFixture(form, seed, minor, 32);
        const std::uint8_t slot = detail::subjectIndexFor(SubjectCharacter::Severe, minor, seed);
        const std::array<std::uint8_t, 16>& expected =
            minor ? tables::kSubjectCatalogMinor[slot] : tables::kSubjectCatalogMajor[slot];

        ASSERT_GE(fx.material.subject.size(), 16u);
        const int offset =
            static_cast<int>(fx.material.subject[0].pitch) - static_cast<int>(expected[0]);
        EXPECT_EQ(offset % 12, 0) << formName(form) << " subject not an octave transposition";
        for (int note = 0; note < 16; ++note) {
          EXPECT_EQ(static_cast<int>(fx.material.subject[note].pitch),
                    static_cast<int>(expected[note]) + offset)
              << formName(form) << " seed " << seed << " subject note " << note;
        }
      }
    }
  }
}

TEST(FormSectionalTest, SubjectRhythmProfileIsAppliedInFugueTail) {
  for (FormType form : kForms) {
    const HarnessFixture fx = buildFixture(form, 42, false, 64);
    const std::uint8_t slot = detail::subjectIndexFor(SubjectCharacter::Severe, false, 42);
    const auto& expected = tables::kSubjectCatalogMajorRhythms[slot];

    ASSERT_GE(fx.material.subject.size(), expected.size());
    Tick cursor = fx.material.subject.front().start_tick;
    const Tick subject_start = cursor;
    bool has_non_quarter = false;
    for (std::size_t i = 0; i < expected.size(); ++i) {
      EXPECT_EQ(fx.material.subject[i].start_tick, cursor) << formName(form) << " index " << i;
      EXPECT_EQ(fx.material.subject[i].duration, expected[i]) << formName(form) << " index " << i;
      has_non_quarter = has_non_quarter || expected[i] != kTicksPerBeat;
      cursor += expected[i];
    }
    EXPECT_TRUE(has_non_quarter) << formName(form);
    EXPECT_EQ(cursor - subject_start, 4 * kTicksPerBar) << formName(form);
  }
}

TEST(FormSectionalTest, DominantHeadSubjectUsesTonalAnswerInRealization) {
  for (FormType form : kForms) {
    const HarnessFixture fx = buildFixture(form, 5, false, 64);
    EXPECT_TRUE(fx.material.use_tonal_answer) << formName(form);
    ASSERT_FALSE(fx.material.tonal_answer.empty()) << formName(form);

    const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
    bool tonal_answer_bit = false;
    for (const auto& prov : r.provenance) {
      if (prov.voice_intent == VoiceIntent::AnswerCarrier &&
          (prov.satisfied_rules & ruleBitMask(RuleBit::TonalAnswerMapped)) != 0u) {
        tonal_answer_bit = true;
        break;
      }
    }
    EXPECT_TRUE(tonal_answer_bit) << formName(form);
    ASSERT_FALSE(fx.material.imitation_entries.empty()) << formName(form);
    const ImitationEntry& entry = fx.material.imitation_entries.front();
    EXPECT_EQ(entry.follower_fragment, MaterialFragment::TonalAnswer) << formName(form);
    EXPECT_EQ(entry.interval_semis, static_cast<int>(fx.material.tonal_answer.front().pitch) -
                                        static_cast<int>(fx.material.subject.front().pitch))
        << formName(form);
  }
}

// The fugue tail keeps all three voices present in every development bar while
// allowing V2 to breathe during each bar's second half. Long fills previously
// rested V1 entirely, thinning the second half of the piece to two voices
// between the exposition and the stretto.
// Allowed thin bars in the second half: the stretto leader bar (the follower
// enters at a 1-bar delay by design) plus one boundary bar of slack.
TEST(FormSectionalTest, FugueTailDevelopmentKeepsThreeVoiceTexture) {
  for (FormType form : kForms) {
    for (std::uint32_t seed : {1u, 9u, 17u}) {
      const std::uint16_t bars = 64;
      const HarnessFixture fx = buildFixture(form, seed, false, bars);
      const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);

      std::array<std::set<int>, 64> sounding{};
      for (const auto& note : r.notes) {
        const int first = static_cast<int>(note.start_tick / kBar);
        const int last = static_cast<int>((note.start_tick + note.duration - 1) / kBar);
        for (int bar = first; bar <= std::min(last, static_cast<int>(bars) - 1); ++bar) {
          sounding[static_cast<std::size_t>(bar)].insert(static_cast<int>(note.voice));
        }
      }
      int thin_bars = 0;
      for (int bar = bars / 2; bar < bars; ++bar) {
        if (sounding[static_cast<std::size_t>(bar)].size() < 3u) {
          ++thin_bars;
        }
      }
      EXPECT_LE(thin_bars, 2) << formName(form) << " seed " << seed
                              << " second half rests a voice for " << thin_bars << " bars";
    }
  }
}

TEST(FormSectionalTest, FugueTailDevelopmentAlternatesGrainOverPulsedBass) {
  const FormType form = FormType::ToccataAndFugue;
  for (std::uint32_t seed : {1u, 4u}) {
    const std::uint16_t bars = 64;
    const HarnessFixture fx = buildFixture(form, seed, false, bars);
    const int free_bars = freeBarsFor(bars);
    const int cadence_start = static_cast<int>(bars) - 2;
    bool saw_eighth_bar = false;
    bool saw_sixteenth_bar = false;
    bool saw_pulsed_bass = false;
    // The bass carries no accompaniment before its own third entry: the
    // exposition accumulates one voice per entry window.
    bool saw_bass_before_its_entry = false;

    for (const FigurationSection& section : fx.material.figuration_sections) {
      const int first_bar = static_cast<int>(section.start_tick / kBar);
      const int last_bar = static_cast<int>(section.end_tick / kBar) - 1;
      if (section.voice == 2 && first_bar >= free_bars && first_bar < free_bars + 8) {
        saw_bass_before_its_entry = true;
      }
      if (first_bar < free_bars + 12 || last_bar >= cadence_start) {
        continue;
      }
      if (section.voice == 1 && !section.is_pedal_prep) {
        for (int bar = first_bar; bar <= last_bar; ++bar) {
          bool has_sixteenth = false;
          for (const MaterialNote& note : section.notes) {
            if (static_cast<int>(note.start_tick / kBar) != bar) {
              continue;
            }
            has_sixteenth = has_sixteenth || note.duration == kTicksPerBeat / 4;
          }
          if ((bar - first_bar) % 2 == 0) {
            EXPECT_FALSE(has_sixteenth) << formName(form) << " seed " << seed << " bar " << bar;
            saw_eighth_bar = true;
          } else {
            EXPECT_TRUE(has_sixteenth) << formName(form) << " seed " << seed << " bar " << bar;
            saw_sixteenth_bar = true;
          }
        }
      }
      if (section.voice == 2 && section.is_pedal_prep) {
        ASSERT_EQ(section.notes.size(), static_cast<std::size_t>(last_bar - first_bar + 1));
        for (const MaterialNote& note : section.notes) {
          EXPECT_EQ(note.start_tick % kBar, 0u);
          EXPECT_EQ(note.duration, 2 * kTicksPerBeat);
        }
        saw_pulsed_bass = true;
      }
    }

    EXPECT_TRUE(saw_eighth_bar) << formName(form) << " seed " << seed;
    EXPECT_TRUE(saw_sixteenth_bar) << formName(form) << " seed " << seed;
    EXPECT_TRUE(saw_pulsed_bass) << formName(form) << " seed " << seed;
    EXPECT_FALSE(saw_bass_before_its_entry) << formName(form) << " seed " << seed;
  }
}

TEST(FormSectionalTest, FantasiaFugueTailKeepsContinuousDevelopmentSupport) {
  const HarnessFixture fx = buildFixture(FormType::FantasiaAndFugue, 1, false, 64);
  const int free_bars = freeBarsFor(64);
  const int cadence_start = 62;
  bool saw_development_support = false;
  for (const FigurationSection& section : fx.material.figuration_sections) {
    const int first_bar = static_cast<int>(section.start_tick / kBar);
    const int last_bar = static_cast<int>(section.end_tick / kBar) - 1;
    if (section.voice != 2 || !section.is_pedal_prep || first_bar < free_bars + 12 ||
        last_bar >= cadence_start) {
      continue;
    }
    for (const MaterialNote& note : section.notes) {
      EXPECT_GE(note.duration, kTicksPerBar);
    }
    saw_development_support = true;
  }
  EXPECT_TRUE(saw_development_support);
}

TEST(FormSectionalTest, CountersubjectAccompaniesAnswerAndThirdEntry) {
  for (FormType form : kForms) {
    const HarnessFixture fx = buildFixture(form, 42, false, 64);
    ASSERT_FALSE(fx.material.countersubject.empty()) << formName(form);

    bool answer_cs_span = false;
    bool third_entry_cs_span = false;
    for (const auto& span : fx.voice_plan.spans) {
      const int start_bar = static_cast<int>(span.start_tick / kTicksPerBar);
      if (span.intent == VoiceIntent::CountersubjectCarrier && span.voice == 0 && start_bar >= 4) {
        answer_cs_span = true;
      }
      if (span.intent == VoiceIntent::CountersubjectCarrier && span.voice == 1 && start_bar >= 8) {
        third_entry_cs_span = true;
      }
    }
    EXPECT_TRUE(answer_cs_span) << formName(form);
    EXPECT_TRUE(third_entry_cs_span) << formName(form);

    const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
    bool countersubject_bit = false;
    for (const auto& prov : r.provenance) {
      if (prov.voice_intent == VoiceIntent::CountersubjectCarrier &&
          (prov.satisfied_rules & ruleBitMask(RuleBit::CountersubjectActive)) != 0u) {
        countersubject_bit = true;
        break;
      }
    }
    EXPECT_TRUE(countersubject_bit) << formName(form);
    ASSERT_FALSE(r.validation.texture_metrics.empty()) << formName(form);
    EXPECT_EQ(r.validation.texture_metrics[0].max_active_voices, 3) << formName(form);
  }
}

// While the answer sounds its raised seventh, no countersubject tone is the lowered one.
TEST(FormSectionalTest, CountersubjectKeepsTheAnswersRaisedSeventh) {
  for (FormType form : kForms) {
    int checked = 0;
    for (std::uint16_t bars : {std::uint16_t{32}, std::uint16_t{64}}) {
      for (std::uint32_t seed = 4; seed <= 7; ++seed) {
        const HarnessFixture fx =
            buildFixture(form, seed, true, bars, nullptr, SubjectCharacter::Playful);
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
                << formName(form) << " seed " << seed << " tick " << note.start_tick;
          }
        }
      }
    }
    EXPECT_GT(checked, 0) << formName(form);
  }
}

// No statement sounds in the free section, so over a minor chord of its key area the
// accompaniment keeps the lowered sixth and seventh.
TEST(FormSectionalTest, FreeSectionKeyAreaKeepsTheLoweredDegreesOverMinorChords) {
  for (FormType form : kForms) {
    int checked = 0;
    for (std::uint32_t seed = 4; seed <= 7; ++seed) {
      const HarnessFixture fx =
          buildFixture(form, seed, true, 64, nullptr, SubjectCharacter::Playful);
      const Tick fugue_start = static_cast<Tick>(freeBarsFor(64)) * kBar;
      for (const FigurationSection& section : fx.material.figuration_sections) {
        for (const MaterialNote& note : section.notes) {
          const KeyContext key = localKeyAt(fx.harmony, note.start_tick);
          const ChordEvent* chord = rule_helpers::chordAt(fx.harmony, note.start_tick);
          if (note.start_tick >= fugue_start || key.tonic_pc == fx.harmony.tonic_pc ||
              chord == nullptr || chord->quality != ChordQuality::Minor)
            continue;
          ++checked;
          const int offset = (note.pitch + 12 - key.tonic_pc) % 12;
          EXPECT_TRUE(offset != 9 && offset != 11)
              << formName(form) << " seed " << seed << " tick " << note.start_tick;
        }
      }
    }
    EXPECT_GT(checked, 0) << formName(form);
  }
}

// --- 5. Stretto present when fugue_bars >= 12 --------------------------------

TEST(FormSectionalTest, StrettoPresentWhenFugueIsLongEnough) {
  for (FormType form : kForms) {
    for (std::uint16_t bars : kBarLengths) {
      const HarnessFixture fx = buildFixture(form, 42, false, bars);
      const int fugue_bars = bars - freeBarsFor(bars);
      if (fugue_bars >= 12) {
        ASSERT_FALSE(fx.material.stretto_entries.empty())
            << formName(form) << " bars " << bars << " (fugue " << fugue_bars << ") has no stretto";
        const StrettoDecl& stretto = fx.material.stretto_entries.front();
        // Follower enters strictly inside the leader window. The delay is one or
        // two bars: the builder reads its canon configurations and refuses one
        // that sounds a true parallel between the two theme statements, so the
        // wider delay is taken wherever the dense canon is the faulting one. A
        // one-bar bound here would pin the configuration the builder used to
        // take unconditionally rather than the overlap the form requires.
        EXPECT_GT(stretto.follower_entry_tick, stretto.leader_entry_tick);
        EXPECT_LT(stretto.follower_entry_tick,
                  stretto.leader_entry_tick + stretto.leader_length_ticks);
        EXPECT_LE(stretto.follower_entry_tick - stretto.leader_entry_tick, 2 * kBar);

        bool has_stretto_span = false;
        for (const auto& span : fx.voice_plan.spans) {
          if (span.intent == VoiceIntent::StrettoCarrier) {
            has_stretto_span = true;
          }
        }
        EXPECT_TRUE(has_stretto_span) << formName(form) << " bars " << bars << " no StrettoCarrier";
      }
    }
  }
}

// --- 6. Final chord / coda lands on the tonic; Picardy when minor + even -----

TEST(FormSectionalTest, FinalCadenceLandsOnTonic) {
  for (FormType form : kForms) {
    for (std::uint32_t seed : kSeeds) {
      for (bool minor : {false, true}) {
        const std::uint16_t bars = 32;
        const HarnessFixture fx = buildFixture(form, seed, minor, bars);

        // The coda ends on the tonic pitch class.
        ASSERT_FALSE(fx.material.coda_extensions.empty());
        const CodaDecl& coda = fx.material.coda_extensions.front();
        ASSERT_FALSE(coda.notes.empty());
        EXPECT_EQ(coda.notes.back().pitch % 12, 0)
            << formName(form) << " seed " << seed << " coda does not end on tonic";

        // The final ChordEvent (last in tick order) is the tonic (root pc 0).
        ASSERT_FALSE(fx.harmony.chords.empty());
        Tick last_tick = 0;
        const ChordEvent* last_chord = nullptr;
        for (const auto& chord : fx.harmony.chords) {
          if (chord.start_tick >= last_tick) {
            last_tick = chord.start_tick;
            last_chord = &chord;
          }
        }
        ASSERT_NE(last_chord, nullptr);
        EXPECT_EQ(last_chord->root_pc % 12, 0)
            << formName(form) << " seed " << seed << " final chord is not the tonic";
        const bool picardy = minor && detail::usePicardy(seed);
        EXPECT_EQ(last_chord->is_picardy, picardy);
        EXPECT_EQ(last_chord->quality,
                  (minor && !picardy) ? ChordQuality::Minor : ChordQuality::Major);

        // A perfect cadence, or its Picardy form, is annotated at the last bar
        // downbeat.
        const CadenceType final_type = picardy ? CadenceType::PicardyThird : CadenceType::Perfect;
        bool has_final_cadence = false;
        const Tick last_bar_tick = static_cast<Tick>(bars - 1) * kBar;
        for (const auto& cadence : fx.harmony.cadences) {
          if (cadence.tick == last_bar_tick && cadence.type == final_type) {
            has_final_cadence = true;
          }
        }
        EXPECT_TRUE(has_final_cadence) << formName(form) << " missing final perfect cadence";

        // Picardy: the major third (E, pc 4) appears in the close when minor +
        // even seed; the V1 inner voice holds the closing third (the V0
        // landing holds only the tonic), so the scan covers the figuration
        // sections.
        if (picardy) {
          bool saw_major_third = false;
          for (const auto& section : fx.material.figuration_sections) {
            for (const auto& note : section.notes) {
              if (note.start_tick >= last_bar_tick && note.pitch % 12 == 4) {
                saw_major_third = true;
              }
            }
          }
          EXPECT_TRUE(saw_major_third)
              << formName(form) << " seed " << seed << " minor: Picardy third absent";
        }
      }
    }
  }
}

// --- 7. Toccata: Material archetype == seed % 4 -----------------------------

// Every V1 punctuation strike in the free section is paired as the validator pairs it: each
// voice's tone sounding just before the onset, so a strike after a rest pairs with nothing. No
// strike forms a true parallel against that motion, over every seed's style rotation.
TEST(FormSectionalTest, FreeSectionPunctuationArrivesWithoutParallelPerfects) {
  for (FormType form : kForms) {
    for (bool minor : {false, true}) {
      for (std::uint16_t bars : kBarLengths) {
        for (std::uint32_t seed = 1; seed <= 8; ++seed) {
          const HarnessFixture fx = buildFixture(form, seed, minor, bars);
          const ComposeResult result = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
          const Tick boundary = static_cast<Tick>(freeBarsFor(bars)) * kBar;
          const auto sounding = [&](VoiceId voice, Tick tick) {
            int pitch = -1;
            Tick latest = 0;
            for (const NoteEvent& note : result.notes) {
              if (note.voice == voice && note.start_tick <= tick &&
                  tick < note.start_tick + note.duration &&
                  (pitch < 0 || note.start_tick >= latest)) {
                latest = note.start_tick;
                pitch = note.pitch;
              }
            }
            return pitch;
          };
          std::vector<Tick> strikes;
          for (const FigurationSection& section : fx.material.figuration_sections) {
            for (const MaterialNote& note : section.notes) {
              if (section.voice == 1 && note.start_tick > 0 && note.start_tick < boundary)
                strikes.push_back(note.start_tick);
            }
          }
          ASSERT_FALSE(strikes.empty()) << formName(form) << " bars " << bars << " seed " << seed;
          for (const Tick onset : strikes) {
            const int line_prev = sounding(1, onset - 1);
            const int curr = sounding(1, onset);
            for (VoiceId other : {VoiceId{0}, VoiceId{2}}) {
              const int other_prev = sounding(other, onset - 1);
              const int other_curr = sounding(other, onset);
              EXPECT_FALSE(line_prev >= 0 && other_prev >= 0 && other_curr >= 0 &&
                           formsStrictPerfectParallel(line_prev, curr, other_prev, other_curr))
                  << formName(form) << " minor " << minor << " bars " << bars << " seed " << seed
                  << " tick " << onset << " against V" << static_cast<int>(other);
            }
          }
        }
      }
    }
  }
}

namespace {

// The free-section V1 band.
constexpr int kFreeV1Lo = 56;
constexpr int kFreeV1Hi = 71;

int soundingIn(const ComposeResult& result, VoiceId voice, Tick tick) {
  int pitch = -1;
  Tick latest = 0;
  for (const NoteEvent& note : result.notes) {
    if (note.voice == voice && note.start_tick <= tick && tick < note.start_tick + note.duration &&
        (pitch < 0 || note.start_tick >= latest)) {
      latest = note.start_tick;
      pitch = note.pitch;
    }
  }
  return pitch;
}

struct LastTone {
  int pitch = -1;
  Tick end = 0;
  Tick start = 0;
};

// The latest tone `voice` struck before `tick`, however long it has rested since.
LastTone lastToneBefore(const ComposeResult& result, VoiceId voice, Tick tick) {
  LastTone last;
  Tick latest = 0;
  for (const NoteEvent& note : result.notes) {
    if (note.voice == voice && note.start_tick < tick &&
        (last.pitch < 0 || note.start_tick >= latest)) {
      latest = note.start_tick;
      last = {static_cast<int>(note.pitch), note.start_tick + note.duration, note.start_tick};
    }
  }
  return last;
}

// The free section's top voice sounding at `tick` (toccata or fantasia material), -1 if silent.
int topVoiceAt(const HarnessFixture& fx, Tick tick) {
  int pitch = -1;
  Tick latest = 0;
  const auto consider = [&](VoiceId voice, const std::vector<MaterialNote>& notes) {
    if (voice != 0)
      return;
    for (const MaterialNote& note : notes) {
      if (note.start_tick <= tick && tick < note.start_tick + note.duration &&
          (pitch < 0 || note.start_tick >= latest)) {
        latest = note.start_tick;
        pitch = note.pitch;
      }
    }
  };
  for (const ToccataSection& section : fx.material.toccata_sections)
    consider(section.voice, section.notes);
  for (const FantasiaSection& section : fx.material.fantasia_sections)
    consider(section.voice, section.notes);
  return pitch;
}

// Chord tones of the V1 band inside the window the top voice and the pedal leave at `onset`.
std::vector<int> strikeWindow(const ComposeResult& result, const HarmonicPlan& plan, Tick onset) {
  std::vector<int> tones;
  const ChordEvent* chord = rule_helpers::chordAt(plan, onset);
  if (chord == nullptr)
    return tones;
  const bool minor_third =
      chord->quality == ChordQuality::Minor || chord->quality == ChordQuality::Minor7;
  const int third = minor_third ? 3 : 4;
  const int top = soundingIn(result, 0, onset);
  const int bottom = soundingIn(result, 2, onset);
  int lo = bottom < 0 ? kFreeV1Lo : std::max(kFreeV1Lo, bottom);
  int hi = top < 0 ? kFreeV1Hi : std::min(kFreeV1Hi, top);
  if (lo > hi) {  // the selector falls back to the band when the window is empty.
    lo = kFreeV1Lo;
    hi = kFreeV1Hi;
  }
  for (int pitch = lo; pitch <= hi; ++pitch) {
    const int interval = ((pitch - chord->root_pc) % 12 + 12) % 12;
    if (interval == 0 || interval == third || interval == 7)
      tones.push_back(pitch);
  }
  return tones;
}

// Line rank of `pitch` struck at `onset` after `last_tone`, against the top voice and the pedal.
int composedLineRank(const ComposeResult& result, const HarmonicPlan& plan, int last_tone,
                     Tick onset, int pitch) {
  std::vector<ConcurrentMotion> motions;
  for (VoiceId voice : {VoiceId{0}, VoiceId{2}}) {
    const int curr = soundingIn(result, voice, onset);
    if (curr >= 0)
      motions.push_back(ConcurrentMotion{voice, soundingIn(result, voice, onset - 1), curr});
  }
  const std::vector<int> ranks =
      lineRankFromLastTone(last_tone, onset, kFreeV1Lo, kFreeV1Hi, motions, plan);
  return ranks.empty() ? 0 : ranks[static_cast<std::size_t>(pitch - kFreeV1Lo)];
}

}  // namespace

// The punctuation line is heard across its rests, so a step between consecutive free-section V1
// strikes forms an augmented second or a tritone in the local key only when every chord tone the
// voices around the strike leave in the V1 band is one from the previous strike.
TEST(FormSectionalTest, FreeSectionPunctuationStepsAvoidAugmentedIntervals) {
  for (FormType form : kForms) {
    for (bool minor : {false, true}) {
      for (std::uint16_t bars : std::array<std::uint16_t, 4>{32, 64, 96, 128}) {
        for (std::uint32_t seed = 1; seed <= 16; ++seed) {
          const HarnessFixture fx = buildFixture(form, seed, minor, bars);
          const ComposeResult result = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
          const Tick boundary = static_cast<Tick>(freeBarsFor(bars)) * kBar;
          const auto forced = [&](int from, Tick onset) {
            const std::vector<int> window = strikeWindow(result, fx.harmony, onset);
            return std::all_of(window.begin(), window.end(), [&](int pitch) {
              return isAugmentedStep(from, pitch, fx.harmony, onset);
            });
          };
          for (const FigurationSection& section : fx.material.figuration_sections) {
            if (section.voice != 1)
              continue;
            for (std::size_t idx = 1; idx < section.notes.size(); ++idx) {
              const MaterialNote& from = section.notes[idx - 1];
              const MaterialNote& to = section.notes[idx];
              if (to.start_tick >= boundary)
                break;
              EXPECT_FALSE(isAugmentedStep(from.pitch, to.pitch, fx.harmony, to.start_tick) &&
                           !forced(from.pitch, to.start_tick))
                  << formName(form) << " minor " << minor << " bars " << bars << " seed " << seed
                  << " step " << static_cast<int>(from.pitch) << " to "
                  << static_cast<int>(to.pitch) << " tick " << to.start_tick;
            }
          }
        }
      }
    }
  }
}

// A strike is weighed by the strike after it. In this toccata the bar 27 head over C minor takes
// G 67 rather than E-flat 63, so the bar 28 head over D need not take D 62 an octave under the
// top voice's own step 75 to 74, nor F-sharp 66 an augmented second above E-flat.
TEST(FormSectionalTest, FreeSectionPunctuationDepartsTowardACleanNextStrike) {
  const HarnessFixture fx = buildFixture(FormType::ToccataAndFugue, 15, true, 128);
  const ComposeResult result = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
  constexpr Tick kHead = 26 * kBar;
  constexpr Tick kNext = 27 * kBar;
  EXPECT_EQ(soundingIn(result, 1, kHead), 67);
  const int next = soundingIn(result, 1, kNext);
  EXPECT_EQ(composedLineRank(result, fx.harmony, 67, kNext, next), 0) << "next strike " << next;
}

// Where no pair of strikes is clean: in this fantasia every chord tone the voices leave the bar 15
// head either carries a line fault there or leaves the bar 16 head only tones that carry one.
TEST(FormSectionalTest, FreeSectionPunctuationForcedPairHasNoCleanDeparture) {
  constexpr Tick kHead = 14 * kBar;
  constexpr Tick kNext = 15 * kBar;
  for (std::uint16_t bars : std::array<std::uint16_t, 3>{64, 96, 128}) {
    const HarnessFixture fx =
        buildFixture(FormType::FantasiaAndFugue, 10, true, bars, nullptr, SubjectCharacter::Noble);
    const ComposeResult result = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
    int last_tone = -1;
    for (const FigurationSection& section : fx.material.figuration_sections) {
      for (const MaterialNote& note : section.notes) {
        if (section.voice == 1 && note.start_tick < kHead)
          last_tone = note.pitch;
      }
    }
    ASSERT_GE(last_tone, 0) << "bars " << bars;
    const std::vector<int> heads = strikeWindow(result, fx.harmony, kHead);
    ASSERT_FALSE(heads.empty()) << "bars " << bars;
    for (int head : heads) {
      const bool clean_here = composedLineRank(result, fx.harmony, last_tone, kHead, head) == 0;
      const std::vector<int> nexts = strikeWindow(result, fx.harmony, kNext);
      const bool clean_next = std::any_of(nexts.begin(), nexts.end(), [&](int next) {
        return composedLineRank(result, fx.harmony, head, kNext, next) == 0;
      });
      EXPECT_FALSE(clean_here && clean_next) << "bars " << bars << " head " << head;
    }
  }
}

// A rest shorter than two bars does not hide a voice's last tone: a V1 strike reaches a hidden or
// parallel perfect against a voice that rested into it only when no cleaner chord tone is
// consonant with both others.
TEST(FormSectionalTest, FreeSectionPunctuationHearsVoicesAcrossShortRests) {
  int rested = 0;
  for (FormType form : kForms) {
    for (bool minor : {false, true}) {
      for (std::uint16_t bars : std::array<std::uint16_t, 4>{32, 64, 96, 128}) {
        for (std::uint32_t seed = 1; seed <= 16; ++seed) {
          const HarnessFixture fx = buildFixture(form, seed, minor, bars);
          const ComposeResult result = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
          const Tick boundary = static_cast<Tick>(freeBarsFor(bars)) * kBar;
          for (const FigurationSection& section : fx.material.figuration_sections) {
            if (section.voice != 1)
              continue;
            for (const MaterialNote& strike : section.notes) {
              const Tick onset = strike.start_tick;
              if (onset >= boundary)
                break;
              const LastTone own = lastToneBefore(result, 1, onset);
              std::vector<ConcurrentMotion> heard;
              std::vector<int> around;
              for (VoiceId voice : {VoiceId{0}, VoiceId{2}}) {
                const int curr = soundingIn(result, voice, onset);
                if (curr >= 0)
                  around.push_back(curr);
                const LastTone last = lastToneBefore(result, voice, onset);
                if (curr >= 0 && last.pitch >= 0 && last.end < onset && onset - last.end < 2 * kBar)
                  heard.push_back(ConcurrentMotion{voice, last.pitch, curr});
              }
              if (own.pitch < 0 || heard.empty())
                continue;
              ++rested;
              const int rank = worstPerfectMotionRank(own.pitch, strike.pitch, heard);
              if (rank != kMotionRankHidden && rank != kMotionRankParallel)
                continue;
              for (int tone : strikeWindow(result, fx.harmony, onset)) {
                const bool agrees = std::all_of(around.begin(), around.end(), [&](int other) {
                  return rule_helpers::isConsonantAboveBass(
                      static_cast<std::uint8_t>(std::max(tone, other)),
                      static_cast<std::uint8_t>(std::min(tone, other)));
                });
                EXPECT_FALSE(agrees &&
                             composedLineRank(result, fx.harmony, own.pitch, onset, tone) == 0 &&
                             worstPerfectMotionRank(own.pitch, tone, heard) == kMotionRankClean)
                    << formName(form) << " minor " << minor << " bars " << bars << " seed " << seed
                    << " tick " << onset << " took " << static_cast<int>(strike.pitch) << " over "
                    << tone;
              }
            }
          }
        }
      }
    }
  }
  EXPECT_GT(rested, 0);
}

namespace {

// The free section's top voice as its sections declare it, in order.
template <typename Section>
void appendTopVoice(const std::vector<Section>& sections, std::vector<MaterialNote>& line) {
  for (const Section& section : sections) {
    if (section.voice == 0)
      line.insert(line.end(), section.notes.begin(), section.notes.end());
  }
}

// Runs `check(fx, result, free_end, where)` on both forms at every length and seed of the sweep.
template <typename Check>
void sweepFreeSections(const std::vector<bool>& modes, const Check& check) {
  for (FormType form : kForms) {
    for (const bool minor : modes) {
      for (std::uint16_t bars : std::array<std::uint16_t, 4>{32, 64, 96, 128}) {
        for (std::uint32_t seed = 1; seed <= 16; ++seed) {
          const HarnessFixture fx = buildFixture(form, seed, minor, bars);
          const ComposeResult result = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
          const std::string where = std::string(formName(form)) + (minor ? " minor" : " major") +
                                    " bars " + std::to_string(bars) + " seed " +
                                    std::to_string(seed);
          check(fx, result, static_cast<Tick>(freeBarsFor(bars)) * kBar, where);
        }
      }
    }
  }
}

}  // namespace

// A run that continues over a bar line leads with the inflection the next bar's chord gives its
// last letter, so no lower voice answers it with the other one. A tone that would step by an
// augmented interval there keeps its own bar's spelling, and so does the leading tone into the
// chord's root where that inflection is the chord's declared seventh: it belongs to the chord that
// leads there, and no lower voice sounds the seventh in the bar.
TEST(FormSectionalTest, FreeSectionBarTailsSpellTheNextChord) {
  int led_tails = 0;
  sweepFreeSections({true}, [&](const HarnessFixture& fx, const ComposeResult& result, Tick,
                                const std::string& where) {
    std::vector<MaterialNote> line;
    appendTopVoice(fx.material.toccata_sections, line);
    appendTopVoice(fx.material.fantasia_sections, line);
    for (std::size_t idx = 1; idx + 1 < line.size(); ++idx) {
      const MaterialNote& tail = line[idx];
      const Tick head = line[idx + 1].start_tick;
      if (head % kBar != 0 || tail.start_tick + tail.duration != head)
        continue;
      const rule_helpers::KeyContext key = rule_helpers::keyAt(fx.harmony, head);
      if (!key.is_minor)
        continue;
      const detail::PcMask chord = rule_helpers::chordPcsAt(fx.harmony, head);
      const int led = detail::respellInScale(tail.pitch, key.tonic_pc, detail::Mode::Minor, chord);
      if ((chord & detail::pcBit(led)) == 0)
        continue;
      const ChordEvent* event = rule_helpers::chordAt(fx.harmony, head);
      ASSERT_NE(event, nullptr) << where;
      const bool names_seventh = led % 12 == (event->root_pc + interval::kMinor7th) % 12;
      const bool leads_to_root = tail.pitch % 12 == (event->root_pc + interval::kMajor7th) % 12;
      if (names_seventh && leads_to_root) {
        for (const NoteEvent& lower : result.notes) {
          if (lower.voice == 0 || lower.start_tick >= head + kBar ||
              lower.start_tick + lower.duration <= head)
            continue;
          EXPECT_NE(lower.pitch % 12, led % 12)
              << where << " tick " << lower.start_tick << " V" << static_cast<int>(lower.voice)
              << " sounds the seventh after the leading tone at " << tail.start_tick;
        }
        continue;
      }
      ++led_tails;
      EXPECT_TRUE(led == tail.pitch ||
                  isAugmentedStep(line[idx - 1].pitch, led, fx.harmony, tail.start_tick) ||
                  isAugmentedStep(led, line[idx + 1].pitch, fx.harmony, head))
          << where << " tick " << tail.start_tick << " keeps " << static_cast<int>(tail.pitch)
          << " before a chord with " << led;
    }
  });
  EXPECT_GT(led_tails, 0);
}

// The pedal and the V1 strike of a bar head never take the other inflection of a letter another
// voice sounds there, or left there since this voice last struck.
TEST(FormSectionalTest, FreeSectionBarHeadsTakeNoCrossRelation) {
  sweepFreeSections({true}, [](const HarnessFixture& fx, const ComposeResult& result, Tick free_end,
                               const std::string& where) {
    for (const FigurationSection& section : fx.material.figuration_sections) {
      for (const MaterialNote& note : section.notes) {
        const Tick head = note.start_tick;
        if (head >= free_end || head == 0 || head % kBar != 0 || soundingIn(result, 0, head) < 0)
          continue;
        const rule_helpers::KeyContext key = rule_helpers::keyAt(fx.harmony, head);
        const LastTone own = lastToneBefore(result, section.voice, head);
        const auto expect_clear_of = [&](VoiceId other, int tone) {
          EXPECT_FALSE(rule_helpers::isCrossRelationPc(static_cast<std::uint8_t>(note.pitch % 12),
                                                       static_cast<std::uint8_t>(tone % 12),
                                                       key.tonic_pc, key.is_minor))
              << where << " tick " << head << " V" << static_cast<int>(section.voice) << " "
              << static_cast<int>(note.pitch) << " against V" << static_cast<int>(other) << " "
              << tone;
        };
        for (VoiceId other = 0; other < 3; ++other) {
          if (other == section.voice)
            continue;
          const int together = soundingIn(result, other, head);
          if (together >= 0)
            expect_clear_of(other, together);
          const LastTone last = lastToneBefore(result, other, head);
          if (last.pitch >= 0 && last.end <= head && (own.pitch < 0 || own.start <= last.start))
            expect_clear_of(other, last.pitch);
        }
      }
    }
  });
}

// The pedal sounds alone through its solo, and the bar after it goes on from the solo's last tone:
// that step forms no perfect approach with the top voice's return, heard from the tone it left.
// The last free bar is the exception, whose tone the cadence into the fugue decides.
TEST(FormSectionalTest, PedalLeavesItsSoloWithoutAPerfectApproach) {
  int returns = 0;
  sweepFreeSections({false, true}, [&](const HarnessFixture&, const ComposeResult& result,
                                       Tick free_end, const std::string& where) {
    for (Tick head = 2 * kBar; head + kBar < free_end; head += kBar) {
      const LastTone top = lastToneBefore(result, 0, head);
      const int top_now = soundingIn(result, 0, head);
      const int bass = soundingIn(result, 2, head);
      const LastTone bass_before = lastToneBefore(result, 2, head);
      if (top.pitch < 0 || top.end + 2 * kBar > head || top_now < 0 || bass < 0 ||
          bass_before.pitch < 0)
        continue;
      ++returns;
      EXPECT_EQ(perfectMotionRank(bass_before.pitch, bass, top.pitch, top_now), kMotionRankClean)
          << where << " tick " << head << " bass " << bass_before.pitch << " to " << bass << " top "
          << top.pitch << " to " << top_now;
    }
  });
  EXPECT_GT(returns, 0);
}

// A V1 strike never meets the top voice on one pitch in the direction the top voice leaps there.
TEST(FormSectionalTest, FreeSectionStrikesDoNotMeetTheTopVoiceByItsLeap) {
  sweepFreeSections({false, true}, [](const HarnessFixture& fx, const ComposeResult& result,
                                      Tick free_end, const std::string& where) {
    for (const FigurationSection& section : fx.material.figuration_sections) {
      for (const MaterialNote& strike : section.notes) {
        if (section.voice != 1 || strike.start_tick >= free_end ||
            soundingIn(result, 0, strike.start_tick) != strike.pitch)
          continue;
        const LastTone own = lastToneBefore(result, 1, strike.start_tick);
        const LastTone top = lastToneBefore(result, 0, strike.start_tick);
        if (own.pitch < 0 || top.pitch < 0)
          continue;
        const int step = static_cast<int>(strike.pitch) - own.pitch;
        const int top_step = static_cast<int>(strike.pitch) - top.pitch;
        EXPECT_FALSE(step != 0 && (step > 0) == (top_step > 0) &&
                     std::abs(top_step) > interval::kMajor2nd)
            << where << " tick " << strike.start_tick << " from " << own.pitch << " and "
            << top.pitch << " to " << static_cast<int>(strike.pitch);
      }
    }
  });
}

// After a rest of a beat or more V1 does not fall a seventh or past an octave to its next strike.
TEST(FormSectionalTest, FreeSectionStrikesDoNotFallASeventhAcrossTheirRest) {
  sweepFreeSections({false, true}, [](const HarnessFixture& fx, const ComposeResult& result,
                                      Tick free_end, const std::string& where) {
    for (const FigurationSection& section : fx.material.figuration_sections) {
      for (const MaterialNote& strike : section.notes) {
        if (section.voice != 1 || strike.start_tick >= free_end)
          continue;
        const LastTone own = lastToneBefore(result, 1, strike.start_tick);
        if (own.pitch < 0 || own.end + kTicksPerBeat > strike.start_tick)
          continue;
        const int fall = own.pitch - static_cast<int>(strike.pitch);
        EXPECT_TRUE(fall <= interval::kMajor6th || fall == interval::kOctave)
            << where << " tick " << strike.start_tick << " from " << own.pitch << " to "
            << static_cast<int>(strike.pitch);
      }
    }
  });
}

TEST(FormSectionalTest, ToccataArchetypeMatchesSeed) {
  for (std::uint32_t seed : kSeeds) {
    for (std::uint16_t bars : kBarLengths) {
      const HarnessFixture fx = buildFixture(FormType::ToccataAndFugue, seed, false, bars);
      ASSERT_FALSE(fx.material.toccata_sections.empty());
      const ToccataArchetype expected = static_cast<ToccataArchetype>(seed % 4);
      for (const auto& section : fx.material.toccata_sections) {
        EXPECT_EQ(section.archetype, expected)
            << "toccata seed " << seed << " bars " << bars << " archetype mismatch";
        // The director blocks Noble for this form; Severe is always compatible.
        EXPECT_EQ(section.character, SubjectCharacter::Severe);
      }
    }
  }
}

TEST(FormSectionalTest, AllToccataArchetypesValidateInTheSixBarOpening) {
  const Tick boundary = static_cast<Tick>(freeBarsFor(16)) * kBar;
  ASSERT_EQ(boundary, 6 * kBar);
  for (std::uint32_t seed : {1u, 2u, 3u, 4u}) {
    const HarnessFixture fx = buildFixture(FormType::ToccataAndFugue, seed, false, 16);
    const ComposeResult result = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
    EXPECT_TRUE(result.validation.failures.empty())
        << "toccata seed " << seed << " archetype " << seed % 4 << " first failure="
        << (result.validation.failures.empty() ? "" : result.validation.failures.front().rule_id);
    ASSERT_FALSE(fx.material.toccata_sections.empty()) << "seed " << seed;
    for (const ToccataSection& section : fx.material.toccata_sections) {
      EXPECT_LT(section.start_tick, boundary) << "seed " << seed;
      EXPECT_LE(section.end_tick, boundary) << "seed " << seed;
    }
    for (const Span& span : fx.voice_plan.spans) {
      if (span.intent == VoiceIntent::ToccataCarrier)
        EXPECT_LE(span.end_tick, boundary) << "seed " << seed;
    }
  }
}

// --- 7b. Toccata Dramaticus BWV565 upgrades ---------------------------------

namespace {

// Composed notes in [bar, bar+1) for the given voice, sorted by (tick, pitch).
std::vector<NoteEvent> barVoiceNotes(const std::vector<NoteEvent>& notes, int bar, VoiceId voice) {
  const Tick lo = static_cast<Tick>(bar) * kBar;
  const Tick hi = lo + kBar;
  std::vector<NoteEvent> out;
  for (const auto& note : notes) {
    if (note.voice == voice && note.start_tick >= lo && note.start_tick < hi)
      out.push_back(note);
  }
  std::sort(out.begin(), out.end(), [](const NoteEvent& a, const NoteEvent& b) {
    if (a.start_tick != b.start_tick)
      return a.start_tick < b.start_tick;
    return a.pitch < b.pitch;
  });
  return out;
}

// A Dramaticus seed (seed % 4 == 0) whose free section is long enough (default
// 32 bars -> 12 free bars) to carry the octave cascade + fermata breath.
constexpr std::uint32_t kDramaticusSeed = 4;

}  // namespace

TEST(FormSectionalTest, ToccataDramaticusOctaveCascadeAndUnisonDoubling) {
  const HarnessFixture fx = buildFixture(FormType::ToccataAndFugue, kDramaticusSeed, false, 32);
  const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
  ASSERT_TRUE(r.validation.failures.empty())
      << "Dramaticus fails: "
      << (r.validation.failures.empty() ? "" : r.validation.failures.front().rule_id);

  const std::vector<NoteEvent> bar0 = barVoiceNotes(r.notes, 0, 0);
  const std::vector<NoteEvent> bar1 = barVoiceNotes(r.notes, 1, 0);
  ASSERT_FALSE(bar0.empty());
  ASSERT_EQ(bar0.size(), bar1.size());
  // bar 1 is the opening gesture stated exactly one octave lower than bar 0.
  for (std::size_t i = 0; i < bar0.size(); ++i) {
    EXPECT_EQ(static_cast<int>(bar1[i].pitch), static_cast<int>(bar0[i].pitch) - 12);
    EXPECT_EQ(bar1[i].start_tick - kBar, bar0[i].start_tick);
  }

  // bar 2 is the unison-gesture bar: V0 and V1 both sound, V1 exactly 12 below
  // V0 at equal ticks (the deliberate BWV565 octave doubling).
  const std::vector<NoteEvent> bar2v0 = barVoiceNotes(r.notes, 2, 0);
  const std::vector<NoteEvent> bar2v1 = barVoiceNotes(r.notes, 2, 1);
  ASSERT_FALSE(bar2v0.empty());
  ASSERT_EQ(bar2v0.size(), bar2v1.size());
  for (std::size_t i = 0; i < bar2v0.size(); ++i) {
    EXPECT_EQ(static_cast<int>(bar2v1[i].pitch), static_cast<int>(bar2v0[i].pitch) - 12);
    EXPECT_EQ(bar2v1[i].start_tick, bar2v0[i].start_tick);
  }

  // bar 3 is the declamatory chord block: three voices sound (V0 block over the
  // homophonic V1 + V2 strike).
  std::set<VoiceId> bar3_voices;
  for (const auto& note : r.notes) {
    if (note.start_tick >= 3 * kBar && note.start_tick < 4 * kBar)
      bar3_voices.insert(note.voice);
  }
  EXPECT_EQ(bar3_voices.size(), 3u) << "bar 3 is not a full-texture chord block";
}

TEST(FormSectionalTest, ToccataUnisonBarIsDeclaredAsADoublingAndReadsAsOneLine) {
  const HarnessFixture fx = buildFixture(FormType::ToccataAndFugue, kDramaticusSeed, false, 32);

  // The doubling is declared, not inferred: it names the bar, the two streams
  // and the interval between them, so the reading below can be checked rather
  // than believed.
  ASSERT_EQ(fx.material.declared_doublings.size(), 1u);
  const DoublingWindow& doubling = fx.material.declared_doublings.front();
  EXPECT_EQ(doubling.lead_voice, 0);
  EXPECT_EQ(doubling.doubled_voice, 1);
  EXPECT_EQ(doubling.start_tick, 2 * kBar);
  EXPECT_EQ(doubling.end_tick, 3 * kBar);
  EXPECT_EQ(doubling.semitones, -12);

  const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
  ASSERT_TRUE(r.validation.failures.empty())
      << "Dramaticus fails: "
      << (r.validation.failures.empty() ? "" : r.validation.failures.front().rule_id);

  // The declaration describes the notes the builder actually wrote, so it is
  // honoured, and the unison bar -- the only place this form sounded an octave
  // at length -- leaves no parallel-octave finding behind at all.
  for (const RuleObservation& entry : r.validation.observations) {
    EXPECT_NE(entry.rule_id, "parallel_octave")
        << "the doubled line is still counted as two parts moving in octaves";
  }
}

TEST(FormSectionalTest, ToccataDramaticusFermataBreath) {
  const HarnessFixture fx = buildFixture(FormType::ToccataAndFugue, kDramaticusSeed, false, 32);
  const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
  ASSERT_TRUE(r.validation.failures.empty());

  // The fermata bar is the head of the second window: flourish snapped to the
  // 4-bar grid, clamped into [4, free_bars - 4].
  const int free_bars = freeBarsFor(32);
  int flourish = ((free_bars / 4 + 3) / 4) * 4;
  flourish = std::max(4, std::min(flourish, free_bars - 4));

  // The fermata bar strikes a single whole note in each of V0, V1, V2.
  for (VoiceId voice : {VoiceId{0}, VoiceId{1}, VoiceId{2}}) {
    const std::vector<NoteEvent> notes = barVoiceNotes(r.notes, flourish, voice);
    ASSERT_EQ(notes.size(), 1u) << "fermata voice " << static_cast<int>(voice)
                                << " is not a single strike";
    EXPECT_EQ(notes.front().duration, static_cast<Tick>(kTicksPerBar));
    EXPECT_EQ(notes.front().start_tick, static_cast<Tick>(flourish) * kBar);
  }
}

TEST(FormSectionalTest, ToccataTripletDriveIsLimitedToFinalTwoRunningBars) {
  // Dramaticus and Perpetuus reserve sixteenth triplets for a two-bar burst
  // immediately before the closing block. Earlier wave bars remain ordinary
  // sixteenths even in long forms.
  for (std::uint32_t seed : {std::uint32_t{4}, std::uint32_t{5}}) {  // Dramaticus, Perpetuus.
    for (std::uint16_t total :
         {std::uint16_t{16}, std::uint16_t{32}, std::uint16_t{64}, std::uint16_t{128}}) {
      const HarnessFixture fx = buildFixture(FormType::ToccataAndFugue, seed, false, total);
      const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
      ASSERT_TRUE(r.validation.failures.empty())
          << "seed " << seed << " total " << total << " fails: "
          << (r.validation.failures.empty() ? "" : r.validation.failures.front().rule_id);
      const int free_bars = freeBarsFor(total);
      int triplet_bars = 0;
      for (int bar = 0; bar < free_bars; ++bar) {
        const std::vector<NoteEvent> notes = barVoiceNotes(r.notes, bar, 0);
        const bool triplet =
            !notes.empty() && std::all_of(notes.begin(), notes.end(), [](const NoteEvent& n) {
              return n.duration == static_cast<Tick>(80);
            });
        if (triplet) {
          ++triplet_bars;
          EXPECT_GE(bar, free_bars - 3) << "seed " << seed << " total " << total;
          EXPECT_LE(bar, free_bars - 2) << "seed " << seed << " total " << total;
          EXPECT_EQ(notes.size(), 24u) << "seed " << seed << " total " << total << " bar " << bar;
        }
      }
      EXPECT_EQ(triplet_bars, 2) << "seed " << seed << " total " << total;

      if (total >= 32) {
        const std::vector<NoteEvent> middle = barVoiceNotes(r.notes, free_bars / 2, 0);
        ASSERT_EQ(middle.size(), 16u) << "seed " << seed << " total " << total;
        for (const NoteEvent& note : middle) {
          EXPECT_EQ(note.duration, kTicksPerBeat / 4) << "seed " << seed << " total " << total;
        }
      }
    }
  }
}

TEST(FormSectionalTest, ToccataAllArchetypesValidateAcrossSeeds) {
  // Seeds 1..12 cover every archetype (seed % 4) in both modes; the Dramaticus
  // upgrades and the triplet drive must never introduce a validation failure.
  for (std::uint32_t seed = 1; seed <= 12; ++seed) {
    for (bool minor : {false, true}) {
      const HarnessFixture fx = buildFixture(FormType::ToccataAndFugue, seed, minor, 32);
      const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
      EXPECT_TRUE(r.validation.failures.empty())
          << "toccata seed " << seed << (minor ? " minor" : " major") << " first failure="
          << (r.validation.failures.empty() ? "" : r.validation.failures.front().rule_id);
    }
  }
}

// --- 8. Fantasia: adjacent sections satisfy section_contrast_required --------

TEST(FormSectionalTest, FantasiaAdjacentSectionsContrast) {
  constexpr int kMinDensityMargin = 2;
  constexpr int kMinRegisterMargin = 5;
  for (std::uint32_t seed : kSeeds) {
    for (std::uint16_t bars : kBarLengths) {
      const HarnessFixture fx = buildFixture(FormType::FantasiaAndFugue, seed, false, bars);
      ASSERT_GE(fx.material.fantasia_sections.size(), 2u);

      // Realized density (notes/bar) + mean register per section, mirroring the
      // validator's section_contrast_required measurement.
      struct Stat {
        int density;
        int mean_register;
      };
      std::vector<Stat> stats;
      for (const auto& section : fx.material.fantasia_sections) {
        const Tick window = section.end_tick - section.start_tick;
        long pitch_sum = 0;
        for (const auto& note : section.notes) {
          pitch_sum += note.pitch;
        }
        const int count = static_cast<int>(section.notes.size());
        ASSERT_GT(count, 0);
        Stat stat;
        stat.density = static_cast<int>(static_cast<long>(count) * kBar / window);
        stat.mean_register = static_cast<int>(pitch_sum / count);
        stats.push_back(stat);
      }
      for (std::size_t i = 1; i < stats.size(); ++i) {
        const int density_diff = std::abs(stats[i].density - stats[i - 1].density);
        const int register_diff = std::abs(stats[i].mean_register - stats[i - 1].mean_register);
        EXPECT_TRUE(density_diff >= kMinDensityMargin || register_diff >= kMinRegisterMargin)
            << "fantasia seed " << seed << " bars " << bars << " sections " << (i - 1) << "/" << i
            << " do not contrast (density " << density_diff << ", register " << register_diff
            << ")";
      }
    }
  }
}

// --- 9. Arc climax lands inside the fugue part for N >= 24 -------------------

TEST(FormSectionalTest, ArcClimaxIsInsideTheFuguePartForLargeForms) {
  for (FormType form : kForms) {
    for (std::uint16_t bars : {std::uint16_t{32}, std::uint16_t{64}, std::uint16_t{128}}) {
      // The director uses snap_bars == 4, so cycle_count == bars / 4 and cycle k
      // covers bars [4k, 4k+4). Find the climax cycle.
      const std::size_t cycle_count = static_cast<std::size_t>(bars) / 4;
      int climax_first_bar = -1;
      for (std::size_t cyc = 0; cyc < cycle_count; ++cyc) {
        if (arcPoint(cyc, cycle_count).is_climax) {
          climax_first_bar = static_cast<int>(cyc) * 4;
          break;
        }
      }
      ASSERT_GE(climax_first_bar, 0) << formName(form) << " bars " << bars << " no climax cycle";
      EXPECT_GE(climax_first_bar, freeBarsFor(bars))
          << formName(form) << " bars " << bars << " climax bar " << climax_first_bar
          << " is not inside the fugue part (boundary " << freeBarsFor(bars) << ")";
    }
  }
}

// Every pedal tone the free section strikes on its own is a tone of the bar's triad: a
// pedal that escapes a run or a perfect approach takes another tone of the chord, so the
// local-key restatement after it has nothing to respell. A walking bar's second half is the
// fifth above its first, and the solo pedal walk runs in quarters; neither is checked here.
TEST(FormSectionalTest, ToccataPedalEscapesStayOnTheChord) {
  for (std::uint32_t seed = 1; seed <= 16; ++seed) {
    for (std::uint16_t bars :
         {std::uint16_t{32}, std::uint16_t{64}, std::uint16_t{96}, std::uint16_t{128}}) {
      for (bool minor : {false, true}) {
        const HarnessFixture fx = buildFixture(FormType::ToccataAndFugue, seed, minor, bars);
        const Tick free_end = static_cast<Tick>(freeBarsFor(bars)) * kBar;
        for (const FigurationSection& section : fx.material.figuration_sections) {
          if (section.voice != 2 || !section.is_pedal_prep || section.start_tick >= free_end)
            continue;
          for (std::size_t idx = 0; idx < section.notes.size(); ++idx) {
            const MaterialNote& note = section.notes[idx];
            const Tick bar_start = note.start_tick / kBar * kBar;
            if (note.start_tick >= free_end)
              break;
            if (note.duration < kTicksPerBeat * 2)
              continue;
            if (note.start_tick != bar_start && idx > 0 &&
                section.notes[idx - 1].start_tick == bar_start) {
              const int step =
                  static_cast<int>(note.pitch) - static_cast<int>(section.notes[idx - 1].pitch);
              if (step == 7 || step == -5)
                continue;
            }
            const auto chord = std::find_if(
                fx.harmony.chords.begin(), fx.harmony.chords.end(),
                [&](const ChordEvent& event) { return event.start_tick == bar_start; });
            ASSERT_NE(chord, fx.harmony.chords.end());
            const int third = chord->quality == ChordQuality::Minor ? 3 : 4;
            const int offset = ((static_cast<int>(note.pitch) - chord->root_pc) % 12 + 12) % 12;
            EXPECT_TRUE(offset == 0 || offset == third || offset == 7)
                << "seed " << seed << " bars " << bars << (minor ? " minor" : " major") << " tick "
                << note.start_tick << " pitch " << static_cast<int>(note.pitch);
          }
        }
      }
    }
  }
}

// A walking pedal bar answers its tone with the fifth at the half bar, spelled in the local key a
// semitone off the plain fifth when that leaves the key, and that onset takes no perfect approach
// against the top voice's step into it; such a bar holds its tone instead.
TEST(FormSectionalTest, FreeSectionWalkingPedalFifthTakesNoPerfectApproach) {
  // The top voice falling 83 to 76 over a walk from 50 down to 45 arrives at a hidden fifth.
  EXPECT_EQ(worstPerfectMotionRank(50, 45, {ConcurrentMotion{0, 83, 76}}), kMotionRankHidden);
  for (FormType form : kForms) {
    for (std::uint32_t seed = 1; seed <= 16; ++seed) {
      for (std::uint16_t bars : std::array<std::uint16_t, 4>{32, 64, 96, 128}) {
        for (bool minor : {false, true}) {
          const HarnessFixture fx = buildFixture(form, seed, minor, bars);
          const Tick free_end = static_cast<Tick>(freeBarsFor(bars)) * kBar;
          for (const FigurationSection& section : fx.material.figuration_sections) {
            if (section.voice != 2 || !section.is_pedal_prep)
              continue;
            for (std::size_t idx = 1; idx < section.notes.size(); ++idx) {
              const MaterialNote& head = section.notes[idx - 1];
              const MaterialNote& fifth = section.notes[idx];
              const int step = static_cast<int>(fifth.pitch) - static_cast<int>(head.pitch);
              if (fifth.start_tick >= free_end || head.start_tick % kBar != 0 ||
                  head.duration != kTicksPerBeat * 2 ||
                  fifth.start_tick != head.start_tick + kTicksPerBeat * 2 ||
                  (std::abs(step - 7) > 1 && std::abs(step + 5) > 1))
                continue;
              std::vector<ConcurrentMotion> motions;
              const int prev = topVoiceAt(fx, fifth.start_tick - 1);
              const int curr = topVoiceAt(fx, fifth.start_tick);
              if (prev >= 0 && curr >= 0)
                motions.push_back(ConcurrentMotion{0, prev, curr});
              EXPECT_EQ(worstPerfectMotionRank(head.pitch, fifth.pitch, motions), kMotionRankClean)
                  << formName(form) << " seed " << seed << " bars " << bars
                  << (minor ? " minor" : " major") << " tick " << fifth.start_tick << " pedal "
                  << static_cast<int>(head.pitch) << " to " << static_cast<int>(fifth.pitch)
                  << " over " << prev << " to " << curr;
            }
          }
        }
      }
    }
  }
}

// The free section's closing pedal is fixed to the dominant, so the bar before it departs toward
// an octave of that pitch class the top voice's step into the cadence leaves clean: no parallel,
// hidden or contrary arrival.
TEST(FormSectionalTest, FreeSectionPedalDepartsCleanlyIntoTheCadence) {
  for (FormType form : kForms) {
    for (std::uint32_t seed = 1; seed <= 16; ++seed) {
      for (std::uint16_t bars : std::array<std::uint16_t, 4>{32, 64, 96, 128}) {
        for (bool minor : {false, true}) {
          const HarnessFixture fx = buildFixture(form, seed, minor, bars);
          const Tick cadence = static_cast<Tick>(freeBarsFor(bars) - 1) * kBar;
          int before = -1;
          int arrival = -1;
          for (const FigurationSection& section : fx.material.figuration_sections) {
            if (section.voice != 2 || !section.is_pedal_prep)
              continue;
            for (const MaterialNote& note : section.notes) {
              if (note.start_tick < cadence && cadence <= note.start_tick + note.duration)
                before = note.pitch;
              if (note.start_tick == cadence)
                arrival = note.pitch;
            }
          }
          if (before < 0 || arrival < 0)
            continue;
          const int prev = topVoiceAt(fx, cadence - 1);
          const int curr = topVoiceAt(fx, cadence);
          if (prev < 0 || curr < 0)
            continue;
          EXPECT_LE(worstPerfectMotionRank(before, arrival, {ConcurrentMotion{0, prev, curr}}),
                    kMotionRankBattuta)
              << formName(form) << " seed " << seed << " bars " << bars
              << (minor ? " minor" : " major") << " pedal " << before << " to " << arrival
              << " under " << prev << " to " << curr;
        }
      }
    }
  }
}

// A free section's V0 devices stay under the ceiling their bar's arc cycle has opened, so
// the band ceiling is held back for the cycles the arc lifts toward the climax. The last
// free bar takes the full band. A bend into a local key may raise a tone by one semitone.
TEST(FormSectionalTest, FreeSectionsStayUnderTheCeilingTheirArcHasOpened) {
  for (FormType form : kForms) {
    int under_reserve = 0;
    for (std::uint32_t seed : {1u, 4u, 5u, 6u, 7u, 42u, 99u}) {
      for (std::uint16_t bars : {std::uint16_t{32}, std::uint16_t{64}, std::uint16_t{128}}) {
        for (bool minor : {false, true}) {
          const HarnessFixture fx = buildFixture(form, seed, minor, bars);
          const std::size_t cycle_count = static_cast<std::size_t>(bars) / 4;
          const Tick last_bar_start = static_cast<Tick>(freeBarsFor(bars) - 1) * kBar;
          const auto expect_under = [&](VoiceId voice, const std::vector<MaterialNote>& notes) {
            if (voice != 0)
              return;
            for (const MaterialNote& note : notes) {
              if (note.start_tick >= last_bar_start)
                continue;
              const std::size_t cycle = static_cast<std::size_t>(note.start_tick / kBar) / 4;
              const int reach = reachCeiling(arcPoint(cycle, cycle_count), 84);
              under_reserve += reach < 84 ? 1 : 0;
              EXPECT_LE(static_cast<int>(note.pitch), reach + 1)
                  << formName(form) << " seed " << seed << " bars " << bars
                  << (minor ? " minor" : " major") << " tick " << note.start_tick;
            }
          };
          for (const ToccataSection& section : fx.material.toccata_sections)
            expect_under(section.voice, section.notes);
          for (const FantasiaSection& section : fx.material.fantasia_sections)
            expect_under(section.voice, section.notes);
        }
      }
    }
    EXPECT_GT(under_reserve, 0) << formName(form);
  }
}

// --- 10. Dramaticus keeps its opening flourish solo ------------------------

// A Dramaticus toccata (archetype = seed % 4 == 0) opens with a solo flourish:
// the first two free bars carry V0 only, then the V2 pedal / V1 punctuation
// layers enter. The solo rhetoric is intentional (BWV565 opening); this verifies
// the layers respect the exemption rather than filling every free bar.
TEST(FormSectionalTest, DramaticusOpeningFlourishStaysSolo) {
  for (std::uint32_t seed : {std::uint32_t{4}, std::uint32_t{8}, std::uint32_t{12}}) {
    ASSERT_EQ(seed % 4u, 0u) << "seed " << seed << " is not a Dramaticus archetype";
    const HarnessFixture fx = buildFixture(FormType::ToccataAndFugue, seed, false, 32);
    const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);

    // Bars 0-1 (the solo flourish) carry V0 only; some later free bar carries an
    // accompaniment voice.
    bool accompaniment_in_first_two_bars = false;
    bool accompaniment_later_in_free = false;
    const Tick free_boundary = static_cast<Tick>(freeBarsFor(32)) * kBar;
    for (const auto& note : r.notes) {
      if (note.voice == 0) {
        continue;
      }
      if (note.start_tick < 2 * kBar) {
        accompaniment_in_first_two_bars = true;
      } else if (note.start_tick < free_boundary) {
        accompaniment_later_in_free = true;
      }
    }
    EXPECT_FALSE(accompaniment_in_first_two_bars)
        << "Dramaticus seed " << seed << " accompanies the opening solo flourish";
    EXPECT_TRUE(accompaniment_later_in_free)
        << "Dramaticus seed " << seed << " never enters the accompaniment after the flourish";
  }
}

// --- 11. Fantasia pedal covers every free bar; Chordal sections are homophonic

// The fantasia free section carries a V2 pedal under every bar (no solo
// exemption for the fantasia), and a Chordal-style section strikes V1 and V2
// together (half-note homophony). This locks the per-style accompaniment matrix.
TEST(FormSectionalTest, FantasiaPedalCoversEveryFreeBar) {
  for (std::uint32_t seed : kSeeds) {
    const std::uint16_t bars = 32;
    const HarnessFixture fx = buildFixture(FormType::FantasiaAndFugue, seed, false, bars);
    const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
    const int free_bars = freeBarsFor(bars);

    // Every free bar has a V2 (pedal) note sounding at its downbeat.
    for (int bar = 0; bar < free_bars; ++bar) {
      const Tick downbeat = static_cast<Tick>(bar) * kBar;
      bool v2_sounding = false;
      for (const auto& note : r.notes) {
        if (note.voice == 2 && note.start_tick <= downbeat &&
            downbeat < note.start_tick + note.duration) {
          v2_sounding = true;
          break;
        }
      }
      EXPECT_TRUE(v2_sounding) << "fantasia seed " << seed << " bar " << bar << " has no V2 pedal";
    }
  }
}

// --- 12. Fugue tail is parallel-free and texture-thickened -------------------

namespace {

// Pitch of the latest-onset note of `voice` covering `tick`, or -1 if silent.
// Mirrors the texture-gate's union-onset sounding-pitch sampling.
int soundingPitch(const std::vector<NoteEvent>& notes, int voice, Tick tick) {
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

std::size_t soundingNoteIndex(const ComposeResult& result, int voice, Tick tick) {
  std::size_t best_idx = result.notes.size();
  for (std::size_t idx = 0; idx < result.notes.size(); ++idx) {
    const NoteEvent& note = result.notes[idx];
    if (static_cast<int>(note.voice) == voice && note.start_tick <= tick &&
        tick < note.start_tick + note.duration &&
        (best_idx == result.notes.size() || note.start_tick > result.notes[best_idx].start_tick)) {
      best_idx = idx;
    }
  }
  return best_idx;
}

// Count parallel perfect fifths/octaves across all voice pairs by union-onset
// sampling, identical to the texture-gate's compute_parallel_counts: at each
// onset where both voices sound, a parallel = both voices moved in the same
// direction since the previous sampled onset onto interval class 0/7 that was
// already 0/7 at the previous onset.
int countParallelPerfects(const std::vector<NoteEvent>& notes) {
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
        const int pitch_a = soundingPitch(notes, voices[lo], tick);
        const int pitch_b = soundingPitch(notes, voices[up], tick);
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

TEST(FormSectionalTest, CountersubjectAvoidsFourthWhenItsSourceIsTheOnlyBass) {
  for (FormType form : kForms) {
    for (std::uint16_t bars : {16, 32}) {
      const HarnessFixture fx = buildFixture(form, 43, false, bars);
      const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
      ASSERT_EQ(r.validation.status, ValidationStatus::Ok) << formName(form) << " bars " << bars;
      ASSERT_EQ(r.notes.size(), r.provenance.size()) << formName(form) << " bars " << bars;

      std::size_t answer_source_notes = 0;
      std::size_t sustained_answer_source_notes = 0;
      std::size_t third_entry_source_notes = 0;
      std::size_t sustained_third_entry_source_notes = 0;
      for (std::size_t idx = 0; idx < r.notes.size(); ++idx) {
        const NoteEvent& note = r.notes[idx];
        if (r.provenance[idx].voice_intent != VoiceIntent::CountersubjectCarrier) {
          continue;
        }

        if (note.voice == 0) {
          const std::size_t answer_idx = soundingNoteIndex(r, 1, note.start_tick);
          const std::size_t bass_idx = soundingNoteIndex(r, 2, note.start_tick);
          if (answer_idx < r.notes.size() && bass_idx == r.notes.size() &&
              r.provenance[answer_idx].voice_intent == VoiceIntent::AnswerCarrier) {
            ++answer_source_notes;
            if (note.duration >= kTicksPerBeat) {
              ++sustained_answer_source_notes;
              EXPECT_NE(std::abs(static_cast<int>(note.pitch) -
                                 static_cast<int>(r.notes[answer_idx].pitch)) %
                            12,
                        5)
                  << formName(form) << " bars " << bars
                  << " has a parked fourth over the answer at tick " << note.start_tick;
            }
          }
        } else if (note.voice == 1 && bars >= 32) {
          const std::size_t subject_idx = soundingNoteIndex(r, 2, note.start_tick);
          if (subject_idx == r.notes.size() ||
              r.provenance[subject_idx].voice_intent != VoiceIntent::SubjectCarrier) {
            continue;
          }
          ++third_entry_source_notes;
          if (note.duration >= kTicksPerBeat) {
            ++sustained_third_entry_source_notes;
            EXPECT_NE(std::abs(static_cast<int>(note.pitch) -
                               static_cast<int>(r.notes[subject_idx].pitch)) %
                          12,
                      5)
                << formName(form) << " bars " << bars
                << " has a parked fourth over the third-entry bass at tick " << note.start_tick;
          }
        }
      }
      EXPECT_GT(answer_source_notes, 0u) << formName(form) << " bars " << bars;
      EXPECT_GT(sustained_answer_source_notes, 0u) << formName(form) << " bars " << bars;
      if (bars >= 32) {
        EXPECT_GT(third_entry_source_notes, 0u) << formName(form) << " bars " << bars;
        EXPECT_GT(sustained_third_entry_source_notes, 0u) << formName(form) << " bars " << bars;
      }
    }
  }

  const HarnessFixture fx = buildFixture(FormType::ToccataAndFugue, 43, false, 32);
  const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
  constexpr Tick kLocatedTick = 36480;
  const int upper_pitch = soundingPitch(r.notes, 0, kLocatedTick);
  const int source_pitch = soundingPitch(r.notes, 1, kLocatedTick);
  EXPECT_GE(upper_pitch, 0);
  EXPECT_GE(source_pitch, 0);
  EXPECT_EQ(soundingPitch(r.notes, 2, kLocatedTick), -1);
  EXPECT_NE(std::abs(upper_pitch - source_pitch) % 12, 5);

  const auto index_at_tick = [&](VoiceId voice) {
    for (std::size_t idx = 0; idx < r.notes.size(); ++idx) {
      const NoteEvent& note = r.notes[idx];
      if (note.voice == voice && note.start_tick <= kLocatedTick &&
          kLocatedTick < note.start_tick + note.duration) {
        return idx;
      }
    }
    return r.notes.size();
  };
  const std::size_t upper_idx = index_at_tick(0);
  const std::size_t source_idx = index_at_tick(1);
  ASSERT_LT(upper_idx, r.notes.size());
  ASSERT_LT(source_idx, r.notes.size());
  EXPECT_EQ(r.provenance[upper_idx].voice_intent, VoiceIntent::CountersubjectCarrier);
  EXPECT_TRUE(r.provenance[upper_idx].has_authored_note);
  EXPECT_EQ(r.provenance[upper_idx].authored_pitch, r.notes[upper_idx].pitch);
  EXPECT_EQ(r.provenance[source_idx].voice_intent, VoiceIntent::AnswerCarrier);
}

TEST(FormSectionalTest, UpperVoiceFourthRemainsConsonantOverActualBass) {
  const HarnessFixture fx = buildFixture(FormType::ToccataAndFugue, 43, false, 32);
  const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
  ASSERT_EQ(r.validation.status, ValidationStatus::Ok);
  ASSERT_EQ(r.notes.size(), r.provenance.size());
  const auto is_consonant = [](int interval) {
    switch (std::abs(interval) % 12) {
      case 0:
      case 3:
      case 4:
      case 7:
      case 8:
      case 9:
        return true;
      default:
        return false;
    }
  };
  std::vector<Tick> onsets;
  onsets.reserve(r.notes.size());
  for (const NoteEvent& note : r.notes) {
    onsets.push_back(note.start_tick);
  }
  std::sort(onsets.begin(), onsets.end());
  onsets.erase(std::unique(onsets.begin(), onsets.end()), onsets.end());

  Tick licensed_tick = 0;
  bool found_licensed_upper_fourth = false;
  std::array<int, 3> licensed_pitches = {-1, -1, -1};
  for (Tick tick : onsets) {
    if (tick < static_cast<Tick>(freeBarsFor(32) + 8) * kBar ||
        tick >= static_cast<Tick>(freeBarsFor(32) + 12) * kBar) {
      continue;
    }
    const int upper_pitch = soundingPitch(r.notes, 0, tick);
    const int middle_pitch = soundingPitch(r.notes, 1, tick);
    const int bass_pitch = soundingPitch(r.notes, 2, tick);
    if (upper_pitch < 0 || middle_pitch < 0 || bass_pitch < 0 ||
        std::abs(upper_pitch - middle_pitch) % 12 != 5 || !is_consonant(upper_pitch - bass_pitch) ||
        !is_consonant(middle_pitch - bass_pitch)) {
      continue;
    }
    licensed_tick = tick;
    found_licensed_upper_fourth = true;
    licensed_pitches = {upper_pitch, middle_pitch, bass_pitch};
    break;
  }
  ASSERT_TRUE(found_licensed_upper_fourth)
      << "expected a fourth between upper voices when the V2 bass supports both pitches";
  EXPECT_EQ(std::abs(licensed_pitches[0] - licensed_pitches[1]) % 12, 5);
  EXPECT_TRUE(is_consonant(licensed_pitches[0] - licensed_pitches[2]));
  EXPECT_TRUE(is_consonant(licensed_pitches[1] - licensed_pitches[2]));

  const auto index_at_tick = [&](VoiceId voice) {
    std::size_t best_idx = r.notes.size();
    for (std::size_t idx = 0; idx < r.notes.size(); ++idx) {
      const NoteEvent& note = r.notes[idx];
      if (note.voice == voice && note.start_tick <= licensed_tick &&
          licensed_tick < note.start_tick + note.duration &&
          (best_idx == r.notes.size() || note.start_tick > r.notes[best_idx].start_tick)) {
        best_idx = idx;
      }
    }
    return best_idx;
  };
  const std::size_t upper_idx = index_at_tick(0);
  const std::size_t middle_idx = index_at_tick(1);
  const std::size_t bass_idx = index_at_tick(2);
  ASSERT_LT(upper_idx, r.notes.size());
  ASSERT_LT(middle_idx, r.notes.size());
  ASSERT_LT(bass_idx, r.notes.size());
  EXPECT_EQ(r.provenance[upper_idx].voice_intent, VoiceIntent::FigurationCarrier);
  EXPECT_EQ(r.provenance[middle_idx].voice_intent, VoiceIntent::CountersubjectCarrier);
  EXPECT_EQ(r.provenance[bass_idx].voice_intent, VoiceIntent::SubjectCarrier);
}

// The rewired fugue tail draws every accompaniment pitch through the shared
// parallel-avoidance machinery (ThemeToneRegistry + consonantChordTone), so the
// whole piece's parallel perfect-fifth/octave count stays within the corpus
// ceiling (12), well below the pre-rewiring count produced by the old octave-
// shifted countersubject clone.
TEST(FormSectionalTest, FugueTailStaysWithinParallelCeiling) {
  constexpr int kCorpusParallelCeiling = 12;
  for (FormType form : kForms) {
    for (std::uint32_t seed : kSeeds) {
      for (bool is_minor : {false, true}) {
        const HarnessFixture fx = buildFixture(form, seed, is_minor, 32);
        const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
        EXPECT_LE(countParallelPerfects(r.notes), kCorpusParallelCeiling)
            << formName(form) << " seed " << seed << (is_minor ? " minor" : " major")
            << " exceeds the corpus parallel ceiling";
      }
    }
  }
}

// The tail is monophonic only while the dux is the sole voice that has spoken.
// The subject statement that opens the exposition is heard alone for its whole
// four-bar length, because no other voice may sound before its own entry; from
// the answer onward every tail bar carries at least two voices (the answer plus
// its countersubject, the between-stretto fills with their V2 support, the
// cadence with its V1 inner voice).
TEST(FormSectionalTest, FugueTailIsAtLeastTwoVoicesAfterTheDuxStatement) {
  for (FormType form : kForms) {
    for (std::uint32_t seed : kSeeds) {
      const std::uint16_t bars = 32;
      const HarnessFixture fx = buildFixture(form, seed, false, bars);
      const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
      const int free_bars = freeBarsFor(bars);
      int thin_tail_bars = 0;
      for (int bar = free_bars; bar < bars; ++bar) {
        const Tick downbeat = static_cast<Tick>(bar) * kBar;
        int active = 0;
        for (int voice = 0; voice < 3; ++voice) {
          if (soundingPitch(r.notes, voice, downbeat) >= 0) {
            ++active;
          }
        }
        if (active < 2) {
          ++thin_tail_bars;
        }
      }
      // Only the dux statement (one four-bar entry window) may be thin.
      EXPECT_LE(thin_tail_bars, 4)
          << formName(form) << " seed " << seed << " has " << thin_tail_bars
          << " monophonic tail bars (expected <= 4 dux-statement bars)";
    }
  }
}

// A fugue exposition is heard as an accumulation: a voice is silent until it
// states the theme, so its first sounding note inside the fugue is its own
// subject or answer entry. The free toccata / fantasia section before the fugue
// boundary legitimately sounds its full texture, so the window opens at the
// boundary; the reserved closing cadence is a full-texture chordal close rather
// than exposition writing, so it is outside the window too.
TEST(FormSectionalTest, ExpositionVoicesEnterWithTheirOwnTheme) {
  for (FormType form : kForms) {
    for (std::uint32_t seed : kSeeds) {
      for (bool minor : {false, true}) {
        for (std::uint16_t bars : kBarLengths) {
          const HarnessFixture fx = buildFixture(form, seed, minor, bars);
          const ComposeResult res = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
          ASSERT_EQ(res.notes.size(), res.provenance.size());
          const Tick fugue_start = static_cast<Tick>(freeBarsFor(bars)) * kBar;
          const Tick cadence_start = static_cast<Tick>(bars - 2) * kBar;
          // Earliest note index per voice inside the window; the note list is
          // grouped by span, so the first sounding note has to be searched for
          // rather than read off the front.
          std::array<std::size_t, 3> first_idx = {res.notes.size(), res.notes.size(),
                                                  res.notes.size()};
          for (std::size_t idx = 0; idx < res.notes.size(); ++idx) {
            const NoteEvent& note = res.notes[idx];
            if (note.voice >= 3 || note.start_tick < fugue_start ||
                note.start_tick >= cadence_start) {
              continue;
            }
            const std::size_t best = first_idx[note.voice];
            if (best == res.notes.size() || note.start_tick < res.notes[best].start_tick) {
              first_idx[note.voice] = idx;
            }
          }
          for (VoiceId voice = 0; voice < 3; ++voice) {
            const std::size_t idx = first_idx[voice];
            if (idx == res.notes.size()) {
              continue;  // This voice does not sound in the fugue at all.
            }
            const VoiceIntent intent = res.provenance[idx].voice_intent;
            EXPECT_TRUE(intent == VoiceIntent::SubjectCarrier ||
                        intent == VoiceIntent::AnswerCarrier)
                << formName(form) << " seed " << seed << (minor ? " minor" : " major") << " bars "
                << bars << ": voice " << static_cast<int>(voice)
                << " first sounds in the fugue at bar " << (res.notes[idx].start_tick / kBar + 1)
                << " as " << voiceIntentToString(intent) << ", before stating the theme";
          }
        }
      }
    }
  }
}

// --- Archetype material plans --------------------------------------------------

// Per-bar, per-voice notes of the free section.
std::vector<std::array<std::vector<const NoteEvent*>, 3>> freeBarsByVoice(const ComposeResult& r,
                                                                          int free_bars) {
  std::vector<std::array<std::vector<const NoteEvent*>, 3>> bars(
      static_cast<std::size_t>(free_bars));
  for (const auto& n : r.notes) {
    const int bar = static_cast<int>(n.start_tick / kBar);
    if (bar < free_bars && n.voice < 3)
      bars[static_cast<std::size_t>(bar)][n.voice].push_back(&n);
  }
  return bars;
}

bool allDurationsAre(const std::vector<const NoteEvent*>& notes, Tick dur) {
  for (const NoteEvent* n : notes) {
    if (n->duration != dur)
      return false;
  }
  return true;
}

using FreeBarVoices = std::array<std::vector<const NoteEvent*>, 3>;

// The solo opening gesture: V0 sixteenths alone, the second half of the bar silent.
bool isSoloGestureBar(const FreeBarVoices& by_voice, int bar) {
  if (by_voice[0].empty() || !by_voice[1].empty() || !by_voice[2].empty())
    return false;
  for (const NoteEvent* n : by_voice[0]) {
    if (n->duration != kTicksPerBeat / 4 ||
        n->start_tick + n->duration > static_cast<Tick>(bar) * kBar + 2 * kTicksPerBeat)
      return false;
  }
  return true;
}

// The pedal solo: four V2 quarters under silent manuals.
bool isPedalSoloBar(const FreeBarVoices& by_voice) {
  return by_voice[0].empty() && by_voice[1].empty() && by_voice[2].size() == 4 &&
         allDurationsAre(by_voice[2], kTicksPerBeat);
}

// The fermata breath: one whole note struck in each of the three voices.
bool isFermataBar(const FreeBarVoices& by_voice) {
  for (const auto& notes : by_voice) {
    if (notes.size() != 1 || notes.front()->duration != static_cast<Tick>(kTicksPerBar))
      return false;
  }
  return true;
}

// Every archetype draws on the shared free-bar devices (solo gesture, pedal-solo
// pair, fermata breath) rather than running the wave throughout; the unison
// doubling alone stays with the Dramaticus cascade.
TEST(FormSectionalTest, EveryToccataArchetypeDrawsOnTheSharedFreeBarDevices) {
  for (std::uint32_t seed = 1; seed <= 12; ++seed) {
    const HarnessFixture fx = buildFixture(FormType::ToccataAndFugue, seed, false, 32);
    const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
    ASSERT_EQ(r.validation.status, ValidationStatus::Ok)
        << "seed " << seed << " first rule "
        << (r.validation.failures.empty() ? "" : r.validation.failures.front().rule_id);
    const int free_bars = freeBarsFor(32);
    const auto bars = freeBarsByVoice(r, free_bars);
    int gesture_bars = 0;
    int pedal_solo_bars = 0;
    int fermata_bars = 0;
    for (int bar = 0; bar < free_bars; ++bar) {
      const FreeBarVoices& by_voice = bars[static_cast<std::size_t>(bar)];
      gesture_bars += isSoloGestureBar(by_voice, bar) ? 1 : 0;
      pedal_solo_bars += isPedalSoloBar(by_voice) ? 1 : 0;
      fermata_bars += isFermataBar(by_voice) ? 1 : 0;
    }
    const int devices =
        (gesture_bars > 0 ? 1 : 0) + (pedal_solo_bars > 0 ? 1 : 0) + (fermata_bars > 0 ? 1 : 0);
    EXPECT_GE(devices, 2) << "seed " << seed << " archetype " << seed % 4 << ": gesture "
                          << gesture_bars << " pedal solo " << pedal_solo_bars << " fermata "
                          << fermata_bars;
    EXPECT_EQ(pedal_solo_bars, 2) << "seed " << seed << ": the pedal solo is one two-bar pair";
    // No archetype spends more solo gesture bars than the Dramaticus opening.
    EXPECT_LE(gesture_bars, 2) << "seed " << seed;
    EXPECT_EQ(fx.material.declared_doublings.size(), seed % 4 == 0 ? 1u : 0u)
        << "seed " << seed << ": the unison gesture belongs to the Dramaticus cascade only";
  }
}

// Concertato: forte 4-bar windows run sixteenths over the full pedal +
// punctuation texture; the odd (piano) windows open on the solo gesture and
// answer in eighths with the V1 punctuation only (no V2 pedal). The fermata
// breath closes the first forte window and the pedal solo is the interior of
// the last one.
TEST(FormSectionalTest, ConcertatoAlternatesForteAndPianoWindows) {
  for (std::uint32_t seed : {2u, 6u, 10u}) {  // seed % 4 == 2 -> Concertato.
    const HarnessFixture fx = buildFixture(FormType::ToccataAndFugue, seed, false, 32);
    const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
    ASSERT_EQ(r.validation.status, ValidationStatus::Ok) << "seed " << seed;
    const int free_bars = freeBarsFor(32);
    const auto bars = freeBarsByVoice(r, free_bars);
    for (int bar = 0; bar < free_bars; ++bar) {
      const auto& by_voice = bars[static_cast<std::size_t>(bar)];
      const bool piano = (bar / 4) % 2 == 1;
      const std::string ctx = "seed " + std::to_string(seed) + " bar " + std::to_string(bar);
      if (bar == 3) {
        EXPECT_TRUE(isFermataBar(by_voice)) << ctx << ": the breath closes the first terrace";
        continue;
      }
      if (bar == free_bars - 3 || bar == free_bars - 2) {
        EXPECT_TRUE(isPedalSoloBar(by_voice)) << ctx << ": pedal solo inside the last terrace";
        continue;
      }
      ASSERT_FALSE(by_voice[0].empty()) << ctx;
      if (piano && bar % 4 == 0) {
        EXPECT_TRUE(isSoloGestureBar(by_voice, bar)) << ctx << ": the echo enters on the gesture";
      } else if (piano) {
        EXPECT_TRUE(allDurationsAre(by_voice[0], kTicksPerBeat / 2))
            << ctx << ": piano echo must run eighths";
        EXPECT_TRUE(by_voice[2].empty()) << ctx << ": piano echo must rest the pedal";
      } else {
        EXPECT_TRUE(allDurationsAre(by_voice[0], kTicksPerBeat / 4))
            << ctx << ": forte window must run sixteenths";
        EXPECT_FALSE(by_voice[2].empty()) << ctx << ": forte window carries the pedal";
      }
    }
  }
}

// Sectionalis: the first half opens on the solo gesture and runs the wave, then
// hands to the pedal-solo pair and the fermata breath at the break; the second
// half alternates declamatory chord blocks (three-voice half-note strikes) with
// running bars.
TEST(FormSectionalTest, SectionalisSecondHalfAlternatesChordBlocks) {
  for (std::uint32_t seed : {3u, 7u, 11u}) {  // seed % 4 == 3 -> Sectionalis.
    const HarnessFixture fx = buildFixture(FormType::ToccataAndFugue, seed, false, 32);
    const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
    ASSERT_EQ(r.validation.status, ValidationStatus::Ok) << "seed " << seed;
    const int free_bars = freeBarsFor(32);
    // Mirror the builder's split point (half on a 4-bar grid, clamped).
    const int split_bar = std::clamp(((free_bars / 2 + 3) / 4) * 4, 4, free_bars - 4);
    const auto bars = freeBarsByVoice(r, free_bars);
    int block_bars = 0;
    for (int bar = 0; bar < free_bars; ++bar) {
      const auto& by_voice = bars[static_cast<std::size_t>(bar)];
      const std::string ctx = "seed " + std::to_string(seed) + " bar " + std::to_string(bar);
      if (bar == 0) {
        EXPECT_TRUE(isSoloGestureBar(by_voice, bar)) << ctx << ": the half opens on the gesture";
      } else if (bar == split_bar - 3 || bar == split_bar - 2) {
        EXPECT_TRUE(isPedalSoloBar(by_voice)) << ctx << ": pedal solo before the break";
      } else if (bar == split_bar - 1) {
        EXPECT_TRUE(isFermataBar(by_voice)) << ctx << ": the breath marks the break";
      } else if (bar < split_bar) {
        EXPECT_FALSE(by_voice[0].empty()) << ctx;
        for (const NoteEvent* n : by_voice[0])
          EXPECT_LE(n->duration, kTicksPerBeat / 2) << ctx << ": first half runs the wave";
      } else if ((bar - split_bar) % 2 == 0) {
        ++block_bars;
        for (int voice = 0; voice < 3; ++voice) {
          ASSERT_FALSE(by_voice[static_cast<std::size_t>(voice)].empty()) << ctx;
          EXPECT_TRUE(allDurationsAre(by_voice[static_cast<std::size_t>(voice)], 2 * kTicksPerBeat))
              << ctx << " voice " << voice << ": chord-block bar must strike half notes";
        }
      }
    }
    EXPECT_GT(block_bars, 1) << "seed " << seed;
  }
}

// A solo gesture's last tone and the tone the running bar after it opens on
// never form an augmented second: in minor Sectionalis the gesture descends to
// the 6th over the tonic and the next bar opens on the leading tone, so the
// tail takes the raised 6th.
TEST(FormSectionalTest, MinorGestureTailMeetsTheNextBarWithoutAnAugmentedSecond) {
  for (SubjectCharacter character :
       {SubjectCharacter::Severe, SubjectCharacter::Playful, SubjectCharacter::Restless}) {
    for (std::uint32_t seed : {3u, 7u, 11u}) {  // seed % 4 == 3 -> Sectionalis.
      const HarnessFixture fx =
          buildFixture(FormType::ToccataAndFugue, seed, true, 32, nullptr, character);
      const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
      ASSERT_EQ(r.validation.status, ValidationStatus::Ok) << "seed " << seed;
      const int free_bars = freeBarsFor(32);
      const auto bars = freeBarsByVoice(r, free_bars);
      int seams = 0;
      for (int bar = 0; bar + 1 < free_bars; ++bar) {
        const auto& gesture = bars[static_cast<std::size_t>(bar)];
        const auto& next = bars[static_cast<std::size_t>(bar + 1)][0];
        if (!isSoloGestureBar(gesture, bar) || next.empty() ||
            isSoloGestureBar(bars[static_cast<std::size_t>(bar + 1)], bar + 1))
          continue;
        ++seams;
        const NoteEvent* tail = gesture[0].front();
        for (const NoteEvent* note : gesture[0]) {
          if (note->start_tick > tail->start_tick)
            tail = note;
        }
        const NoteEvent* head = next.front();
        for (const NoteEvent* note : next) {
          if (note->start_tick < head->start_tick)
            head = note;
        }
        const KeyContext local = localKeyAt(fx.harmony, head->start_tick);
        ASSERT_TRUE(local.is_minor) << "seed " << seed << " bar " << bar;
        EXPECT_FALSE(detail::isAugmentedSecond(tail->pitch, head->pitch, local.tonic_pc,
                                               detail::Mode::Minor))
            << "seed " << seed << " bar " << bar << ": " << static_cast<int>(tail->pitch) << " -> "
            << static_cast<int>(head->pitch);
      }
      EXPECT_GT(seams, 0) << "seed " << seed << ": a running bar follows the gesture";
    }
  }
}

// Perpetuus: the gesture announces one unbroken span, the pedal-solo pair ends
// its first half, and a single chord-block bar closes it.
TEST(FormSectionalTest, PerpetuusClosesWithOneChordBlock) {
  for (std::uint32_t seed : {1u, 5u, 9u}) {  // seed % 4 == 1 -> Perpetuus.
    const HarnessFixture fx = buildFixture(FormType::ToccataAndFugue, seed, false, 32);
    const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
    ASSERT_EQ(r.validation.status, ValidationStatus::Ok) << "seed " << seed;
    const int free_bars = freeBarsFor(32);
    const auto bars = freeBarsByVoice(r, free_bars);
    for (int bar = 0; bar < free_bars; ++bar) {
      const auto& by_voice = bars[static_cast<std::size_t>(bar)];
      const std::string ctx = "seed " + std::to_string(seed) + " bar " + std::to_string(bar);
      if (bar == free_bars / 2 - 2 || bar == free_bars / 2 - 1) {
        EXPECT_TRUE(isPedalSoloBar(by_voice)) << ctx << ": pedal solo ends the first half";
        continue;
      }
      ASSERT_FALSE(by_voice[0].empty()) << ctx;
      if (bar == 0) {
        EXPECT_TRUE(isSoloGestureBar(by_voice, bar)) << ctx << ": the span opens on the gesture";
      } else if (bar == free_bars - 1) {
        EXPECT_TRUE(allDurationsAre(by_voice[0], 2 * kTicksPerBeat))
            << ctx << ": the closing bar is a chord block";
      } else {
        for (const NoteEvent* n : by_voice[0])
          EXPECT_LE(n->duration, kTicksPerBeat / 2) << ctx << ": running figuration";
      }
    }
  }
}

// Fantasia: a Chordal section alternates half-note chord blocks with running
// bars, and a Free section opens with the rhetorical gesture (sixteenths, the
// bar tail silent).
TEST(FormSectionalTest, FantasiaChordalBlocksAndFreeGesture) {
  for (std::uint32_t seed : {1u, 2u, 3u, 4u, 5u}) {
    // 64 bars -> a 24-bar free section (six 4-bar sections), so every style of
    // the rotation appears regardless of the seed.
    const HarnessFixture fx = buildFixture(FormType::FantasiaAndFugue, seed, false, 64);
    const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
    ASSERT_EQ(r.validation.status, ValidationStatus::Ok) << "seed " << seed;
    const int free_bars = freeBarsFor(64);
    const auto bars = freeBarsByVoice(r, free_bars);
    bool saw_chordal_block = false;
    bool saw_gesture = false;
    for (const auto& section : fx.material.fantasia_sections) {
      const int sec_start = static_cast<int>(section.start_tick / kBar);
      if (sec_start >= free_bars)
        continue;
      const auto& head = bars[static_cast<std::size_t>(sec_start)];
      if (section.style == FantasiaStyle::Chordal && !head[0].empty()) {
        saw_chordal_block = true;
        EXPECT_TRUE(allDurationsAre(head[0], 2 * kTicksPerBeat))
            << "seed " << seed << ": Chordal section head must strike half-note blocks";
      }
      if (section.style == FantasiaStyle::Free && !head[0].empty()) {
        saw_gesture = true;
        Tick last_end = 0;
        for (const NoteEvent* n : head[0]) {
          EXPECT_EQ(n->duration, kTicksPerBeat / 4)
              << "seed " << seed << ": Free section opens with the sixteenth gesture";
          last_end = std::max(last_end, n->start_tick + n->duration);
        }
        EXPECT_LE(last_end, static_cast<Tick>(sec_start) * kBar + 2 * kTicksPerBeat)
            << "seed " << seed << ": the gesture leaves the bar tail silent";
      }
    }
    EXPECT_TRUE(saw_chordal_block) << "seed " << seed;
    EXPECT_TRUE(saw_gesture) << "seed " << seed;
  }
}

// --- Dramaticus material plan ------------------------------------------------

// The Dramaticus toccata's free section carries the designed materials, locked
// per bar from the composed output. When the section is long enough (>= 12 free
// bars) the BWV565 opening runs an octave cascade: bars 0-1 = the V0 solo
// gesture (sixteenths, bar tail silent) stated high then an octave lower, bar 2
// = the unison-gesture doubling (V0 + V1 sixteenths, V2 silent), bar 3 = the
// declamatory chord block, and the second window opens with the whole-note
// fermata breath. The 8-bar section keeps the older two-bar gesture + bar-2
// chord block. At the six-bar minimum, bars 3-4 stay running so a pedal solo
// cannot overwrite the opening. A pedal solo is used only when at least 8 free
// bars are available; every case ends with a chord block.
TEST(FormSectionalTest, DramaticusFreeSectionCarriesDesignedMaterials) {
  for (std::uint32_t seed : {4u, 8u, 12u}) {  // seed % 4 == 0 -> Dramaticus.
    for (std::uint16_t total : {16, 20, 32, 64}) {
      const HarnessFixture fx = buildFixture(FormType::ToccataAndFugue, seed, false, total);
      const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
      ASSERT_EQ(r.validation.status, ValidationStatus::Ok)
          << "seed " << seed << " total " << total << " first rule "
          << (r.validation.failures.empty() ? "" : r.validation.failures.front().rule_id);

      const int free_bars = freeBarsFor(total);
      const int pedal_solo = free_bars >= 8 ? free_bars - 5 : -1;
      const bool cascade = free_bars >= 12;
      int flourish = ((free_bars / 4 + 3) / 4) * 4;
      flourish = std::clamp(flourish, 4, std::max(4, free_bars - 4));
      // Per-bar, per-voice notes of the free section.
      std::vector<std::array<std::vector<const NoteEvent*>, 3>> bars(
          static_cast<std::size_t>(free_bars));
      for (const auto& n : r.notes) {
        const int bar = static_cast<int>(n.start_tick / kBar);
        if (bar < free_bars && n.voice < 3)
          bars[static_cast<std::size_t>(bar)][n.voice].push_back(&n);
      }

      auto expect_solo_gesture = [&](const std::array<std::vector<const NoteEvent*>, 3>& by_voice,
                                     int bar, const std::string& ctx) {
        EXPECT_FALSE(by_voice[0].empty()) << ctx;
        EXPECT_TRUE(by_voice[1].empty()) << ctx;
        EXPECT_TRUE(by_voice[2].empty()) << ctx;
        Tick last_end = 0;
        for (const NoteEvent* n : by_voice[0]) {
          EXPECT_EQ(n->duration, kTicksPerBeat / 4) << ctx;
          last_end = std::max(last_end, n->start_tick + n->duration);
        }
        EXPECT_LE(last_end, static_cast<Tick>(bar) * kBar + 2 * kTicksPerBeat)
            << ctx << ": gesture must leave the bar tail silent";
      };
      auto expect_chord_block = [&](const std::array<std::vector<const NoteEvent*>, 3>& by_voice,
                                    int bar, const std::string& ctx) {
        for (int voice = 0; voice < 3; ++voice) {
          ASSERT_FALSE(by_voice[static_cast<std::size_t>(voice)].empty()) << ctx;
          EXPECT_EQ(by_voice[static_cast<std::size_t>(voice)].front()->start_tick,
                    static_cast<Tick>(bar) * kBar)
              << ctx << " voice " << voice;
          for (const NoteEvent* n : by_voice[static_cast<std::size_t>(voice)])
            EXPECT_EQ(n->duration, 2 * kTicksPerBeat) << ctx << " voice " << voice;
        }
      };

      for (int bar = 0; bar < free_bars; ++bar) {
        const auto& by_voice = bars[static_cast<std::size_t>(bar)];
        const std::string ctx = "seed " + std::to_string(seed) + " total " + std::to_string(total) +
                                " bar " + std::to_string(bar);
        if (bar <= 1) {
          expect_solo_gesture(by_voice, bar, ctx);
        } else if (cascade && bar == 2) {
          // Unison-gesture doubling: V0 and V1 sixteenths, V1 exactly 12 below
          // V0 at equal ticks, V2 silent, the bar tail left silent.
          ASSERT_FALSE(by_voice[0].empty()) << ctx;
          ASSERT_EQ(by_voice[0].size(), by_voice[1].size()) << ctx;
          EXPECT_TRUE(by_voice[2].empty()) << ctx;
          for (std::size_t i = 0; i < by_voice[0].size(); ++i) {
            EXPECT_EQ(by_voice[0][i]->duration, kTicksPerBeat / 4) << ctx;
            EXPECT_EQ(static_cast<int>(by_voice[1][i]->pitch),
                      static_cast<int>(by_voice[0][i]->pitch) - 12)
                << ctx;
            EXPECT_EQ(by_voice[1][i]->start_tick, by_voice[0][i]->start_tick) << ctx;
          }
        } else if (cascade && bar == 3) {
          expect_chord_block(by_voice, bar, ctx);
        } else if (!cascade && bar == 2) {
          expect_chord_block(by_voice, bar, ctx);
        } else if (bar == free_bars - 1) {
          // The top chord block retains its two half-note articulations, while
          // V1/V2 make one whole-note dominant strike for the declared
          // free-section half cadence.
          ASSERT_EQ(by_voice[0].size(), 2u) << ctx;
          for (const NoteEvent* n : by_voice[0])
            EXPECT_EQ(n->duration, 2 * kTicksPerBeat) << ctx << " voice 0";
          for (int voice : {1, 2}) {
            ASSERT_EQ(by_voice[static_cast<std::size_t>(voice)].size(), 1u)
                << ctx << " voice " << voice;
            EXPECT_EQ(by_voice[static_cast<std::size_t>(voice)].front()->duration, kTicksPerBar)
                << ctx << " voice " << voice;
          }
        } else if (cascade && bar == flourish) {
          // Fermata breath: a single whole note struck in all three voices.
          for (int voice = 0; voice < 3; ++voice) {
            ASSERT_EQ(by_voice[static_cast<std::size_t>(voice)].size(), 1u)
                << ctx << " voice " << voice;
            EXPECT_EQ(by_voice[static_cast<std::size_t>(voice)].front()->duration,
                      static_cast<Tick>(kTicksPerBar))
                << ctx << " voice " << voice;
          }
        } else if (pedal_solo >= 0 && (bar == pedal_solo || bar == pedal_solo + 1)) {
          // Pedal solo: V2 walking quarters alone.
          EXPECT_TRUE(by_voice[0].empty()) << ctx;
          EXPECT_TRUE(by_voice[1].empty()) << ctx;
          ASSERT_EQ(by_voice[2].size(), 4u) << ctx;
          for (const NoteEvent* n : by_voice[2])
            EXPECT_EQ(n->duration, kTicksPerBeat) << ctx;
        } else {
          // Wave bar: running V0 figuration over both accompaniment layers.
          // The final two running bars tighten to sixteenth triplets (80 ticks),
          // still shorter than an eighth, so the density bound below holds.
          EXPECT_FALSE(by_voice[0].empty()) << ctx;
          EXPECT_FALSE(by_voice[1].empty()) << ctx;
          EXPECT_FALSE(by_voice[2].empty()) << ctx;
          for (const NoteEvent* n : by_voice[0])
            EXPECT_LE(n->duration, kTicksPerBeat / 2) << ctx << ": wave runs eighths/sixteenths";
        }
      }
    }
  }
}

// --- Dramaticus minor-mode diminished-seventh sweep (BWV565) -----------------

namespace {

// The leading-tone diminished-seventh pitch classes of the key sounding at a
// bar: its leading tone plus the stacked minor thirds above it. The roll follows
// the piece's own key areas, so a sweep inside the free section's dominant
// excursion spells that key's leading tone, not the home one.
std::set<int> dim7PitchClasses(const HarmonicPlan& harmony, Tick tick) {
  const int leading = (localKeyAt(harmony, tick).tonic_pc + 11) % 12;
  return {leading, (leading + 3) % 12, (leading + 6) % 12, (leading + 9) % 12};
}

// Mirror the builder's Dramaticus sweep placement: with the cascade layout
// active (free_bars >= 12) the first sweep is the first wave bar after the
// fermata breath (flourish + 1) and the second is the last wave bar before the
// closing chord block (free_bars - 2). The two bars before that closing block
// are the V2 pedal-solo pair.
struct SweepBars {
  int first_bar;
  int last_bar;
};
SweepBars dramaticusSweepBars(int free_bars) {
  int flourish = ((free_bars / 4 + 3) / 4) * 4;
  flourish = std::clamp(flourish, 4, free_bars - 4);
  return {flourish + 1, free_bars - 2};
}

}  // namespace

// A minor-mode Dramaticus toccata (seed % 4 == 0) with the cascade layout
// injects two BWV565 diminished-seventh sweep bars: they contain ONLY the four
// leading-tone dim7 pitch classes, and each matches its neighbouring wave bar's
// subdivision (sixteenths, tightening to sixteenth triplets only in the final
// two running bars).
TEST(FormSectionalTest, DramaticusMinorDim7SweepBars) {
  for (std::uint32_t seed : {4u, 8u, 12u}) {
    ASSERT_EQ(seed % 4u, 0u) << "seed " << seed << " is not a Dramaticus archetype";
    for (std::uint16_t total : {std::uint16_t{32}, std::uint16_t{64}}) {
      const HarnessFixture fx = buildFixture(FormType::ToccataAndFugue, seed, true, total);
      const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
      ASSERT_TRUE(r.validation.failures.empty())
          << "seed " << seed << " total " << total << " first failure="
          << (r.validation.failures.empty() ? "" : r.validation.failures.front().rule_id);

      const int free_bars = freeBarsFor(total);
      ASSERT_GE(free_bars, 12) << "total " << total << " must use the cascade layout";
      const SweepBars sweep = dramaticusSweepBars(free_bars);

      for (int bar : {sweep.first_bar, sweep.last_bar}) {
        const std::vector<NoteEvent> notes = barVoiceNotes(r.notes, bar, 0);
        ASSERT_FALSE(notes.empty())
            << "seed " << seed << " total " << total << " sweep bar " << bar << " is empty";
        // Only the four leading-tone dim7 pitch classes of the local key sound.
        const std::set<int> expected_pcs =
            dim7PitchClasses(fx.harmony, static_cast<Tick>(bar) * kTicksPerBar);
        for (const NoteEvent& note : notes) {
          EXPECT_TRUE(expected_pcs.count(note.pitch % 12) == 1)
              << "seed " << seed << " total " << total << " sweep bar " << bar << " pitch "
              << static_cast<int>(note.pitch) << " (pc " << (note.pitch % 12)
              << ") is not a dim7 tone";
        }
        // Subdivision matches the neighbouring wave bars: sixteenths (120 ticks,
        // 16 notes) until the final two running bars, then sixteenth triplets
        // (80 ticks, 24 notes).
        const bool triplet = bar >= free_bars - 3;
        const Tick expected_dur = triplet ? 80 : (kTicksPerBeat / 4);
        const std::size_t expected_count = triplet ? 24u : 16u;
        EXPECT_EQ(notes.size(), expected_count)
            << "seed " << seed << " total " << total << " sweep bar " << bar << " note count";
        for (const NoteEvent& note : notes) {
          EXPECT_EQ(note.duration, expected_dur)
              << "seed " << seed << " total " << total << " sweep bar " << bar << " subdivision";
        }
      }
    }
  }
}

// The major-mode Dramaticus plan is untouched: the two sweep-bar positions run
// the ordinary scalar-wave figuration (the major vii dim7 would need a pitch
// class outside the major scale), so each carries at least one non-dim7 tone.
TEST(FormSectionalTest, DramaticusMajorHasNoDim7Sweep) {
  for (std::uint32_t seed : {4u, 8u, 12u}) {
    for (std::uint16_t total : {std::uint16_t{32}, std::uint16_t{64}}) {
      const HarnessFixture fx = buildFixture(FormType::ToccataAndFugue, seed, false, total);
      const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
      ASSERT_TRUE(r.validation.failures.empty()) << "seed " << seed << " total " << total;

      const int free_bars = freeBarsFor(total);
      const SweepBars sweep = dramaticusSweepBars(free_bars);
      for (int bar : {sweep.first_bar, sweep.last_bar}) {
        const std::vector<NoteEvent> notes = barVoiceNotes(r.notes, bar, 0);
        ASSERT_FALSE(notes.empty()) << "seed " << seed << " total " << total << " bar " << bar;
        const std::set<int> expected_pcs =
            dim7PitchClasses(fx.harmony, static_cast<Tick>(bar) * kTicksPerBar);
        const bool all_dim7 =
            std::all_of(notes.begin(), notes.end(), [&expected_pcs](const NoteEvent& note) {
              return expected_pcs.count(note.pitch % 12) == 1;
            });
        EXPECT_FALSE(all_dim7)
            << "seed " << seed << " total " << total << " major bar " << bar
            << " unexpectedly consists solely of dim7 tones (plan should be unchanged)";
      }
    }
  }
}

// A short Dramaticus form (free_bars < 12) uses no cascade layout, so it carries
// no dim7 sweep bar and still validates in minor mode.
TEST(FormSectionalTest, DramaticusShortFormHasNoDim7Sweep) {
  for (std::uint32_t seed : {4u, 8u, 12u}) {
    const std::uint16_t total = 16;  // free_bars == 6 (< 12): no cascade.
    ASSERT_LT(freeBarsFor(total), 12);
    const HarnessFixture fx = buildFixture(FormType::ToccataAndFugue, seed, true, total);
    const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
    ASSERT_TRUE(r.validation.failures.empty()) << "seed " << seed;

    const int free_bars = freeBarsFor(total);
    for (int bar = 0; bar < free_bars; ++bar) {
      const std::vector<NoteEvent> notes = barVoiceNotes(r.notes, bar, 0);
      // The sweep signature is a running V0 bar (>= 16 short notes) built solely
      // from dim7 tones; a chord block's two/three triad tones are excluded by
      // the count so a triad that happens to be a dim7 subset is not mistaken
      // for a sweep.
      const std::set<int> expected_pcs =
          dim7PitchClasses(fx.harmony, static_cast<Tick>(bar) * kTicksPerBar);
      const bool sweep_signature =
          notes.size() >= 16 &&
          std::all_of(notes.begin(), notes.end(), [&expected_pcs](const NoteEvent& note) {
            return expected_pcs.count(note.pitch % 12) == 1;
          });
      EXPECT_FALSE(sweep_signature)
          << "seed " << seed << " short-form bar " << bar << " is a dim7 sweep (should not exist)";
    }
  }
}

// The minor sweep must never introduce a validation failure across the archetype
// sweep in both modes (seeds 1..12 cover every seed % 4).
TEST(FormSectionalTest, ToccataDim7SweepValidatesAcrossSeedsBothModes) {
  for (std::uint32_t seed = 1; seed <= 12; ++seed) {
    for (bool minor : {false, true}) {
      for (std::uint16_t total : {std::uint16_t{32}, std::uint16_t{64}}) {
        const HarnessFixture fx = buildFixture(FormType::ToccataAndFugue, seed, minor, total);
        const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
        EXPECT_TRUE(r.validation.failures.empty())
            << "toccata seed " << seed << (minor ? " minor" : " major") << " total " << total
            << " first failure="
            << (r.validation.failures.empty() ? "" : r.validation.failures.front().rule_id);
      }
    }
  }
}

// The fantasia's free section never thins to a single sounding voice: a Free
// section's opening gesture runs and falls silent, and the middle voice answers
// under its tail rather than leaving the pedal alone. Sampled at the sixteenth
// over every rotation of the section styles.
TEST(FormSectionalTest, FantasiaFreeSectionNeverSoundsOneVoiceAlone) {
  for (bool minor : {false, true}) {
    for (std::uint32_t seed = 1; seed <= 8; ++seed) {
      for (std::uint16_t bars : {std::uint16_t{32}, std::uint16_t{64}}) {
        const HarnessFixture fx = buildFixture(FormType::FantasiaAndFugue, seed, minor, bars);
        const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
        ASSERT_TRUE(r.validation.failures.empty())
            << "seed " << seed << " first=" << r.validation.failures.front().rule_id;
        const Tick free_end = static_cast<Tick>(freeBarsFor(bars)) * kBar;
        for (Tick tick = 0; tick < free_end; tick += kTicksPerBeat / 4) {
          std::set<VoiceId> sounding;
          for (const NoteEvent& note : r.notes) {
            if (note.start_tick <= tick && tick < note.start_tick + note.duration)
              sounding.insert(note.voice);
          }
          EXPECT_GE(sounding.size(), 2u) << (minor ? "minor" : "major") << " seed " << seed
                                         << " bars " << bars << " tick " << tick;
        }
      }
    }
  }
}

}  // namespace bach::composer
