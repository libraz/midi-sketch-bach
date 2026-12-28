// Deterministic ornament post-pass (composer/ornament_pass.h) tests.
//
// Covers the opt-in ornament pass contract:
//   * Determinism: same inputs -> byte-identical ornamented output.
//   * Exempt voices and non-candidate notes are left untouched.
//   * Trill / mordent subdivisions sum exactly to the original duration
//     (total piece duration is preserved).
//   * Nachschlag shape: a trill ends lower-neighbour -> main.
//   * A cadence trill is present in the last two bars even at density 0.
//   * The density matrix (character x instrument) clamps to [0, 2].
//   * notes / tracks / provenance stay consistent and index-parallel.
//   * Minor-mode neighbours never form an augmented 2nd.
//   * Full pipeline: build a form fixture, run the Composer, ornament, then
//     RE-RUN the Validator and confirm it still reports Ok.

#include "composer/ornament_pass.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "composer/composer.h"
#include "composer/form_director.h"
#include "composer/harmonic_plan.h"
#include "composer/harness_fixture.h"
#include "composer/provenance.h"
#include "composer/renderer.h"
#include "composer/suspension_declaration.h"
#include "composer/validator.h"
#include "composer/voice_onset_index.h"
#include "core/basic_types.h"
#include "core/pitch_utils.h"
#include "product_gate_test_util.h"

namespace bach::composer {
namespace {

NoteEvent makeNote(Tick start, Tick dur, std::uint8_t pitch, VoiceId voice) {
  NoteEvent n;
  n.start_tick = start;
  n.duration = dur;
  n.pitch = pitch;
  n.voice = voice;
  n.velocity = 80;
  n.source = BachNoteSource::Unknown;
  return n;
}

NoteProvenance composeProv(VoiceId /*voice*/) {
  NoteProvenance p;
  p.source = NoteSource::Compose;
  p.voice_intent = VoiceIntent::SequentialCounterline;
  return p;
}

// Build a two-voice ComposeResult: V0 melody of quarter/half notes over the C
// major scale, V1 a clean low bass (whole notes) so V0 is never the bass.
ComposeResult twoVoiceFixture(int bars) {
  ComposeResult result;
  for (int bar = 0; bar < bars; ++bar) {
    // V1 bass: one whole note per bar (root C2 = 36).
    result.notes.push_back(makeNote(barToTick(bar), kTicksPerBar, 36, 1));
    result.provenance.push_back(composeProv(1));
    // V0 melody: four quarter notes per bar on diatonic tones above the bass.
    const std::uint8_t scale[4] = {72, 74, 76, 77};
    for (int beat = 0; beat < 4; ++beat) {
      result.notes.push_back(
          makeNote(barToTick(bar) + beat * kTicksPerBeat, kTicksPerBeat, scale[beat], 0));
      result.provenance.push_back(composeProv(0));
    }
  }
  result.tracks = Renderer{}.render(result.notes);
  return result;
}

// Explicit empty declaration list for pieces that declare no suspensions.
const std::vector<SuspensionPattern> kNoSuspensions;

OrnamentParams baseParams() {
  OrnamentParams p;
  p.character = SubjectCharacter::Playful;  // ornament_density 2.
  p.instrument = InstrumentType::Organ;     // unchanged.
  p.mode = detail::Mode::Major;
  p.seed = 7;
  p.ticks_per_bar = kTicksPerBar;
  return p;
}

// Sum of all note durations per voice — used to confirm an ornamented note's
// sub-notes exactly cover the original span.
Tick voiceCoverage(const std::vector<NoteEvent>& notes, VoiceId voice) {
  Tick sum = 0;
  for (const auto& n : notes)
    if (n.voice == voice)
      sum += n.duration;
  return sum;
}

bool noOrnamentSourceNotes(const ComposeResult& r) {
  for (const auto& n : r.notes)
    if (n.source == BachNoteSource::Ornament)
      return false;
  return true;
}

std::size_t ornamentNoteCount(const ComposeResult& r) {
  std::size_t count = 0;
  for (const auto& n : r.notes)
    if (n.source == BachNoteSource::Ornament)
      ++count;
  return count;
}

}  // namespace

// --- Determinism -----------------------------------------------------------

TEST(OrnamentPassTest, DeterministicForSameInputs) {
  ComposeResult a = twoVoiceFixture(8);
  ComposeResult b = twoVoiceFixture(8);
  applyOrnamentPass(a, baseParams(), kNoSuspensions);
  applyOrnamentPass(b, baseParams(), kNoSuspensions);

  ASSERT_EQ(a.notes.size(), b.notes.size());
  for (std::size_t i = 0; i < a.notes.size(); ++i) {
    EXPECT_EQ(a.notes[i].start_tick, b.notes[i].start_tick) << "note " << i;
    EXPECT_EQ(a.notes[i].duration, b.notes[i].duration) << "note " << i;
    EXPECT_EQ(a.notes[i].pitch, b.notes[i].pitch) << "note " << i;
    EXPECT_EQ(a.notes[i].voice, b.notes[i].voice) << "note " << i;
  }
}

// Every note field, provenance source and track must survive a second pass.
void expectSameResult(const ComposeResult& lhs, const ComposeResult& rhs) {
  ASSERT_EQ(lhs.notes.size(), rhs.notes.size());
  ASSERT_EQ(lhs.provenance.size(), rhs.provenance.size());
  for (std::size_t idx = 0; idx < lhs.notes.size(); ++idx) {
    EXPECT_EQ(lhs.notes[idx].start_tick, rhs.notes[idx].start_tick) << "note " << idx;
    EXPECT_EQ(lhs.notes[idx].duration, rhs.notes[idx].duration) << "note " << idx;
    EXPECT_EQ(lhs.notes[idx].pitch, rhs.notes[idx].pitch) << "note " << idx;
    EXPECT_EQ(lhs.notes[idx].voice, rhs.notes[idx].voice) << "note " << idx;
    EXPECT_EQ(lhs.notes[idx].source, rhs.notes[idx].source) << "note " << idx;
    EXPECT_EQ(lhs.provenance[idx].source, rhs.provenance[idx].source) << "note " << idx;
    EXPECT_EQ(lhs.provenance[idx].voice_intent, rhs.provenance[idx].voice_intent) << "note " << idx;
  }
  ASSERT_EQ(lhs.tracks.size(), rhs.tracks.size());
  for (std::size_t trk = 0; trk < lhs.tracks.size(); ++trk) {
    ASSERT_EQ(lhs.tracks[trk].notes.size(), rhs.tracks[trk].notes.size()) << "track " << trk;
    for (std::size_t idx = 0; idx < lhs.tracks[trk].notes.size(); ++idx) {
      EXPECT_EQ(lhs.tracks[trk].notes[idx].start_tick, rhs.tracks[trk].notes[idx].start_tick);
      EXPECT_EQ(lhs.tracks[trk].notes[idx].pitch, rhs.tracks[trk].notes[idx].pitch);
    }
  }
}

TEST(OrnamentPassTest, IdempotentSecondApplicationIsNoOp) {
  ComposeResult r = twoVoiceFixture(8);
  applyOrnamentPass(r, baseParams(), kNoSuspensions);
  ASSERT_GT(ornamentNoteCount(r), 0u);
  const ComposeResult once = r;
  applyOrnamentPass(r, baseParams(), kNoSuspensions);
  expectSameResult(once, r);
}

TEST(OrnamentPassTest, IdempotentOnShippedForms) {
  for (const FormType form : {FormType::Fugue, FormType::TrioSonata, FormType::Passacaglia}) {
    ComposeRequest req;
    req.form = form;
    req.character = SubjectCharacter::Playful;
    req.seed = 1;
    HarnessFixture fx;
    ASSERT_EQ(buildFormFixture(req, &fx), FormDirectorStatus::Ok);
    ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
    OrnamentParams params;
    params.character = req.character;
    params.instrument = defaultInstrumentForForm(form);
    params.seed = req.seed;
    Tick end = 0;
    for (const NoteEvent& note : r.notes)
      end = std::max(end, note.start_tick + note.duration);
    resolveFixtureOrnamentContext(fx, form, end, &params);
    applyOrnamentPass(r, params, fx.material.suspension_patterns);
    ASSERT_GT(ornamentNoteCount(r), 0u) << formTypeToString(form);
    const ComposeResult once = r;
    applyOrnamentPass(r, params, fx.material.suspension_patterns);
    expectSameResult(once, r);
  }
}

// --- Exempt voices ---------------------------------------------------------

TEST(OrnamentPassTest, ExemptVoiceIsNeverOrnamented) {
  ComposeResult r = twoVoiceFixture(8);
  OrnamentParams p = baseParams();
  p.exempt_voices = {0};  // exempt the melody voice entirely.
  applyOrnamentPass(r, p, kNoSuspensions);

  for (const auto& n : r.notes) {
    if (n.voice == 0)
      EXPECT_NE(n.source, BachNoteSource::Ornament);
  }
}

TEST(OrnamentPassTest, DeclaredSuspensionNotesAreNeverOrnamented) {
  ComposeResult r = twoVoiceFixture(8);
  std::vector<NoteEvent> before;
  for (std::size_t i = 0; i < r.notes.size(); ++i) {
    if (r.notes[i].voice != 0)
      continue;
    r.provenance[i].satisfied_rules = ruleBitMask(RuleBit::SuspensionPrepared);
    before.push_back(r.notes[i]);
  }

  applyOrnamentPass(r, baseParams(), kNoSuspensions);

  std::vector<NoteEvent> after;
  for (const NoteEvent& note : r.notes) {
    if (note.voice == 0)
      after.push_back(note);
  }
  ASSERT_EQ(after.size(), before.size());
  for (std::size_t i = 0; i < before.size(); ++i) {
    EXPECT_EQ(after[i].start_tick, before[i].start_tick);
    EXPECT_EQ(after[i].duration, before[i].duration);
    EXPECT_EQ(after[i].pitch, before[i].pitch);
    EXPECT_NE(after[i].source, BachNoteSource::Ornament);
  }
}

TEST(OrnamentPassTest, DeclaredSuspensionSpanIsNeverOrnamentedWithoutBits) {
  ComposeResult r = twoVoiceFixture(8);
  std::vector<NoteEvent> before;
  Tick last_onset = 0;
  for (const NoteEvent& note : r.notes) {
    if (note.voice != 0)
      continue;
    before.push_back(note);
    last_onset = std::max(last_onset, note.start_tick);
  }
  // The declaration alone protects every voice-0 note from the first onset through
  // the resolution onset; none carries a suspension bit.
  std::vector<SuspensionPattern> patterns = {
      {SuspensionType::Sus4_3, 0, last_onset / 2 + 1, last_onset, 67, 67, 65, 0}};
  applyOrnamentPass(r, baseParams(), patterns);

  std::vector<NoteEvent> after;
  for (const NoteEvent& note : r.notes) {
    if (note.voice == 0)
      after.push_back(note);
  }
  ASSERT_EQ(after.size(), before.size());
  for (std::size_t i = 0; i < before.size(); ++i) {
    EXPECT_EQ(after[i].start_tick, before[i].start_tick);
    EXPECT_NE(after[i].source, BachNoteSource::Ornament);
  }
}

namespace {

// Melody half notes on every downbeat over a bass that ties D3 across each even bar line
// from bar 2 to bar 12 and resolves to C3 on beat 2: a 2-3 whose ninth and third are
// measured against the half note, the tone a Noble downbeat turn decorates.
ComposeResult bassSuspensionFixture(std::vector<SuspensionPattern>* patterns) {
  constexpr int kBars = 16;
  const auto declared = [](int bar) { return bar >= 2 && bar <= 12 && bar % 2 == 0; };
  ComposeResult result;
  const auto push = [&](Tick start, Tick dur, std::uint8_t pitch, VoiceId voice) {
    result.notes.push_back(makeNote(start, dur, pitch, voice));
    result.provenance.push_back(composeProv(voice));
  };
  for (int bar = 0; bar < kBars; ++bar) {
    const Tick head = barToTick(bar);
    if (declared(bar)) {
      push(head + kTicksPerBeat, kTicksPerBar - kTicksPerBeat, 48, 1);
    } else if (declared(bar + 1)) {
      push(head, 3 * kTicksPerBeat, 36, 1);
      push(head + 3 * kTicksPerBeat, 2 * kTicksPerBeat, 50, 1);
      patterns->push_back({SuspensionType::Sus2_3, head + 3 * kTicksPerBeat, head + kTicksPerBar,
                           head + kTicksPerBar + kTicksPerBeat, 50, 50, 48, 1});
    } else {
      push(head, kTicksPerBar, 36, 1);
    }
    push(head, 2 * kTicksPerBeat, 76, 0);
    push(head + 2 * kTicksPerBeat, kTicksPerBeat, 72, 0);
    push(head + 3 * kTicksPerBeat, kTicksPerBeat, 74, 0);
  }
  std::stable_sort(
      result.notes.begin(), result.notes.end(),
      [](const NoteEvent& lhs, const NoteEvent& rhs) { return lhs.start_tick < rhs.start_tick; });
  result.tracks = Renderer{}.render(result.notes);
  return result;
}

// The declared suspension as the Validator reads it from `notes`.
DeclaredSuspensionReading readSuspension(const std::vector<NoteEvent>& notes,
                                         const SuspensionPattern& pattern) {
  const VoiceOnsetIndex index(notes);
  const auto lowest = [&](Tick tick) {
    return lowestOtherSoundingPitch(
        index.activeVoices(), pattern.voice, tick,
        [&](VoiceId voice, Tick at) { return index.pitchAt(voice, at); });
  };
  DeclaredSuspensionReading reading;
  reading.preparation_tick = pattern.preparation_tick;
  reading.suspension_tick = pattern.suspension_tick;
  reading.resolution_tick = pattern.resolution_tick;
  reading.held_pitch = index.pitchAt(pattern.voice, pattern.suspension_tick);
  reading.resolution_pitch = index.pitchAt(pattern.voice, pattern.resolution_tick);
  reading.lowest_other_at_preparation = lowest(pattern.preparation_tick);
  reading.lowest_other_at_suspension = lowest(pattern.suspension_tick);
  reading.lowest_other_at_resolution = lowest(pattern.resolution_tick);
  return reading;
}

}  // namespace

TEST(OrnamentPassTest, DeclaredSuspensionMeasuringToneStaysPlain) {
  bool measuring_tone_decorable = false;
  for (std::uint32_t seed = 1; seed <= 16; ++seed) {
    OrnamentParams params = baseParams();
    params.character = SubjectCharacter::Noble;
    params.seed = seed;

    std::vector<SuspensionPattern> patterns;
    ComposeResult undeclared = bassSuspensionFixture(&patterns);
    applyOrnamentPass(undeclared, params, kNoSuspensions);
    for (const SuspensionPattern& pattern : patterns) {
      for (const NoteEvent& note : undeclared.notes) {
        measuring_tone_decorable = measuring_tone_decorable ||
                                   (note.voice == 0 && note.source == BachNoteSource::Ornament &&
                                    note.start_tick == pattern.suspension_tick && note.pitch != 76);
      }
    }

    patterns.clear();
    ComposeResult shipped = bassSuspensionFixture(&patterns);
    const std::vector<NoteEvent> composed = shipped.notes;
    applyOrnamentPass(shipped, params, patterns);
    for (const SuspensionPattern& pattern : patterns) {
      const DeclaredSuspensionReading before = readSuspension(composed, pattern);
      const DeclaredSuspensionReading after = readSuspension(shipped.notes, pattern);
      const std::string at =
          "seed " + std::to_string(seed) + " tick " + std::to_string(pattern.suspension_tick);
      EXPECT_TRUE(declaredSuspensionIntervals(before, SuspensionType::Sus2_3)) << at;
      EXPECT_TRUE(declaredSuspensionIntervals(after, SuspensionType::Sus2_3)) << at;
      EXPECT_EQ(after.lowest_other_at_preparation, before.lowest_other_at_preparation) << at;
      EXPECT_EQ(after.lowest_other_at_suspension, before.lowest_other_at_suspension) << at;
      EXPECT_EQ(after.lowest_other_at_resolution, before.lowest_other_at_resolution) << at;
    }
  }
  EXPECT_TRUE(measuring_tone_decorable) << "no seed decorates the measuring tone undeclared";
}

TEST(OrnamentPassTest, DeclaredCadenceResolutionOnsetStaysPlain) {
  ComposeResult result = twoVoiceFixture(8);
  HarmonicPlan plan;
  plan.cadences.push_back({barToTick(6), CadenceType::ImperfectAuthentic});
  OrnamentParams params = baseParams();
  params.harmonic_plan = &plan;

  applyOrnamentPass(result, params, kNoSuspensions);

  std::vector<std::size_t> resolution_notes;
  for (std::size_t i = 0; i < result.notes.size(); ++i) {
    if (result.notes[i].voice == 0 && result.notes[i].start_tick == barToTick(6))
      resolution_notes.push_back(i);
  }
  ASSERT_EQ(resolution_notes.size(), 1u);
  const std::size_t index = resolution_notes.front();
  EXPECT_EQ(result.notes[index].pitch, 72);
  EXPECT_EQ(result.notes[index].duration, kTicksPerBeat);
  EXPECT_EQ(result.provenance[index].source, NoteSource::Compose);
}

// --- Non-candidate notes (bass) --------------------------------------------

TEST(OrnamentPassTest, LowestVoiceStaysClean) {
  ComposeResult r = twoVoiceFixture(8);
  applyOrnamentPass(r, baseParams(), kNoSuspensions);
  for (const auto& n : r.notes) {
    if (n.voice == 1)  // the bass voice.
      EXPECT_NE(n.source, BachNoteSource::Ornament);
  }
}

// --- Duration preservation -------------------------------------------------

TEST(OrnamentPassTest, TotalDurationPerVoicePreserved) {
  ComposeResult before = twoVoiceFixture(8);
  const Tick v0_before = voiceCoverage(before.notes, 0);
  const Tick v1_before = voiceCoverage(before.notes, 1);

  ComposeResult after = twoVoiceFixture(8);
  applyOrnamentPass(after, baseParams(), kNoSuspensions);

  EXPECT_EQ(voiceCoverage(after.notes, 0), v0_before);
  EXPECT_EQ(voiceCoverage(after.notes, 1), v1_before);
}

// --- Trill shape: upper-note start + Nachschlag ------------------------------

namespace {

// Collect one voice's notes in list order (the pass keeps onset order per voice).
std::vector<NoteEvent> voiceNotes(const ComposeResult& r, VoiceId voice) {
  std::vector<NoteEvent> out;
  for (const auto& n : r.notes)
    if (n.voice == voice)
      out.push_back(n);
  return out;
}

// Locate the first contiguous ornament run of length >= min_len in `notes`.
// Returns {begin, end} indices, or {0, 0} when none exists.
std::pair<std::size_t, std::size_t> firstOrnamentRun(const std::vector<NoteEvent>& notes,
                                                     std::size_t min_len) {
  for (std::size_t i = 0; i < notes.size(); ++i) {
    if (notes[i].source != BachNoteSource::Ornament)
      continue;
    std::size_t j = i;
    while (j < notes.size() && notes[j].source == BachNoteSource::Ornament &&
           (j == i || notes[j].start_tick == notes[j - 1].start_tick + notes[j - 1].duration))
      ++j;
    if (j - i >= min_len)
      return {i, j};
    i = j - 1;
  }
  return {0, 0};
}

}  // namespace

TEST(OrnamentPassTest, TrillStartsOnUpperAndEndsWithLowerNeighbourThenMain) {
  ComposeResult r = twoVoiceFixture(8);
  applyOrnamentPass(r, baseParams(), kNoSuspensions);

  ASSERT_GT(ornamentNoteCount(r), 0u);
  const std::vector<NoteEvent> v0 = voiceNotes(r, 0);
  const auto [i, j] = firstOrnamentRun(v0, 4);
  ASSERT_LT(i, j) << "no trill run found to validate the trill shape";

  const auto& first = v0[i];
  const auto& penult = v0[j - 2];
  const auto& last = v0[j - 1];
  // The final tone is the main tone; the run opens on its upper auxiliary
  // (a diatonic step above the main tone).
  EXPECT_GT(first.pitch, last.pitch) << "trill must start on the upper auxiliary";
  EXPECT_LE(first.pitch - last.pitch, 2) << "upper auxiliary must be a diatonic step";
  EXPECT_LT(penult.pitch, last.pitch) << "Nachschlag lower neighbour before main";
}

// --- Final-note protection ---------------------------------------------------

// The last attack of every voice is the resolution tone: it must stay one
// plain note at every density, even when it sits on the most tempting trill
// site (a strong-beat long note inside the cadence window).
TEST(OrnamentPassTest, FinalNotePerVoiceNeverOrnamented) {
  for (auto character :
       {SubjectCharacter::Severe, SubjectCharacter::Noble, SubjectCharacter::Playful}) {
    ComposeResult r;
    for (int bar = 0; bar < 8; ++bar) {
      r.notes.push_back(makeNote(barToTick(bar), kTicksPerBar, 36, 1));
      r.provenance.push_back(composeProv(1));
    }
    const std::uint8_t scale[4] = {72, 74, 76, 77};
    for (int bar = 0; bar < 7; ++bar) {
      for (int beat = 0; beat < 4; ++beat) {
        r.notes.push_back(
            makeNote(barToTick(bar) + beat * kTicksPerBeat, kTicksPerBeat, scale[beat], 0));
        r.provenance.push_back(composeProv(0));
      }
    }
    // Final attack: a whole-note tonic on the last bar's downbeat.
    r.notes.push_back(makeNote(barToTick(7), kTicksPerBar, 72, 0));
    r.provenance.push_back(composeProv(0));
    r.tracks = Renderer{}.render(r.notes);

    OrnamentParams p = baseParams();
    p.character = character;
    applyOrnamentPass(r, p, kNoSuspensions);

    std::size_t final_attacks = 0;
    for (const auto& n : r.notes) {
      if (n.voice != 0 || n.start_tick < barToTick(7))
        continue;
      ++final_attacks;
      EXPECT_NE(n.source, BachNoteSource::Ornament) << "final note was ornamented";
      EXPECT_EQ(n.duration, kTicksPerBar) << "final note was subdivided";
    }
    EXPECT_EQ(final_attacks, 1u);
  }
}

// --- Long-trill openings: appuy / von-unten ----------------------------------

// Build an 8-bar fixture whose penultimate bar opens with a half-note trill
// site (strong beat inside the cadence window, not the voice's final attack).
ComposeResult longCadenceNoteFixture() {
  ComposeResult r;
  for (int bar = 0; bar < 8; ++bar) {
    r.notes.push_back(makeNote(barToTick(bar), kTicksPerBar, 36, 1));
    r.provenance.push_back(composeProv(1));
  }
  const std::uint8_t scale[4] = {72, 74, 76, 77};
  for (int bar = 0; bar < 6; ++bar) {
    for (int beat = 0; beat < 4; ++beat) {
      r.notes.push_back(
          makeNote(barToTick(bar) + beat * kTicksPerBeat, kTicksPerBeat, scale[beat], 0));
      r.provenance.push_back(composeProv(0));
    }
  }
  // Bar 6 (cadence window): half-note trill site, then two quarters.
  r.notes.push_back(makeNote(barToTick(6), kTicksPerBeat * 2, 74, 0));
  r.provenance.push_back(composeProv(0));
  r.notes.push_back(makeNote(barToTick(6) + kTicksPerBeat * 2, kTicksPerBeat, 74, 0));
  r.provenance.push_back(composeProv(0));
  r.notes.push_back(makeNote(barToTick(6) + kTicksPerBeat * 3, kTicksPerBeat, 71, 0));
  r.provenance.push_back(composeProv(0));
  // Bar 7: whole-note tonic (the protected final attack).
  r.notes.push_back(makeNote(barToTick(7), kTicksPerBar, 72, 0));
  r.provenance.push_back(composeProv(0));
  r.tracks = Renderer{}.render(r.notes);
  return r;
}

// A long cadence trill opens either with the held upper appoggiatura (appuy)
// or with the von-unten doppelt-cadence prefix; across a seed family BOTH
// openings must appear (the placement hash mixes them deterministically).
TEST(OrnamentPassTest, LongCadenceTrillMixesAppuyAndVonUntenOpenings) {
  bool saw_appuy = false;
  bool saw_von_unten = false;
  for (std::uint32_t seed = 1; seed <= 16; ++seed) {
    ComposeResult r = longCadenceNoteFixture();
    OrnamentParams p = baseParams();
    p.seed = seed;
    applyOrnamentPass(r, p, kNoSuspensions);

    // Collect the ornament run replacing the bar-6 half note (pitch 74).
    std::vector<NoteEvent> run;
    for (const auto& n : r.notes) {
      if (n.voice == 0 && n.source == BachNoteSource::Ornament && n.start_tick >= barToTick(6) &&
          n.start_tick < barToTick(6) + kTicksPerBeat * 2)
        run.push_back(n);
    }
    ASSERT_GE(run.size(), 4u) << "mandatory long cadence trill missing, seed " << seed;
    const auto& first = run.front();
    if (first.pitch > 74) {
      // Appuy: a HELD upper neighbour (longer than the alternation pacing).
      EXPECT_GE(first.duration, duration::kEighthNote) << "appuy opening not held, seed " << seed;
      saw_appuy = true;
    } else {
      // Von-unten: lower -> main two-note prefix at alternation pacing.
      ASSERT_GE(run.size(), 6u);
      EXPECT_LT(first.pitch, 74) << "seed " << seed;
      EXPECT_EQ(run[1].pitch, 74) << "von-unten prefix must step lower -> main, seed " << seed;
      saw_von_unten = true;
    }
    // Both openings share the Nachschlag tail: lower neighbour then main.
    EXPECT_LT(run[run.size() - 2].pitch, 74);
    EXPECT_EQ(run.back().pitch, 74);
  }
  EXPECT_TRUE(saw_appuy) << "appuy opening never selected across the seed family";
  EXPECT_TRUE(saw_von_unten) << "von-unten opening never selected across the seed family";
}

// A long note outside the cadence window always opens with the appuy: a single
// held upper-neighbour note of max(span/4, eighth) capped at a half note,
// followed by the alternation. Playful's interior inner trill carries the
// shape; the 2-bar note sits on an even non-boundary bar and the seed family
// guarantees at least one open gate.
TEST(OrnamentPassTest, LongNoteOpensWithHeldUpperAppoggiatura) {
  bool found = false;
  for (std::uint32_t seed = 1; seed <= 8 && !found; ++seed) {
    ComposeResult r;
    const int bars = 12;
    for (int bar = 0; bar < bars; ++bar) {
      r.notes.push_back(makeNote(barToTick(bar), kTicksPerBar, 36, 1));
      r.provenance.push_back(composeProv(1));
    }
    for (int bar = 0; bar < bars; ++bar) {
      if (bar == 4) {
        // Two-bar held note (bars 4-5) on an even, non-boundary downbeat.
        r.notes.push_back(makeNote(barToTick(4), kTicksPerBar * 2, 76, 0));
        r.provenance.push_back(composeProv(0));
        continue;
      }
      if (bar == 5)
        continue;  // covered by the held note.
      r.notes.push_back(makeNote(barToTick(bar), kTicksPerBeat * 2, 72, 0));
      r.provenance.push_back(composeProv(0));
      r.notes.push_back(makeNote(barToTick(bar) + kTicksPerBeat * 2, kTicksPerBeat * 2, 74, 0));
      r.provenance.push_back(composeProv(0));
    }
    r.tracks = Renderer{}.render(r.notes);

    OrnamentParams p = baseParams();  // Playful: density 2, interior inner trills.
    p.seed = seed;
    applyOrnamentPass(r, p, kNoSuspensions);

    std::vector<NoteEvent> run;
    for (const auto& n : r.notes) {
      if (n.voice == 0 && n.source == BachNoteSource::Ornament && n.start_tick >= barToTick(4) &&
          n.start_tick < barToTick(6))
        run.push_back(n);
    }
    if (run.size() < 4)
      continue;  // the generic gate was closed for this seed; try the next.
    found = true;

    // Appuy head: held upper neighbour, span/4 capped at a half note.
    const auto& head = run.front();
    EXPECT_EQ(head.pitch, 77) << "appuy must hold the upper neighbour";
    EXPECT_EQ(head.duration, duration::kHalfNote) << "appuy length = max(span/4, eighth) cap half";
    // The alternation resumes on the main tone and ends lower -> main.
    EXPECT_EQ(run[1].pitch, 76);
    EXPECT_LT(run[run.size() - 2].pitch, 76);
    EXPECT_EQ(run.back().pitch, 76);
  }
  EXPECT_TRUE(found) << "no inner-trill appuy opening fired across the seed family";
}

// --- Trill pacing follows tempo ----------------------------------------------

TEST(OrnamentPassTest, TrillPacingFollowsBpm) {
  for (const std::uint16_t bpm :
       {static_cast<std::uint16_t>(72), static_cast<std::uint16_t>(120)}) {
    ComposeResult r = twoVoiceFixture(8);
    OrnamentParams p = baseParams();
    p.bpm = bpm;
    applyOrnamentPass(r, p, kNoSuspensions);

    const std::vector<NoteEvent> v0 = voiceNotes(r, 0);
    const auto [i, j] = firstOrnamentRun(v0, 4);
    ASSERT_LT(i, j) << "no trill run found at bpm " << bpm;

    const Tick expected_sub = bpm <= 100 ? duration::kThirtySecondNote : duration::kSixteenthNote;
    // Every alternation tone except the remainder-absorbing final one runs at
    // the tempo-selected pacing.
    for (std::size_t k = i; k + 1 < j; ++k)
      EXPECT_EQ(v0[k].duration, expected_sub) << "bpm " << bpm << " slot " << (k - i);
  }
}

// --- New vocabulary: appoggiatura / turn / slide ------------------------------

namespace {

// 16-bar two-voice fixture whose phrase-boundary bars (3, 7, 11) open with a
// falling third (E -> C on the boundary downbeat): the appoggiatura's primary
// gap-fill site. Other bars walk quarters stepwise.
ComposeResult fallingThirdBoundaryFixture(Tick boundary_dur) {
  ComposeResult r;
  const int bars = 16;
  for (int bar = 0; bar < bars; ++bar) {
    r.notes.push_back(makeNote(barToTick(bar), kTicksPerBar, 36, 1));
    r.provenance.push_back(composeProv(1));
  }
  for (int bar = 0; bar < bars; ++bar) {
    if (bar % 4 == 3 && bar != bars - 1) {
      // Approach tone E ends the previous beat; boundary downbeat C takes the
      // configured duration, the rest of the bar holds another tone.
      r.notes.push_back(makeNote(barToTick(bar), boundary_dur, 72, 0));
      r.provenance.push_back(composeProv(0));
      if (boundary_dur < kTicksPerBar) {
        r.notes.push_back(
            makeNote(barToTick(bar) + boundary_dur, kTicksPerBar - boundary_dur, 74, 0));
        r.provenance.push_back(composeProv(0));
      }
      continue;
    }
    // Each plain bar ends on E (76), so a following boundary C is always
    // entered by a falling third.
    const std::uint8_t walk[4] = {74, 76, 77, 76};
    for (int beat = 0; beat < 4; ++beat) {
      r.notes.push_back(
          makeNote(barToTick(bar) + beat * kTicksPerBeat, kTicksPerBeat, walk[beat], 0));
      r.provenance.push_back(composeProv(0));
    }
  }
  r.tracks = Renderer{}.render(r.notes);
  return r;
}

}  // namespace

// The appoggiatura's primary site: a phrase-boundary strong-beat tone entered
// by a falling third. The lean takes the upper neighbour for HALF the value,
// then resolves to the main tone (two sub-notes, exact span coverage).
TEST(OrnamentPassTest, AppoggiaturaFillsFallingThirdGapAtPhraseBoundary) {
  bool found = false;
  for (std::uint32_t seed = 1; seed <= 16 && !found; ++seed) {
    ComposeResult r = fallingThirdBoundaryFixture(kTicksPerBeat);
    OrnamentParams p = baseParams();
    p.character = SubjectCharacter::Noble;  // density 1.
    p.seed = seed;
    applyOrnamentPass(r, p, kNoSuspensions);

    for (int bar : {3, 7, 11}) {
      std::vector<const NoteEvent*> group;
      for (const auto& n : r.notes) {
        if (n.voice == 0 && n.source == BachNoteSource::Ornament &&
            n.start_tick >= barToTick(bar) && n.start_tick < barToTick(bar) + kTicksPerBeat)
          group.push_back(&n);
      }
      if (group.size() == 2) {
        // Lean = upper neighbour (D over the C main tone), half the value.
        EXPECT_EQ(group[0]->pitch, 74);
        EXPECT_EQ(group[0]->duration, kTicksPerBeat / 2);
        EXPECT_EQ(group[1]->pitch, 72);
        EXPECT_EQ(group[1]->duration, kTicksPerBeat / 2);
        found = true;
      }
    }
  }
  EXPECT_TRUE(found) << "no falling-third appoggiatura fired across the seed family";
}

// The Explication's dotted rule: on a dotted value the lean takes two thirds.
TEST(OrnamentPassTest, DottedAppoggiaturaLeansTwoThirds) {
  constexpr Tick kDottedHalf = kTicksPerBeat * 3;
  bool found = false;
  for (std::uint32_t seed = 1; seed <= 16 && !found; ++seed) {
    ComposeResult r = fallingThirdBoundaryFixture(kDottedHalf);
    OrnamentParams p = baseParams();
    p.character = SubjectCharacter::Noble;
    p.seed = seed;
    applyOrnamentPass(r, p, kNoSuspensions);

    for (int bar : {3, 7, 11}) {
      std::vector<const NoteEvent*> group;
      for (const auto& n : r.notes) {
        if (n.voice == 0 && n.source == BachNoteSource::Ornament &&
            n.start_tick >= barToTick(bar) && n.start_tick < barToTick(bar) + kDottedHalf)
          group.push_back(&n);
      }
      if (group.size() == 2 && group[0]->pitch == 74) {
        EXPECT_EQ(group[0]->duration, kDottedHalf * 2 / 3) << "dotted lean must take two thirds";
        EXPECT_EQ(group[1]->duration, kDottedHalf / 3);
        EXPECT_EQ(group[1]->pitch, 72);
        found = true;
      }
    }
  }
  EXPECT_TRUE(found) << "no dotted appoggiatura fired across the seed family";
}

// A turn decorates an isolated mid-phrase tone (longer than its predecessor):
// upper - main - lower in 32nds, then the held main tone, covering the span.
TEST(OrnamentPassTest, TurnAnimatesIsolatedMidPhraseLongNote) {
  bool found = false;
  for (std::uint32_t seed = 1; seed <= 16 && !found; ++seed) {
    ComposeResult r;
    const int bars = 16;
    for (int bar = 0; bar < bars; ++bar) {
      r.notes.push_back(makeNote(barToTick(bar), kTicksPerBar, 36, 1));
      r.provenance.push_back(composeProv(1));
    }
    for (int bar = 0; bar < bars; ++bar) {
      // Two eighths then an isolated half note mid-bar (beat 2): the half is
      // longer than its eighth-note predecessor, off the downbeat, and away
      // from phrase boundaries on even bars.
      r.notes.push_back(makeNote(barToTick(bar), kTicksPerBeat / 2, 72, 0));
      r.provenance.push_back(composeProv(0));
      r.notes.push_back(makeNote(barToTick(bar) + kTicksPerBeat / 2, kTicksPerBeat / 2, 74, 0));
      r.provenance.push_back(composeProv(0));
      r.notes.push_back(makeNote(barToTick(bar) + kTicksPerBeat, kTicksPerBeat * 2, 76, 0));
      r.provenance.push_back(composeProv(0));
      r.notes.push_back(makeNote(barToTick(bar) + kTicksPerBeat * 3, kTicksPerBeat, 74, 0));
      r.provenance.push_back(composeProv(0));
    }
    r.tracks = Renderer{}.render(r.notes);

    OrnamentParams p = baseParams();
    p.character = SubjectCharacter::Noble;  // density 1.
    p.seed = seed;
    applyOrnamentPass(r, p, kNoSuspensions);

    for (int bar = 0; bar < 13; ++bar) {
      if (bar % 4 == 3)
        continue;  // phrase boundaries excluded from the turn site.
      std::vector<const NoteEvent*> group;
      for (const auto& n : r.notes) {
        if (n.voice == 0 && n.source == BachNoteSource::Ornament &&
            n.start_tick >= barToTick(bar) + kTicksPerBeat &&
            n.start_tick < barToTick(bar) + kTicksPerBeat * 3)
          group.push_back(&n);
      }
      if (group.size() == 4) {
        EXPECT_EQ(group[0]->pitch, 77) << "turn opens on the upper neighbour";
        EXPECT_EQ(group[1]->pitch, 76);
        EXPECT_EQ(group[2]->pitch, 74) << "turn dips to the lower neighbour";
        EXPECT_EQ(group[3]->pitch, 76);
        EXPECT_EQ(group[0]->duration, duration::kThirtySecondNote);
        Tick covered = 0;
        for (const auto* n : group)
          covered += n->duration;
        EXPECT_EQ(covered, kTicksPerBeat * 2) << "turn must cover the span exactly";
        found = true;
        break;
      }
    }
  }
  EXPECT_TRUE(found) << "no turn fired across the seed family";
}

// A slide fills the gap under a tone entered by a rising leap of a fourth or
// more: two rising 32nds from the diatonic third below, then the held main.
TEST(OrnamentPassTest, SlideFillsRisingLeapArrival) {
  bool found = false;
  for (std::uint32_t seed = 1; seed <= 16 && !found; ++seed) {
    ComposeResult r;
    const int bars = 16;
    for (int bar = 0; bar < bars; ++bar) {
      r.notes.push_back(makeNote(barToTick(bar), kTicksPerBar, 36, 1));
      r.provenance.push_back(composeProv(1));
    }
    for (int bar = 0; bar < bars; ++bar) {
      // Quarter C, then a rising fifth to a half-note G mid-bar, then back.
      r.notes.push_back(makeNote(barToTick(bar), kTicksPerBeat, 72, 0));
      r.provenance.push_back(composeProv(0));
      r.notes.push_back(makeNote(barToTick(bar) + kTicksPerBeat, kTicksPerBeat * 2, 79, 0));
      r.provenance.push_back(composeProv(0));
      r.notes.push_back(makeNote(barToTick(bar) + kTicksPerBeat * 3, kTicksPerBeat, 76, 0));
      r.provenance.push_back(composeProv(0));
    }
    r.tracks = Renderer{}.render(r.notes);

    OrnamentParams p = baseParams();  // Playful: the slide belongs to its vocabulary.
    p.seed = seed;
    applyOrnamentPass(r, p, kNoSuspensions);

    for (int bar = 0; bar < 13; ++bar) {
      std::vector<const NoteEvent*> group;
      for (const auto& n : r.notes) {
        if (n.voice == 0 && n.source == BachNoteSource::Ornament &&
            n.start_tick >= barToTick(bar) + kTicksPerBeat &&
            n.start_tick < barToTick(bar) + kTicksPerBeat * 3)
          group.push_back(&n);
      }
      if (group.size() == 3) {
        EXPECT_EQ(group[0]->pitch, 76) << "slide starts a diatonic third below";
        EXPECT_EQ(group[1]->pitch, 77) << "slide steps up through the second below";
        EXPECT_EQ(group[2]->pitch, 79) << "slide resolves into the arrival tone";
        EXPECT_EQ(group[0]->duration, duration::kThirtySecondNote);
        EXPECT_EQ(group[1]->duration, duration::kThirtySecondNote);
        Tick covered = 0;
        for (const auto* n : group)
          covered += n->duration;
        EXPECT_EQ(covered, kTicksPerBeat * 2) << "slide must cover the span exactly";
        found = true;
        break;
      }
    }
  }
  EXPECT_TRUE(found) << "no slide fired across the seed family";
}

// Two lines that strike together, rest, and strike together again: the upper one from 71
// to 76, the bass from 47 to `bass_arrival`. Counts the slides the pass puts under the 76s.
int slidesIntoArrivals(int bass_arrival, Tick gap) {
  int slides = 0;
  for (std::uint32_t seed = 1; seed <= 16; ++seed) {
    ComposeResult r;
    for (int phrase = 0; phrase < 4; ++phrase) {
      const Tick start = barToTick(4 * phrase);
      for (const NoteEvent& note :
           {makeNote(start, kTicksPerBeat, 71, 0), makeNote(start, kTicksPerBeat, 47, 1),
            makeNote(start + gap, kTicksPerBeat * 2, 76, 0),
            makeNote(start + gap, kTicksPerBeat * 2, static_cast<std::uint8_t>(bass_arrival), 1)}) {
        r.notes.push_back(note);
        r.provenance.push_back(composeProv(note.voice));
      }
    }
    r.tracks = Renderer{}.render(r.notes);
    OrnamentParams p = baseParams();  // Playful: the slide belongs to its vocabulary.
    p.seed = seed;
    applyOrnamentPass(r, p, kNoSuspensions);
    for (const NoteEvent& note : r.notes) {
      slides += note.voice == 0 && note.source == BachNoteSource::Ornament && note.pitch == 72 &&
                        note.start_tick % barToTick(4) == gap
                    ? 1
                    : 0;
    }
  }
  return slides;
}

// The slide under 76 opens on 72, so 71 -> 72 over a bass 47 -> 48 is a parallel octave the
// written 71 -> 76 does not form. The rest between the strikes does not hide it.
TEST(OrnamentPassTest, SlideFormsNoParallelAcrossARest) {
  EXPECT_EQ(slidesIntoArrivals(/*bass_arrival=*/48, /*gap=*/kTicksPerBeat * 2), 0);
  EXPECT_GT(slidesIntoArrivals(/*bass_arrival=*/45, /*gap=*/kTicksPerBeat * 2), 0);
}

// Lines silent for two bars or longer are heard as new entries, and the slide stands.
TEST(OrnamentPassTest, SlideAfterALongRestAnswersForNoParallel) {
  EXPECT_EQ(slidesIntoArrivals(/*bass_arrival=*/48, /*gap=*/kTicksPerBar * 2), 0);
  EXPECT_GT(slidesIntoArrivals(/*bass_arrival=*/48, /*gap=*/kTicksPerBar * 2 + kTicksPerBeat), 0);
}

// Upper-line ornament tones of a C major piece in half notes 76 and 72 over a held `bass`.
std::vector<NoteEvent> ornamentsOverHeldBass(std::uint8_t bass) {
  HarmonicPlan plan;
  std::vector<NoteEvent> tones;
  for (std::uint32_t seed = 1; seed <= 16; ++seed) {
    ComposeResult r;
    for (int bar = 0; bar < 16; ++bar) {
      for (const NoteEvent& note :
           {makeNote(barToTick(bar), kTicksPerBar, bass, 1),
            makeNote(barToTick(bar), kTicksPerBeat * 2, 76, 0),
            makeNote(barToTick(bar) + kTicksPerBeat * 2, kTicksPerBeat * 2, 72, 0)}) {
        r.notes.push_back(note);
        r.provenance.push_back(composeProv(note.voice));
      }
    }
    r.tracks = Renderer{}.render(r.notes);
    OrnamentParams p = baseParams();
    p.character = SubjectCharacter::Noble;  // turns on the half notes.
    p.harmonic_plan = &plan;
    p.seed = seed;
    applyOrnamentPass(r, p, kNoSuspensions);
    for (const NoteEvent& note : r.notes) {
      if (note.voice == 0 && note.source == BachNoteSource::Ornament)
        tones.push_back(note);
    }
  }
  return tones;
}

int countPitch(const std::vector<NoteEvent>& tones, int pitch) {
  return static_cast<int>(std::count_if(tones.begin(), tones.end(), [&](const NoteEvent& note) {
    return static_cast<int>(note.pitch) == pitch;
  }));
}

// A turn on 76 takes F natural above it, or F sharp where the bass holds F sharp.
TEST(OrnamentPassTest, AuxiliaryTakesTheInflectionAnotherVoiceSounds) {
  const std::vector<NoteEvent> over_natural = ornamentsOverHeldBass(41);
  EXPECT_GT(countPitch(over_natural, 77), 0);
  EXPECT_EQ(countPitch(over_natural, 78), 0);
  const std::vector<NoteEvent> over_sharp = ornamentsOverHeldBass(42);
  EXPECT_EQ(countPitch(over_sharp, 77), 0);
  EXPECT_GT(countPitch(over_sharp, 78), 0);
}

// Over a held D sharp the auxiliary above 72 would have to be D sharp, an augmented
// second away, so 72 stays plain; the turn on 76 still reaches D sharp below it.
TEST(OrnamentPassTest, FigureWithNoAgreeingAuxiliaryIsNotPlaced) {
  const std::vector<NoteEvent> tones = ornamentsOverHeldBass(39);
  EXPECT_EQ(countPitch(tones, 74), 0);
  EXPECT_EQ(countPitch(tones, 72), 0);
  EXPECT_GT(countPitch(tones, 75), 0);
}

// Tones at `auxiliary` in the turns on `main` of a C minor line that goes on from it to
// `onward`, struck as `main` ends or `rest` ticks later, over a held `bass`. The line comes to
// `main` from `before`, or from `onward` when that is 0; the first bar, come to from nothing, is
// not read. A turn's tones are thirty-seconds; the trills of the cadence bars, slower, are left
// out.
int auxiliariesBefore(std::uint8_t main, std::uint8_t onward, Tick rest, std::uint8_t bass,
                      int auxiliary, std::uint8_t before = 0) {
  HarmonicPlan plan;
  plan.is_minor = true;
  int tones = 0;
  for (std::uint32_t seed = 1; seed <= 16; ++seed) {
    ComposeResult r;
    for (int bar = 0; bar < 16; ++bar) {
      const Tick onward_tick = barToTick(bar) + kTicksPerBeat * 2 + rest;
      const Tick last_beat = barToTick(bar + 1) - kTicksPerBeat;
      std::vector<NoteEvent> notes = {
          makeNote(barToTick(bar), kTicksPerBar, bass, 1),
          makeNote(barToTick(bar), kTicksPerBeat * 2, main, 0),
          makeNote(onward_tick, last_beat - onward_tick, onward, 0),
          makeNote(last_beat, kTicksPerBeat, before != 0 ? before : onward, 0)};
      for (const NoteEvent& note : notes) {
        if (note.duration == 0)
          continue;
        r.notes.push_back(note);
        r.provenance.push_back(composeProv(note.voice));
      }
    }
    r.tracks = Renderer{}.render(r.notes);
    OrnamentParams p = baseParams();
    p.character = SubjectCharacter::Noble;  // turns on the half notes.
    p.mode = detail::Mode::Minor;
    p.harmonic_plan = &plan;
    p.seed = seed;
    applyOrnamentPass(r, p, kNoSuspensions);
    tones += static_cast<int>(std::count_if(r.notes.begin(), r.notes.end(), [&](const auto& note) {
      return note.voice == 0 && note.source == BachNoteSource::Ornament &&
             note.start_tick >= kTicksPerBar &&
             note.start_tick % kTicksPerBar < kTicksPerBeat * 2 &&
             note.duration == duration::kThirtySecondNote &&
             static_cast<int>(note.pitch) == auxiliary;
    }));
  }
  return tones;
}

// E flat stands above 74 in C minor, and gives way to E natural where the line goes on to it.
TEST(OrnamentPassTest, AuxiliaryTakesTheInflectionItsOwnVoiceGoesOnTo) {
  EXPECT_GT(auxiliariesBefore(/*main=*/74, /*onward=*/76, /*rest=*/0, /*bass=*/43, 76), 0);
  EXPECT_EQ(auxiliariesBefore(/*main=*/74, /*onward=*/76, /*rest=*/0, /*bass=*/43, 75), 0);
}

// A minor chorale prelude that ends on a major chord comes to the raised third from the second
// degree, and the closing figure's upper tone is that third.
TEST(OrnamentPassTest, ChoraleCloseTakesTheRaisedThirdOfItsLastChord) {
  test::ShippedSurface slice;
  slice.forms = {FormType::ChoralePrelude};
  slice.characters = {SubjectCharacter::Severe, SubjectCharacter::Noble};
  slice.modes = {true};
  slice.lengths = test::LengthAxis::Natural;
  std::size_t raised = 0;
  test::sweepShippedCells(slice, [&](const test::ShippedCell& cell, const auto& gate) {
    std::vector<NoteEvent> top;
    for (const NoteEvent& note : gate.composed.notes) {
      if (note.voice == 0)
        top.push_back(note);
    }
    std::sort(top.begin(), top.end(), [](const NoteEvent& lhs, const NoteEvent& rhs) {
      return lhs.start_tick < rhs.start_tick;
    });
    ASSERT_GE(top.size(), 2u);
    const NoteEvent& close = top[top.size() - 2];
    if (static_cast<int>(top.back().pitch) - static_cast<int>(close.pitch) != 2)
      return;
    for (const NoteEvent& note : gate.shipped.notes) {
      if (note.voice != 0 || note.source != BachNoteSource::Ornament ||
          note.start_tick < close.start_tick ||
          note.start_tick >= close.start_tick + close.duration)
        continue;
      EXPECT_NE(note.pitch % 12, (close.pitch + 1) % 12) << test::cellName(cell);
      raised += note.pitch % 12 == top.back().pitch % 12 ? 1 : 0;
    }
  });
  EXPECT_GT(raised, 0u);
}

// Another letter, or a tone struck after a rest, leaves the auxiliary as the key spells it.
TEST(OrnamentPassTest, AuxiliaryKeepsItsSpellingBeforeAnotherLetterOrARest) {
  EXPECT_GT(auxiliariesBefore(/*main=*/74, /*onward=*/77, /*rest=*/0, /*bass=*/43, 75), 0);
  EXPECT_GT(auxiliariesBefore(/*main=*/74, /*onward=*/76, /*rest=*/kTicksPerBeat, /*bass=*/43, 75),
            0);
  EXPECT_EQ(auxiliariesBefore(/*main=*/74, /*onward=*/76, /*rest=*/kTicksPerBeat, /*bass=*/43, 76),
            0);
}

// B natural after B flat is the written tone's own letter raised, and no neighbour of it: C stands.
TEST(OrnamentPassTest, AuxiliaryKeepsItsLetterBeforeTheWrittenToneRaised) {
  EXPECT_GT(auxiliariesBefore(/*main=*/70, /*onward=*/71, /*rest=*/0, /*bass=*/43, 72, 67), 0);
  EXPECT_EQ(auxiliariesBefore(/*main=*/70, /*onward=*/71, /*rest=*/0, /*bass=*/43, 71, 67), 0);
}

// Where another voice sounds E flat, the auxiliary stays with it.
TEST(OrnamentPassTest, AuxiliaryStaysWithAnotherVoiceAgainstItsOwnNextTone) {
  EXPECT_GT(auxiliariesBefore(/*main=*/74, /*onward=*/76, /*rest=*/0, /*bass=*/39, 75), 0);
  EXPECT_EQ(auxiliariesBefore(/*main=*/74, /*onward=*/76, /*rest=*/0, /*bass=*/39, 76), 0);
}

// The key's spelling stands where the line would open on the other by a tritone (B flat to E) or
// an augmented second (A flat to B), and gives way where it comes from elsewhere.
TEST(OrnamentPassTest, AuxiliaryKeepsItsSpellingWhereTheOtherOpensByAMelodicFault) {
  EXPECT_GT(auxiliariesBefore(/*main=*/74, /*onward=*/76, /*rest=*/0, /*bass=*/43, 75, 70), 0);
  EXPECT_EQ(auxiliariesBefore(/*main=*/74, /*onward=*/76, /*rest=*/0, /*bass=*/43, 76, 70), 0);
  EXPECT_GT(auxiliariesBefore(/*main=*/74, /*onward=*/76, /*rest=*/0, /*bass=*/43, 76, 72), 0);
  EXPECT_GT(auxiliariesBefore(/*main=*/69, /*onward=*/71, /*rest=*/0, /*bass=*/43, 70, 68), 0);
  EXPECT_EQ(auxiliariesBefore(/*main=*/69, /*onward=*/71, /*rest=*/0, /*bass=*/43, 71, 68), 0);
  EXPECT_GT(auxiliariesBefore(/*main=*/69, /*onward=*/71, /*rest=*/0, /*bass=*/43, 71, 67), 0);
}

// E stands a tritone over B flat, which a turn may not sound: the figure stays, with E flat.
TEST(OrnamentPassTest, FigureRefusedWithTheOtherInflectionKeepsItsSpelling) {
  EXPECT_GT(auxiliariesBefore(/*main=*/74, /*onward=*/76, /*rest=*/0, /*bass=*/46, 75), 0);
  EXPECT_EQ(auxiliariesBefore(/*main=*/74, /*onward=*/76, /*rest=*/0, /*bass=*/46, 76), 0);
}

// In C minor B flat stands below 72 and D below 75, and neither gives way where the line goes on
// to the letter's other inflection.
TEST(OrnamentPassTest, LowerAuxiliaryKeepsItsSpellingBeforeEitherInflection) {
  EXPECT_GT(auxiliariesBefore(/*main=*/72, /*onward=*/71, /*rest=*/0, /*bass=*/48, 70), 0);
  EXPECT_EQ(auxiliariesBefore(/*main=*/72, /*onward=*/71, /*rest=*/0, /*bass=*/48, 71), 0);
  EXPECT_GT(auxiliariesBefore(/*main=*/75, /*onward=*/73, /*rest=*/0, /*bass=*/48, 74), 0);
  EXPECT_EQ(auxiliariesBefore(/*main=*/75, /*onward=*/73, /*rest=*/0, /*bass=*/48, 73), 0);
}

// Tones at `auxiliary` in the turns a middle line in half notes 76 and 72 takes on its
// downbeats over a held bass: 77, 76 and 74 a thirty-second each, then 76. `other` sounds
// `before` (nothing when 0) from each downbeat, then `after` from `move` ticks later.
int auxiliariesAgainstMovingVoice(VoiceId other, std::uint8_t before, std::uint8_t after, Tick move,
                                  int auxiliary) {
  int tones = 0;
  for (std::uint32_t seed = 1; seed <= 16; ++seed) {
    ComposeResult r;
    const auto add = [&](const NoteEvent& note) {
      r.notes.push_back(note);
      r.provenance.push_back(composeProv(note.voice));
    };
    for (int bar = 0; bar < 16; ++bar) {
      const Tick start = barToTick(bar);
      add(makeNote(start, kTicksPerBar, 45, 3));
      if (before != 0)
        add(makeNote(start, move, before, other));
      add(makeNote(start + move, kTicksPerBar - move, after, other));
      add(makeNote(start, kTicksPerBeat * 2, 76, 1));
      add(makeNote(start + kTicksPerBeat * 2, kTicksPerBeat * 2, 72, 1));
    }
    r.tracks = Renderer{}.render(r.notes);
    OrnamentParams p = baseParams();
    p.character = SubjectCharacter::Noble;  // turns on the half notes.
    p.seed = seed;
    applyOrnamentPass(r, p, kNoSuspensions);
    tones += static_cast<int>(std::count_if(r.notes.begin(), r.notes.end(), [&](const auto& note) {
      return note.voice == 1 && note.start_tick % kTicksPerBar < kTicksPerBeat * 2 &&
             static_cast<int>(note.pitch) == auxiliary;
    }));
  }
  return tones;
}

// A higher voice may not come down past the turn's upper tone before that tone ends.
TEST(OrnamentPassTest, UpperToneIsNotHeldOverAHigherVoiceThatComesDown) {
  constexpr Tick kEnd = duration::kThirtySecondNote;
  EXPECT_EQ(auxiliariesAgainstMovingVoice(/*other=*/0, /*before=*/84, 76, kEnd / 2, 77), 0);
  EXPECT_EQ(auxiliariesAgainstMovingVoice(/*other=*/0, /*before=*/84, 76, kEnd - 1, 77), 0);
  EXPECT_GT(auxiliariesAgainstMovingVoice(/*other=*/0, /*before=*/84, 76, kEnd, 77), 0);
}

// A lower voice may not rise past the turn's lower tone before that tone ends.
TEST(OrnamentPassTest, LowerToneIsNotHeldUnderALowerVoiceThatRises) {
  constexpr Tick kEnd = 3 * duration::kThirtySecondNote;
  constexpr Tick kInside = kEnd - duration::kThirtySecondNote / 2;
  EXPECT_EQ(auxiliariesAgainstMovingVoice(/*other=*/2, /*before=*/57, 75, kInside, 74), 0);
  EXPECT_EQ(auxiliariesAgainstMovingVoice(/*other=*/2, /*before=*/57, 75, kEnd - 1, 74), 0);
  EXPECT_GT(auxiliariesAgainstMovingVoice(/*other=*/2, /*before=*/57, 75, kEnd, 74), 0);
}

// Turns a line in half notes at `pitch` takes on its downbeats over a bass that sounds
// `before` (nothing when 0) from each downbeat, then `after` from `move` ticks later.
int turnsOverBass(std::uint8_t pitch, std::uint8_t before, std::uint8_t after, Tick move) {
  int turns = 0;
  for (std::uint32_t seed = 1; seed <= 16; ++seed) {
    ComposeResult r;
    const auto add = [&](const NoteEvent& note) {
      r.notes.push_back(note);
      r.provenance.push_back(composeProv(note.voice));
    };
    for (int bar = 0; bar < 16; ++bar) {
      const Tick start = barToTick(bar);
      if (before != 0)
        add(makeNote(start, move, before, 1));
      add(makeNote(start + move, kTicksPerBar - move, after, 1));
      add(makeNote(start, kTicksPerBeat * 2, pitch, 0));
      add(makeNote(start + kTicksPerBeat * 2, kTicksPerBeat * 2, pitch, 0));
    }
    r.tracks = Renderer{}.render(r.notes);
    OrnamentParams p = baseParams();
    p.character = SubjectCharacter::Noble;  // turns on the half notes.
    p.seed = seed;
    applyOrnamentPass(r, p, kNoSuspensions);
    std::array<int, 16> tones{};
    for (const NoteEvent& note : r.notes) {
      if (note.voice == 0 && note.start_tick % kTicksPerBar < kTicksPerBeat * 2)
        ++tones[static_cast<std::size_t>(note.start_tick / kTicksPerBar)];
    }
    turns += static_cast<int>(std::count(tones.begin(), tones.end(), 4));
  }
  return turns;
}

// No auxiliary of a turn stands a tritone from the bass, save the lower one a semitone
// below the note.
TEST(OrnamentPassTest, TurnKeepsItsAuxiliariesOffATritoneWithTheBass) {
  EXPECT_EQ(turnsOverBass(69, 0, 53, 0), 0) << "B over F, above A";
  EXPECT_EQ(turnsOverBass(67, 0, 47, 0), 0) << "F over B, a whole tone below G";
  EXPECT_GT(turnsOverBass(72, 0, 53, 0), 0) << "B over F, a semitone below C";
  EXPECT_GT(turnsOverBass(69, 0, 50, 0), 0) << "no tritone";
  EXPECT_GT(turnsOverBass(67, 0, 48, 0), 0) << "no tritone";
}

// The bass may move into the tritone only once the auxiliary has ended.
TEST(OrnamentPassTest, TurnReadsTheBassToTheEndOfItsAuxiliary) {
  constexpr Tick kEnd = duration::kThirtySecondNote;
  EXPECT_EQ(turnsOverBass(69, /*before=*/50, /*after=*/53, kEnd / 2), 0);
  EXPECT_EQ(turnsOverBass(69, /*before=*/50, /*after=*/53, kEnd - 1), 0);
  EXPECT_GT(turnsOverBass(69, /*before=*/50, /*after=*/53, kEnd), 0);
}

// The character x vocabulary design table, observed at phrase-boundary sites
// across a seed family. Group sizes identify the figure: 2 = appoggiatura,
// 3 = mordent (or slide -- distinguished by motion), 4 = turn, 5+ = trill.
//   Severe   : appoggiatura only (and only on its sparse 8-bar sites).
//   Noble    : appoggiatura or turn -- never a mordent.
//   Restless : short trill on quarter-or-longer boundary tones (mordent only
//              below a quarter) -- never a lean.
//   Playful  : mordent on the unmatched quarter approach.
TEST(OrnamentPassTest, CharacterVocabularyGrammarAtBoundaries) {
  struct Row {
    SubjectCharacter character;
    bool allow2;       // appoggiatura
    bool allow3;       // mordent
    bool allow4;       // turn
    bool allow_trill;  // 5+ sub-notes
  };
  const Row rows[] = {
      {SubjectCharacter::Severe, true, false, false, false},
      {SubjectCharacter::Noble, true, false, true, false},
      {SubjectCharacter::Restless, false, true, false, true},
      {SubjectCharacter::Playful, false, true, false, false},
  };
  for (const Row& row : rows) {
    for (std::uint32_t seed = 1; seed <= 8; ++seed) {
      ComposeResult r = fallingThirdBoundaryFixture(kTicksPerBeat);
      OrnamentParams p = baseParams();
      p.character = row.character;
      p.seed = seed;
      applyOrnamentPass(r, p, kNoSuspensions);
      for (int bar : {3, 7, 11}) {
        std::size_t group = 0;
        for (const auto& n : r.notes) {
          if (n.voice == 0 && n.source == BachNoteSource::Ornament &&
              n.start_tick >= barToTick(bar) && n.start_tick < barToTick(bar) + kTicksPerBeat)
            ++group;
        }
        if (group == 0)
          continue;  // gate closed (or off this character's sites).
        const bool allowed = (group == 2 && row.allow2) || (group == 3 && row.allow3) ||
                             (group == 4 && row.allow4) || (group >= 5 && row.allow_trill);
        EXPECT_TRUE(allowed) << "character " << static_cast<int>(row.character) << " seed " << seed
                             << " bar " << bar << " produced a foreign figure of " << group
                             << " sub-notes";
      }
    }
  }
}

// The new vocabulary is self-gated, never mandatory: across a seed family at
// least one matching site must stay plain (the quantile gate was closed).
TEST(OrnamentPassTest, NewVocabularySitesAreNotMandatory) {
  bool found_plain_site = false;
  for (std::uint32_t seed = 1; seed <= 8 && !found_plain_site; ++seed) {
    ComposeResult r = fallingThirdBoundaryFixture(kTicksPerBeat);
    OrnamentParams p = baseParams();
    p.character = SubjectCharacter::Noble;
    p.seed = seed;
    applyOrnamentPass(r, p, kNoSuspensions);
    for (int bar : {3, 7, 11}) {
      bool ornamented = false;
      for (const auto& n : r.notes) {
        if (n.voice == 0 && n.source == BachNoteSource::Ornament &&
            n.start_tick >= barToTick(bar) && n.start_tick < barToTick(bar) + kTicksPerBeat)
          ornamented = true;
      }
      if (!ornamented)
        found_plain_site = true;
    }
  }
  EXPECT_TRUE(found_plain_site) << "every appoggiatura site fired for every seed";
}

// --- Cadence trill at density 0 --------------------------------------------

TEST(OrnamentPassTest, CadenceTrillPresentInLastTwoBarsAtDensityZero) {
  ComposeResult r = twoVoiceFixture(8);
  OrnamentParams p = baseParams();
  p.character = SubjectCharacter::Severe;  // ornament_density 0.
  p.instrument = InstrumentType::Organ;    // unchanged -> effective 0.
  ASSERT_EQ(effectiveOrnamentDensity(p.character, p.instrument), 0u);
  applyOrnamentPass(r, p, kNoSuspensions);

  // The mandatory cadence trill must land in the last two bars (bars 6, 7),
  // and the only other density-0 site is the designed mid-piece boundary
  // (bar 3 in an 8-bar piece).
  const Tick cadence_start = barToTick(6);
  bool cadence_ornament = false;
  for (const auto& n : r.notes) {
    if (n.source != BachNoteSource::Ornament)
      continue;
    if (n.start_tick >= cadence_start) {
      cadence_ornament = true;
      continue;
    }
    const int bar = static_cast<int>(n.start_tick / kTicksPerBar);
    EXPECT_EQ(bar, 3) << "density-0 ornament outside cadence window and mid boundary";
  }
  EXPECT_TRUE(cadence_ornament) << "mandatory cadence trill missing";
}

TEST(OrnamentPassTest, FinalCadenceWindowContainsOneOrnamentGroup) {
  ComposeResult result = longCadenceNoteFixture();
  applyOrnamentPass(result, baseParams(), kNoSuspensions);
  std::vector<Tick> authored_onsets;
  for (std::size_t index = 0; index < result.notes.size(); ++index) {
    if (result.notes[index].source != BachNoteSource::Ornament ||
        result.notes[index].start_tick < barToTick(6)) {
      continue;
    }
    authored_onsets.push_back(result.provenance[index].authored_start_tick);
  }
  std::sort(authored_onsets.begin(), authored_onsets.end());
  authored_onsets.erase(std::unique(authored_onsets.begin(), authored_onsets.end()),
                        authored_onsets.end());
  EXPECT_EQ(authored_onsets.size(), 1u);
}

TEST(OrnamentPassTest, OrganOrnamentsDoNotExceedManualCompass) {
  ComposeResult r;
  r.notes.push_back(makeNote(0, kTicksPerBar, 36, 1));
  r.provenance.push_back(composeProv(1));
  r.notes.push_back(makeNote(0, kTicksPerBar, 84, 0));
  r.provenance.push_back(composeProv(0));
  r.tracks = Renderer{}.render(r.notes);

  OrnamentParams p = baseParams();
  p.character = SubjectCharacter::Severe;  // mandatory cadence trill if eligible.
  p.instrument = InstrumentType::Organ;
  applyOrnamentPass(r, p, kNoSuspensions);

  for (const auto& note : r.notes) {
    EXPECT_LE(note.pitch, organ_range::kManualHigh) << "organ ornament exceeded manual compass";
  }
}

// The compass is judged on the tones a figure sounds. A mordent on the top key
// of the manual sounds only the main note and the step below it, so the upper
// neighbour lying past the compass must not refuse it.
TEST(OrnamentPassTest, OrganMordentOnTheTopKeyIsNotRefusedForItsUpperNeighbour) {
  int mordents = 0;
  for (std::uint32_t seed = 1; seed <= 16; ++seed) {
    ComposeResult r;
    for (int bar = 0; bar < 8; ++bar) {
      r.notes.push_back(makeNote(barToTick(bar), kTicksPerBar, 48, 1));
      r.provenance.push_back(composeProv(1));
      for (int beat = 0; beat < 4; ++beat) {
        const std::uint8_t pitch = beat == 0 ? organ_range::kManualHigh : 79;
        r.notes.push_back(makeNote(barToTick(bar) + beat * kTicksPerBeat, kTicksPerBeat, pitch, 0));
        r.provenance.push_back(composeProv(0));
      }
    }
    r.tracks = Renderer{}.render(r.notes);
    OrnamentParams p = baseParams();
    p.character = SubjectCharacter::Restless;  // downbeat mordents on even bars.
    p.seed = seed;
    applyOrnamentPass(r, p, kNoSuspensions);
    for (std::size_t idx = 0; idx + 2 < r.notes.size(); ++idx) {
      const NoteEvent& first = r.notes[idx];
      if (first.voice != 0 || first.source != BachNoteSource::Ornament ||
          first.pitch != organ_range::kManualHigh || first.start_tick % kTicksPerBar != 0)
        continue;
      if (r.notes[idx + 1].pitch == organ_range::kManualHigh - 1)
        ++mordents;
    }
    for (const auto& note : r.notes)
      EXPECT_LE(note.pitch, organ_range::kManualHigh);
  }
  EXPECT_GT(mordents, 0);
}

namespace {

// The compass a figure may reach is the one the output places the piece in. A
// top line rocking between `step` and `top` over a held bass at `bass`, decorated
// over sixteen seeds; returns the highest ornament tone sounded.
int highestOrnamentTone(InstrumentType instrument, Key tonic, std::uint8_t bass, std::uint8_t step,
                        std::uint8_t top) {
  int highest = -1;
  for (std::uint32_t seed = 1; seed <= 16; ++seed) {
    ComposeResult r;
    for (int bar = 0; bar < 8; ++bar) {
      r.notes.push_back(makeNote(barToTick(bar), kTicksPerBar, bass, 1));
      r.provenance.push_back(composeProv(1));
      const std::array<std::uint8_t, 4> line = {step, top, step, top};
      for (int beat = 0; beat < 4; ++beat) {
        r.notes.push_back(makeNote(barToTick(bar) + beat * kTicksPerBeat, kTicksPerBeat,
                                   line[static_cast<std::size_t>(beat)], 0));
        r.provenance.push_back(composeProv(0));
      }
    }
    r.tracks = Renderer{}.render(r.notes);
    OrnamentParams p = baseParams();
    p.instrument = instrument;
    p.tonic = tonic;
    p.seed = seed;
    applyOrnamentPass(r, p, kNoSuspensions);
    for (const auto& note : r.notes) {
      if (note.source == BachNoteSource::Ornament)
        highest = std::max(highest, static_cast<int>(note.pitch));
    }
  }
  return highest;
}

}  // namespace

// G sounds five below C, so a line topping out on the manual's top key in C
// leaves room for an upper auxiliary that still sounds on the manual.
TEST(OrnamentPassTest, OrganAuxiliaryAboveTheComposedTopIsAdmittedWhereTheKeySoundsItLower) {
  EXPECT_LE(highestOrnamentTone(InstrumentType::Organ, Key::C, 48, 83, 84), 84);
  const int highest = highestOrnamentTone(InstrumentType::Organ, Key::G, 48, 83, 84);
  EXPECT_GT(highest, 84);
  EXPECT_LE(highest, 84 + 5);
}

// A bass on the manual's A1 cannot drop an octave, so C# places the piece
// a semitone up and the composed B under the top key is as high as a figure goes.
TEST(OrnamentPassTest, OrganAuxiliaryPastTheTopKeyIsRefusedInCSharp) {
  EXPECT_EQ(highestOrnamentTone(InstrumentType::Organ, Key::C, 33, 81, 83), 84);
  EXPECT_LE(highestOrnamentTone(InstrumentType::Organ, Key::Cs, 33, 81, 83), 83);
}

// An A0 bass fits no whole octave in C#, so placement will move bars it cannot
// know yet; the figure keeps the composed top, as the A1 bass does in C.
TEST(OrnamentPassTest, OrganAuxiliaryKeepsTheComposedTopWhereNoOctaveFits) {
  EXPECT_EQ(highestOrnamentTone(InstrumentType::Organ, Key::Cs, 21, 81, 83), 84);
}

// B places the harpsichord's C2 floor an octave up, so its compass top reads
// back as 85: an auxiliary above a composed C6 is refused there and not in C.
TEST(OrnamentPassTest, HarpsichordAuxiliaryIsRefusedAtTheKeyedTopInB) {
  EXPECT_GT(highestOrnamentTone(InstrumentType::Harpsichord, Key::C, 36, 83, 84), 85);
  EXPECT_LE(highestOrnamentTone(InstrumentType::Harpsichord, Key::B, 36, 83, 84), 85);
}

// --- Mid-piece distribution -------------------------------------------------

// A density-0 character is no longer bare until the final cadence: every other
// phrase boundary (bar % 8 == 7) outside the cadence window is a boundary-
// figure site, and the designed mid-piece boundary (the phrase boundary
// nearest the midpoint -- bar 11 in a 24-bar piece) fires for EVERY seed; all
// mid-piece ornaments must sit on such boundaries. The suspension-leaning
// Severe takes the appoggiatura there (a two-note lean resolving down).
TEST(OrnamentPassTest, SparseCharacterGetsPhraseBoundaryAppoggiaturasMidPiece) {
  for (std::uint32_t seed = 1; seed <= 8; ++seed) {
    ComposeResult r = twoVoiceFixture(24);  // cadence window = bars 22-23.
    OrnamentParams p = baseParams();
    p.character = SubjectCharacter::Severe;  // ornament_density 0.
    p.seed = seed;
    applyOrnamentPass(r, p, kNoSuspensions);
    bool mid_boundary_fired = false;
    std::vector<const NoteEvent*> mid_group;
    for (const auto& n : r.notes) {
      if (n.source != BachNoteSource::Ornament)
        continue;
      const int bar = static_cast<int>(n.start_tick / kTicksPerBar);
      if (bar >= 22)
        continue;  // cadence trill, covered elsewhere.
      EXPECT_TRUE(bar % 8 == 7 || bar == 11)
          << "density-0 mid-piece ornament off the phrase boundary, bar " << bar;
      if (bar == 11) {
        mid_boundary_fired = true;
        mid_group.push_back(&n);
      }
    }
    ASSERT_TRUE(mid_boundary_fired)
        << "seed " << seed << " missed the designed mid-piece boundary appoggiatura";
    // Appoggiatura shape: lean on the upper neighbour, resolve to the main.
    ASSERT_EQ(mid_group.size(), 2u);
    EXPECT_EQ(mid_group[0]->pitch, mid_group[1]->pitch + 2) << "lean must be the upper neighbour";
  }
}

// Sub-cadence phrase-boundary ornaments are gated, never mandatory: across a
// small seed family there must be at least one phrase-boundary bar whose
// strong-beat note stayed plain (the deterministic gate was closed).
TEST(OrnamentPassTest, PhraseBoundaryOrnamentsAreNotMandatory) {
  bool found_plain_boundary = false;
  for (std::uint32_t seed = 1; seed <= 8 && !found_plain_boundary; ++seed) {
    ComposeResult r = twoVoiceFixture(16);  // phrase boundaries: bars 3, 7, 11.
    OrnamentParams p = baseParams();
    p.character = SubjectCharacter::Noble;  // ornament_density 1.
    p.seed = seed;
    applyOrnamentPass(r, p, kNoSuspensions);
    for (int bar : {3, 7, 11}) {
      bool ornamented = false;
      for (const auto& n : r.notes) {
        if (n.source != BachNoteSource::Ornament)
          continue;
        const int nbar = static_cast<int>(n.start_tick / kTicksPerBar);
        if (nbar == bar)
          ornamented = true;
      }
      if (!ornamented)
        found_plain_boundary = true;
    }
  }
  EXPECT_TRUE(found_plain_boundary) << "every phrase boundary was ornamented for every seed";
}

// Noble's interior vocabulary is the turn on half-or-longer tones: an even-bar
// downbeat half note expands to the four-tone gruppetto (upper - main - lower
// - held main) covering the original span exactly.
TEST(OrnamentPassTest, NobleHalfNoteDownbeatTakesTurn) {
  bool found_turn = false;
  for (std::uint32_t seed = 1; seed <= 8 && !found_turn; ++seed) {
    // V0: two half notes per bar; V1 whole-note bass below.
    ComposeResult r;
    const int bars = 12;
    for (int bar = 0; bar < bars; ++bar) {
      r.notes.push_back(makeNote(barToTick(bar), kTicksPerBar, 36, 1));
      r.provenance.push_back(composeProv(1));
      r.notes.push_back(makeNote(barToTick(bar), kTicksPerBeat * 2, 72, 0));
      r.provenance.push_back(composeProv(0));
      r.notes.push_back(makeNote(barToTick(bar) + kTicksPerBeat * 2, kTicksPerBeat * 2, 74, 0));
      r.provenance.push_back(composeProv(0));
    }
    r.tracks = Renderer{}.render(r.notes);

    OrnamentParams p = baseParams();
    p.character = SubjectCharacter::Noble;  // ornament_density 1.
    p.seed = seed;
    applyOrnamentPass(r, p, kNoSuspensions);

    // Look for the 4-note turn on an even-bar downbeat half note outside both
    // the phrase boundaries (bar % 4 == 3) and the cadence window (bars
    // 10-11).
    for (int bar = 0; bar < 10; bar += 2) {
      if (bar % 4 == 3)
        continue;
      std::vector<const NoteEvent*> group;
      for (const auto& n : r.notes) {
        if (n.source == BachNoteSource::Ornament && n.start_tick >= barToTick(bar) &&
            n.start_tick < barToTick(bar) + kTicksPerBeat * 2)
          group.push_back(&n);
      }
      if (group.size() == 4) {
        // upper - main - lower - held main, covering the half note exactly.
        EXPECT_EQ(group[0]->pitch, 74);
        EXPECT_EQ(group[1]->pitch, 72);
        EXPECT_EQ(group[2]->pitch, 71);
        EXPECT_EQ(group[3]->pitch, 72);
        Tick covered = 0;
        for (const auto* n : group)
          covered += n->duration;
        EXPECT_EQ(covered, kTicksPerBeat * 2);
        found_turn = true;
        break;
      }
    }
  }
  EXPECT_TRUE(found_turn) << "no Noble half-note downbeat turn fired";
}

// Density 2 keeps its inner trills on long notes: a half-note downbeat on an
// even bar still expands to a trill (>= 4 sub-notes), not a 3-note mordent.
TEST(OrnamentPassTest, DensityTwoHalfNoteDownbeatKeepsInnerTrill) {
  ComposeResult r;
  const int bars = 12;
  for (int bar = 0; bar < bars; ++bar) {
    r.notes.push_back(makeNote(barToTick(bar), kTicksPerBar, 36, 1));
    r.provenance.push_back(composeProv(1));
    r.notes.push_back(makeNote(barToTick(bar), kTicksPerBeat * 2, 72, 0));
    r.provenance.push_back(composeProv(0));
    r.notes.push_back(makeNote(barToTick(bar) + kTicksPerBeat * 2, kTicksPerBeat * 2, 74, 0));
    r.provenance.push_back(composeProv(0));
  }
  r.tracks = Renderer{}.render(r.notes);

  OrnamentParams p = baseParams();  // Playful: ornament_density 2.
  applyOrnamentPass(r, p, kNoSuspensions);

  for (int bar = 0; bar < 10; bar += 2) {
    if (bar % 4 == 3)
      continue;
    std::size_t group_size = 0;
    for (const auto& n : r.notes) {
      if (n.source == BachNoteSource::Ornament && n.start_tick >= barToTick(bar) &&
          n.start_tick < barToTick(bar) + kTicksPerBeat * 2)
        ++group_size;
    }
    if (group_size > 0)
      EXPECT_GE(group_size, 4u) << "density-2 half-note downbeat lost its trill, bar " << bar;
  }
}

// --- Density matrix --------------------------------------------------------

TEST(OrnamentPassTest, DensityMatrixCharacterAndInstrument) {
  // Base densities: Severe=0, Noble=1, Restless=1, Playful=2.
  EXPECT_EQ(effectiveOrnamentDensity(SubjectCharacter::Severe, InstrumentType::Organ), 0u);
  EXPECT_EQ(effectiveOrnamentDensity(SubjectCharacter::Noble, InstrumentType::Organ), 1u);
  EXPECT_EQ(effectiveOrnamentDensity(SubjectCharacter::Restless, InstrumentType::Organ), 1u);
  EXPECT_EQ(effectiveOrnamentDensity(SubjectCharacter::Playful, InstrumentType::Organ), 2u);

  // Harpsichord +1 (cap 2).
  EXPECT_EQ(effectiveOrnamentDensity(SubjectCharacter::Severe, InstrumentType::Harpsichord), 1u);
  EXPECT_EQ(effectiveOrnamentDensity(SubjectCharacter::Noble, InstrumentType::Harpsichord), 2u);
  EXPECT_EQ(effectiveOrnamentDensity(SubjectCharacter::Playful, InstrumentType::Harpsichord), 2u);

  // Strings -1 (min 0).
  EXPECT_EQ(effectiveOrnamentDensity(SubjectCharacter::Severe, InstrumentType::Violin), 0u);
  EXPECT_EQ(effectiveOrnamentDensity(SubjectCharacter::Noble, InstrumentType::Cello), 0u);
  EXPECT_EQ(effectiveOrnamentDensity(SubjectCharacter::Playful, InstrumentType::Guitar), 1u);

  // Piano unchanged.
  EXPECT_EQ(effectiveOrnamentDensity(SubjectCharacter::Playful, InstrumentType::Piano), 2u);
}

TEST(OrnamentPassTest, DenserCharacterProducesAtLeastAsManyOrnaments) {
  ComposeResult severe = twoVoiceFixture(8);
  ComposeResult playful = twoVoiceFixture(8);
  OrnamentParams sp = baseParams();
  sp.character = SubjectCharacter::Severe;
  OrnamentParams pp = baseParams();
  pp.character = SubjectCharacter::Playful;
  applyOrnamentPass(severe, sp, kNoSuspensions);
  applyOrnamentPass(playful, pp, kNoSuspensions);

  EXPECT_GE(ornamentNoteCount(playful), ornamentNoteCount(severe));
}

// --- Consistency: notes / tracks / provenance ------------------------------

TEST(OrnamentPassTest, NotesProvenanceTracksConsistent) {
  ComposeResult r = twoVoiceFixture(8);
  applyOrnamentPass(r, baseParams(), kNoSuspensions);

  // Index-parallel.
  ASSERT_EQ(r.notes.size(), r.provenance.size());

  // Every ornament note carries Ornament provenance source.
  for (std::size_t i = 0; i < r.notes.size(); ++i) {
    if (r.notes[i].source == BachNoteSource::Ornament)
      EXPECT_EQ(r.provenance[i].source, NoteSource::Ornament) << "note " << i;
  }

  // Tracks mirror the note list: total track note count equals notes.size(),
  // and each voice's track note count matches the note list for that voice.
  std::size_t track_total = 0;
  for (const auto& t : r.tracks)
    track_total += t.notes.size();
  EXPECT_EQ(track_total, r.notes.size());

  for (const auto& t : r.tracks) {
    std::size_t note_list_count = 0;
    for (const auto& n : r.notes)
      if (n.voice == t.channel)
        ++note_list_count;
    EXPECT_EQ(t.notes.size(), note_list_count) << "voice " << static_cast<int>(t.channel);
  }
}

// --- Minor mode neighbour correctness --------------------------------------

TEST(OrnamentPassTest, MinorModeNeighboursAvoidAugmentedSecond) {
  // A C natural-minor melody whose tones include Ab (80) and G (79): the
  // forbidden aug-2nd is the {Ab, B} adjacency (3 semitones). Confirm no
  // ornament sub-note pair within a single voice forms a 3-semitone step
  // through the Ab/B region.
  ComposeResult r;
  // Bass.
  for (int bar = 0; bar < 4; ++bar) {
    r.notes.push_back(makeNote(barToTick(bar), kTicksPerBar, 36, 1));
    r.provenance.push_back(composeProv(1));
  }
  // Melody: C-minor scale half notes (C Eb G Ab) so neighbours are exercised.
  const std::uint8_t mel[8] = {72, 75, 79, 80, 80, 79, 75, 72};
  for (int idx = 0; idx < 8; ++idx) {
    r.notes.push_back(
        makeNote(static_cast<Tick>(idx) * kTicksPerBeat * 2, kTicksPerBeat * 2, mel[idx], 0));
    r.provenance.push_back(composeProv(0));
  }
  r.tracks = Renderer{}.render(r.notes);

  OrnamentParams p = baseParams();
  p.mode = detail::Mode::Minor;
  applyOrnamentPass(r, p, kNoSuspensions);

  // Within voice 0, scan consecutive ornament sub-notes; no adjacent pair may
  // form exactly 3 semitones through pitch classes {8 (Ab), 11 (B)}.
  std::vector<NoteEvent> v0;
  for (const auto& n : r.notes)
    if (n.voice == 0)
      v0.push_back(n);
  for (std::size_t i = 1; i < v0.size(); ++i) {
    if (v0[i].source != BachNoteSource::Ornament || v0[i - 1].source != BachNoteSource::Ornament)
      continue;
    const int interval =
        std::abs(static_cast<int>(v0[i].pitch) - static_cast<int>(v0[i - 1].pitch));
    if (interval == 3) {
      const int lo = std::min(v0[i].pitch, v0[i - 1].pitch) % 12;
      const int hi = std::max(v0[i].pitch, v0[i - 1].pitch) % 12;
      const bool aug2 = (lo == 8 && hi == 11);
      EXPECT_FALSE(aug2) << "augmented 2nd between ornament tones";
    }
  }
}

// A minor-cadence trill on the raised leading tone (B natural) must use the
// melodic-minor membrane on BOTH sides: upper auxiliary = C (the tonic, a half
// step up) and Nachschlag lower neighbour = A natural (not the natural-minor
// Bb, which would put a chromatic Bb-B step inside the figure).
TEST(OrnamentPassTest, MinorCadenceLeadingToneTrillUsesRaisedScaleMembrane) {
  ComposeResult r;
  for (int bar = 0; bar < 4; ++bar) {
    r.notes.push_back(makeNote(barToTick(bar), kTicksPerBar, 36, 1));
    r.provenance.push_back(composeProv(1));
  }
  // Bars 0-1: plain C-minor quarters; bar 2 (cadence window): half-note B
  // natural (the raised leading tone) then two quarters; bar 3: the protected
  // final tonic.
  const std::uint8_t scale[4] = {72, 74, 75, 79};
  for (int bar = 0; bar < 2; ++bar) {
    for (int beat = 0; beat < 4; ++beat) {
      r.notes.push_back(
          makeNote(barToTick(bar) + beat * kTicksPerBeat, kTicksPerBeat, scale[beat], 0));
      r.provenance.push_back(composeProv(0));
    }
  }
  r.notes.push_back(makeNote(barToTick(2), kTicksPerBeat * 2, 71, 0));
  r.provenance.push_back(composeProv(0));
  r.notes.push_back(makeNote(barToTick(2) + kTicksPerBeat * 2, kTicksPerBeat, 74, 0));
  r.provenance.push_back(composeProv(0));
  r.notes.push_back(makeNote(barToTick(2) + kTicksPerBeat * 3, kTicksPerBeat, 71, 0));
  r.provenance.push_back(composeProv(0));
  r.notes.push_back(makeNote(barToTick(3), kTicksPerBar, 72, 0));
  r.provenance.push_back(composeProv(0));
  r.tracks = Renderer{}.render(r.notes);

  OrnamentParams p = baseParams();
  p.mode = detail::Mode::Minor;
  applyOrnamentPass(r, p, kNoSuspensions);

  // Collect the mandatory cadence-trill run on the bar-2 half note.
  std::vector<NoteEvent> run;
  for (const auto& n : r.notes) {
    if (n.voice == 0 && n.source == BachNoteSource::Ornament && n.start_tick >= barToTick(2) &&
        n.start_tick < barToTick(2) + kTicksPerBeat * 2)
      run.push_back(n);
  }
  ASSERT_GE(run.size(), 4u) << "leading-tone cadence trill missing";

  bool has_upper_c = false;
  for (const auto& n : run) {
    EXPECT_NE(n.pitch, 70) << "natural-minor Bb leaked into the leading-tone trill";
    if (n.pitch == 72)
      has_upper_c = true;
  }
  EXPECT_TRUE(has_upper_c) << "upper auxiliary C missing from the leading-tone trill";
  EXPECT_EQ(run[run.size() - 2].pitch, 69) << "Nachschlag must be the melodic-minor A natural";
  EXPECT_EQ(run.back().pitch, 71);
}

// --- Full pipeline: re-run the Validator -----------------------------------

TEST(OrnamentPassTest, ChoralePreludePipelineValidatesCleanAfterOrnament) {
  ComposeRequest req;
  req.form = FormType::ChoralePrelude;
  req.is_minor = false;
  req.character = SubjectCharacter::Noble;  // compatible with ChoralePrelude.
  req.seed = 3;
  HarnessFixture fx;
  ASSERT_EQ(buildFormFixture(req, &fx), FormDirectorStatus::Ok);

  ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
  ASSERT_TRUE(r.validation.failures.empty());

  // The cantus-firmus voice keeps its bar-downbeat skeleton immutable but may
  // carry within-bar embellishment (Noble = the embellished subtype): wire
  // every voice carrying the CantusFirmusReplayed bit to the skeleton list.
  std::vector<VoiceId> skeleton;
  for (std::size_t i = 0; i < r.notes.size(); ++i) {
    const RuleIdMask cf = ruleBitMask(RuleBit::CantusFirmusReplayed);
    if (r.provenance[i].satisfied_rules & cf) {
      const VoiceId v = r.notes[i].voice;
      if (std::find(skeleton.begin(), skeleton.end(), v) == skeleton.end())
        skeleton.push_back(v);
    }
  }

  OrnamentParams p;
  p.character = req.character;
  p.instrument = InstrumentType::Organ;
  p.mode = detail::Mode::Major;
  p.seed = req.seed;
  p.ticks_per_bar = fx.harmony.ticksPerBar();
  p.skeleton_exempt_voices = skeleton;
  applyOrnamentPass(r, p, fx.material.suspension_patterns);

  // Re-run the Validator on the ornamented notes; it must still pass.
  const ValidationReport rerun =
      Validator{}.validate(r.notes, r.provenance, fx.harmony, fx.material);
  EXPECT_TRUE(rerun.failures.empty())
      << "ornamented chorale prelude failed validation; first="
      << (rerun.failures.empty() ? "" : rerun.failures.front().rule_id);
}

TEST(OrnamentPassTest, TrioSonataPipelineValidatesCleanAfterOrnament) {
  ComposeRequest req;
  req.form = FormType::TrioSonata;
  req.is_minor = false;
  req.character = SubjectCharacter::Severe;
  req.seed = 1;
  HarnessFixture fx;
  ASSERT_EQ(buildFormFixture(req, &fx), FormDirectorStatus::Ok);

  ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
  ASSERT_TRUE(r.validation.failures.empty());

  OrnamentParams p;
  p.character = req.character;
  p.instrument = InstrumentType::Organ;
  p.mode = detail::Mode::Major;
  p.seed = req.seed;
  p.ticks_per_bar = fx.harmony.ticksPerBar();
  applyOrnamentPass(r, p, fx.material.suspension_patterns);

  const ValidationReport rerun =
      Validator{}.validate(r.notes, r.provenance, fx.harmony, fx.material);
  EXPECT_TRUE(rerun.failures.empty())
      << "ornamented trio sonata failed validation; first="
      << (rerun.failures.empty() ? "" : rerun.failures.front().rule_id);
}

// --- Per-form exceptions ------------------------------------------------------

namespace {

// 12-bar fixture for the embellished cantus firmus: V0 is the CF (a bar-head
// half note -- the immutable skeleton onset -- plus a within-bar half note),
// V1 a whole-note bass below.
ComposeResult cantusFirmusFixture() {
  ComposeResult r;
  const int bars = 12;
  for (int bar = 0; bar < bars; ++bar) {
    r.notes.push_back(makeNote(barToTick(bar), kTicksPerBar, 36, 1));
    r.provenance.push_back(composeProv(1));
    r.notes.push_back(makeNote(barToTick(bar), kTicksPerBeat * 2, 72, 0));
    r.provenance.push_back(composeProv(0));
    r.notes.push_back(makeNote(barToTick(bar) + kTicksPerBeat * 2, kTicksPerBeat * 2, 74, 0));
    r.provenance.push_back(composeProv(0));
  }
  r.tracks = Renderer{}.render(r.notes);
  return r;
}

}  // namespace

// An embellished cantus firmus keeps every bar-head onset plain (the
// validator's skeleton) while its within-bar long tones may take a turn.
TEST(OrnamentPassTest, EmbellishedCantusFirmusKeepsBarHeadSkeleton) {
  bool found_embellishment = false;
  for (std::uint32_t seed = 1; seed <= 8; ++seed) {
    ComposeResult r = cantusFirmusFixture();
    OrnamentParams p = baseParams();
    p.character = SubjectCharacter::Noble;  // the embellished subtype.
    p.seed = seed;
    p.skeleton_exempt_voices = {0};
    applyOrnamentPass(r, p, kNoSuspensions);

    for (const auto& n : r.notes) {
      if (n.voice != 0)
        continue;
      if (n.start_tick % kTicksPerBar == 0) {
        // Bar-head skeleton: the original attack, never an ornament sub-note.
        EXPECT_NE(n.source, BachNoteSource::Ornament)
            << "bar-head CF onset ornamented at tick " << n.start_tick;
      } else if (n.source == BachNoteSource::Ornament) {
        found_embellishment = true;
      }
    }
  }
  EXPECT_TRUE(found_embellishment) << "no within-bar CF embellishment fired";
}

// Severe keeps the WHOLE cantus firmus plain (the plain-CF chorale subtype).
TEST(OrnamentPassTest, SevereKeepsCantusFirmusPlain) {
  for (std::uint32_t seed = 1; seed <= 8; ++seed) {
    ComposeResult r = cantusFirmusFixture();
    OrnamentParams p = baseParams();
    p.character = SubjectCharacter::Severe;
    p.seed = seed;
    p.skeleton_exempt_voices = {0};
    applyOrnamentPass(r, p, kNoSuspensions);
    for (const auto& n : r.notes) {
      if (n.voice == 0)
        EXPECT_NE(n.source, BachNoteSource::Ornament) << "Severe CF ornamented, seed " << seed;
    }
  }
}

// The Goldberg opening aria is the ornament showcase: with the aria uplift
// active, the aria bars carry more ornament notes than the same material in
// the variation region, summed across a seed family.
TEST(OrnamentPassTest, GoldbergAriaUpliftOutpacesVariations) {
  std::size_t aria_total = 0;
  std::size_t variation_total = 0;
  for (std::uint32_t seed = 1; seed <= 8; ++seed) {
    // V0: two half notes per bar throughout, so bars 0-3 (aria) and bars 4-7
    // (variation region) carry identical material.
    ComposeResult r;
    const int bars = 16;
    for (int bar = 0; bar < bars; ++bar) {
      r.notes.push_back(makeNote(barToTick(bar), kTicksPerBar, 36, 1));
      r.provenance.push_back(composeProv(1));
      r.notes.push_back(makeNote(barToTick(bar), kTicksPerBeat * 2, 72, 0));
      r.provenance.push_back(composeProv(0));
      r.notes.push_back(makeNote(barToTick(bar) + kTicksPerBeat * 2, kTicksPerBeat * 2, 74, 0));
      r.provenance.push_back(composeProv(0));
    }
    r.tracks = Renderer{}.render(r.notes);

    OrnamentParams p = baseParams();
    p.character = SubjectCharacter::Severe;  // sparsest grammar: the uplift dominates.
    p.seed = seed;
    p.aria_end_tick = barToTick(4);
    applyOrnamentPass(r, p, kNoSuspensions);

    for (const auto& n : r.notes) {
      if (n.voice != 0 || n.source != BachNoteSource::Ornament)
        continue;
      if (n.start_tick < barToTick(4))
        ++aria_total;
      else if (n.start_tick < barToTick(8))
        ++variation_total;
    }
  }
  EXPECT_GT(aria_total, variation_total) << "the aria uplift did not outpace the variation region";
}

// A solo pedal entry (no other voice sounding at the onset) may take a
// downbeat mordent; the same bass under ensemble texture stays plain.
TEST(OrnamentPassTest, PedalSoloEntryTakesMordentEnsembleBassStaysPlain) {
  bool solo_mordent_fired = false;
  for (std::uint32_t seed = 1; seed <= 8; ++seed) {
    ComposeResult r;
    const int bars = 10;
    // V1 pedal: a half + two quarters per bar across the whole piece.
    for (int bar = 0; bar < bars; ++bar) {
      r.notes.push_back(makeNote(barToTick(bar), kTicksPerBeat * 2, 36, 1));
      r.provenance.push_back(composeProv(1));
      r.notes.push_back(makeNote(barToTick(bar) + kTicksPerBeat * 2, kTicksPerBeat, 38, 1));
      r.provenance.push_back(composeProv(1));
      r.notes.push_back(makeNote(barToTick(bar) + kTicksPerBeat * 3, kTicksPerBeat, 40, 1));
      r.provenance.push_back(composeProv(1));
    }
    // V0 melody sounds only from bar 4 on: bars 0-3 are the pedal solo.
    const std::uint8_t scale[4] = {72, 74, 76, 77};
    for (int bar = 4; bar < bars; ++bar) {
      for (int beat = 0; beat < 4; ++beat) {
        r.notes.push_back(
            makeNote(barToTick(bar) + beat * kTicksPerBeat, kTicksPerBeat, scale[beat], 0));
        r.provenance.push_back(composeProv(0));
      }
    }
    r.tracks = Renderer{}.render(r.notes);

    OrnamentParams p = baseParams();
    p.seed = seed;
    applyOrnamentPass(r, p, kNoSuspensions);

    for (const auto& n : r.notes) {
      if (n.voice != 1 || n.source != BachNoteSource::Ornament)
        continue;
      // Every pedal ornament must sit inside the solo region (bars 0-3).
      EXPECT_LT(n.start_tick, barToTick(4))
          << "ensemble bass ornamented at tick " << n.start_tick << ", seed " << seed;
      solo_mordent_fired = true;
    }
  }
  EXPECT_TRUE(solo_mordent_fired) << "no pedal-solo mordent fired across the seed family";
}

// The solo cello prelude stays sparse: its only ornament is the cadential
// trill (the unaccompanied-string sources carry almost no ornament signs).
TEST(OrnamentPassTest, CelloPreludeOrnamentsAreCadenceTrillOnly) {
  for (std::uint32_t seed = 1; seed <= 5; ++seed) {
    ComposeRequest req;
    req.form = FormType::CelloPrelude;
    req.is_minor = false;
    req.character = SubjectCharacter::Noble;
    req.seed = seed;
    HarnessFixture fx;
    ASSERT_EQ(buildFormFixture(req, &fx), FormDirectorStatus::Ok);

    ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
    ASSERT_TRUE(r.validation.failures.empty());

    OrnamentParams p;
    p.character = req.character;
    p.instrument = InstrumentType::Cello;  // density scales down to 0.
    p.mode = detail::Mode::Major;
    p.seed = req.seed;
    p.ticks_per_bar = fx.harmony.ticksPerBar();
    applyOrnamentPass(r, p, fx.material.suspension_patterns);

    const Tick piece_end = [&] {
      Tick end = 0;
      for (const auto& n : r.notes)
        end = std::max(end, n.start_tick + n.duration);
      return end;
    }();
    const Tick cadence_start = piece_end - 2 * fx.harmony.ticksPerBar();

    std::size_t runs = 0;
    bool in_run = false;
    for (const auto& n : r.notes) {
      if (n.source == BachNoteSource::Ornament) {
        EXPECT_GE(n.start_tick, cadence_start)
            << "cello ornament outside the cadence window, seed " << seed;
        if (!in_run)
          ++runs;
        in_run = true;
      } else {
        in_run = false;
      }
    }
    EXPECT_LE(runs, 1u) << "more than the single cadence trill, seed " << seed;
  }
}

// --- Climax uplift window ---------------------------------------------------

TEST(OrnamentPassTest, ClimaxWindowIntensifiesDecorationAcrossSeeds) {
  // Inside the window a density-0 character gains its full boundary
  // vocabulary and the generic gate opens more often, so summed over a seed
  // sweep the windowed runs must place strictly more ornament notes.
  std::size_t plain_total = 0;
  std::size_t windowed_total = 0;
  for (std::uint32_t seed = 1; seed <= 10; ++seed) {
    OrnamentParams params = baseParams();
    params.character = SubjectCharacter::Severe;  // ornament_density 0.
    params.seed = seed;

    ComposeResult plain = twoVoiceFixture(16);
    applyOrnamentPass(plain, params, kNoSuspensions);
    plain_total += ornamentNoteCount(plain);

    params.climax_start_tick = barToTick(8);
    params.climax_end_tick = barToTick(12);
    ComposeResult windowed = twoVoiceFixture(16);
    applyOrnamentPass(windowed, params, kNoSuspensions);
    windowed_total += ornamentNoteCount(windowed);

    // Every extra decoration must live inside the window: notes strictly
    // before the window stay byte-identical between the two runs.
    std::size_t plain_idx = 0;
    std::size_t windowed_idx = 0;
    while (plain_idx < plain.notes.size() && windowed_idx < windowed.notes.size() &&
           plain.notes[plain_idx].start_tick < params.climax_start_tick &&
           windowed.notes[windowed_idx].start_tick < params.climax_start_tick) {
      EXPECT_EQ(plain.notes[plain_idx].start_tick, windowed.notes[windowed_idx].start_tick);
      EXPECT_EQ(plain.notes[plain_idx].pitch, windowed.notes[windowed_idx].pitch);
      EXPECT_EQ(plain.notes[plain_idx].duration, windowed.notes[windowed_idx].duration);
      ++plain_idx;
      ++windowed_idx;
    }
  }
  EXPECT_GT(windowed_total, plain_total)
      << "the climax window should add decoration over a 10-seed sweep";
}

TEST(OrnamentPassTest, ZeroClimaxWindowIsInert) {
  // climax_end_tick == 0 (the default) must reproduce the pre-window output.
  OrnamentParams params = baseParams();
  ComposeResult a = twoVoiceFixture(12);
  applyOrnamentPass(a, params, kNoSuspensions);

  params.climax_start_tick = 0;
  params.climax_end_tick = 0;
  ComposeResult b = twoVoiceFixture(12);
  applyOrnamentPass(b, params, kNoSuspensions);

  ASSERT_EQ(a.notes.size(), b.notes.size());
  for (std::size_t i = 0; i < a.notes.size(); ++i) {
    EXPECT_EQ(a.notes[i].start_tick, b.notes[i].start_tick) << "note " << i;
    EXPECT_EQ(a.notes[i].pitch, b.notes[i].pitch) << "note " << i;
    EXPECT_EQ(a.notes[i].duration, b.notes[i].duration) << "note " << i;
  }
}

// --- Interior section cadences -----------------------------------------------

namespace {

// Three-voice fixture: V0 top melody quarters, V1 middle quarters a register
// below (intervals chosen imperfect against V0 so no parallel guard fires),
// V2 a clean whole-note bass. Used to observe the top-line-only restriction
// on section-cadence bars.
ComposeResult threeVoiceFixture(int bars) {
  ComposeResult r;
  const std::uint8_t top[4] = {72, 74, 76, 77};
  const std::uint8_t mid[4] = {57, 59, 60, 62};
  for (int bar = 0; bar < bars; ++bar) {
    r.notes.push_back(makeNote(barToTick(bar), kTicksPerBar, 36, 2));
    r.provenance.push_back(composeProv(2));
    for (int beat = 0; beat < 4; ++beat) {
      r.notes.push_back(
          makeNote(barToTick(bar) + beat * kTicksPerBeat, kTicksPerBeat, mid[beat], 1));
      r.provenance.push_back(composeProv(1));
      r.notes.push_back(
          makeNote(barToTick(bar) + beat * kTicksPerBeat, kTicksPerBeat, top[beat], 0));
      r.provenance.push_back(composeProv(0));
    }
  }
  r.tracks = Renderer{}.render(r.notes);
  return r;
}

}  // namespace

// An interior section cadence is a mandatory trill site for EVERY character:
// Severe (density 0, which otherwise never trills mid-piece) must place a
// trill run on the declared bar, for every seed. In a 16-bar piece bar 3 is
// neither the mid-piece boundary (bar 7) nor a density-0 8-bar site, so any
// ornament there is the section-cadence trill.
TEST(OrnamentPassTest, SectionCadenceTrillFiresForSevereMidPiece) {
  for (std::uint32_t seed = 1; seed <= 8; ++seed) {
    ComposeResult r = twoVoiceFixture(16);
    OrnamentParams p = baseParams();
    p.character = SubjectCharacter::Severe;  // ornament_density 0.
    p.seed = seed;
    p.section_cadence_ticks = {barToTick(3)};
    applyOrnamentPass(r, p, kNoSuspensions);

    std::size_t bar3_subs = 0;
    for (const auto& n : r.notes) {
      if (n.voice == 0 && n.source == BachNoteSource::Ornament && n.start_tick >= barToTick(3) &&
          n.start_tick < barToTick(4))
        ++bar3_subs;
    }
    EXPECT_GE(bar3_subs, 4u) << "section-cadence trill missing for Severe, seed " << seed;
  }
}

// Section-cadence bars are top-line-only, like the final cadence: the top
// voice carries the mandatory trill while a lower melody voice on the same
// bar stays plain for every seed.
TEST(OrnamentPassTest, SectionCadenceSiteIsTopLineOnly) {
  for (std::uint32_t seed = 1; seed <= 8; ++seed) {
    ComposeResult r = threeVoiceFixture(16);
    OrnamentParams p = baseParams();  // Playful: the densest grammar.
    p.seed = seed;
    p.section_cadence_ticks = {barToTick(3)};
    applyOrnamentPass(r, p, kNoSuspensions);

    std::size_t top_subs = 0;
    for (const auto& n : r.notes) {
      if (n.source != BachNoteSource::Ornament || n.start_tick < barToTick(3) ||
          n.start_tick >= barToTick(4))
        continue;
      if (n.voice == 0) {
        ++top_subs;
      } else {
        ADD_FAILURE() << "lower voice " << static_cast<int>(n.voice)
                      << " ornamented on the section-cadence bar, seed " << seed;
      }
    }
    EXPECT_GE(top_subs, 4u) << "top-line section-cadence trill missing, seed " << seed;
  }
}

// A section-cadence bar at or past the final cadence window is dropped: the
// output equals the run without any declared section cadence (the final
// window's own long cadential trill wins).
TEST(OrnamentPassTest, SectionCadenceInsideFinalWindowIsInert) {
  ComposeResult a = twoVoiceFixture(8);
  OrnamentParams pa = baseParams();
  applyOrnamentPass(a, pa, kNoSuspensions);

  ComposeResult b = twoVoiceFixture(8);
  OrnamentParams pb = baseParams();
  pb.section_cadence_ticks = {barToTick(6)};  // inside the final two bars.
  applyOrnamentPass(b, pb, kNoSuspensions);

  ASSERT_EQ(a.notes.size(), b.notes.size());
  for (std::size_t i = 0; i < a.notes.size(); ++i) {
    EXPECT_EQ(a.notes[i].start_tick, b.notes[i].start_tick) << "note " << i;
    EXPECT_EQ(a.notes[i].pitch, b.notes[i].pitch) << "note " << i;
    EXPECT_EQ(a.notes[i].duration, b.notes[i].duration) << "note " << i;
  }
}

// --- Restless quarter-note boundary trill ------------------------------------

// The Restless boundary trill fires on quarter-note tones (not only half-or-
// longer): across a seed family at least one phrase-boundary quarter expands
// to a trill run (5+ sub-notes) instead of the 3-note mordent.
TEST(OrnamentPassTest, RestlessQuarterBoundaryTrillFires) {
  bool found_trill = false;
  for (std::uint32_t seed = 1; seed <= 16 && !found_trill; ++seed) {
    ComposeResult r = fallingThirdBoundaryFixture(kTicksPerBeat);
    OrnamentParams p = baseParams();
    p.character = SubjectCharacter::Restless;
    p.seed = seed;
    applyOrnamentPass(r, p, kNoSuspensions);
    for (int bar : {3, 7, 11}) {
      std::size_t group = 0;
      for (const auto& n : r.notes) {
        if (n.voice == 0 && n.source == BachNoteSource::Ornament &&
            n.start_tick >= barToTick(bar) && n.start_tick < barToTick(bar) + kTicksPerBeat)
          ++group;
      }
      if (group >= 5)
        found_trill = true;
    }
  }
  EXPECT_TRUE(found_trill) << "no Restless quarter-note boundary trill fired across the seeds";
}

// --- Shipped forms: cadence landing, density order, Nachschlag ---------------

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

constexpr std::array<SubjectCharacter, 4> kAllCharacters = {{
    SubjectCharacter::Severe,
    SubjectCharacter::Noble,
    SubjectCharacter::Restless,
    SubjectCharacter::Playful,
}};

// One ornamented figure: the sub-notes that replaced one authored note.
struct OrnamentFigure {
  VoiceId voice = 0;
  Tick authored_start = 0;
  int authored_pitch = 0;
  std::vector<NoteEvent> notes;
};

// The form decorated as the product decorates it (default instrument, fixture
// context). Returns false when the form director refuses the character.
bool decorateShippedForm(FormType form, SubjectCharacter character, std::uint32_t seed,
                         ComposeResult* plain, ComposeResult* decorated, Tick* ticks_per_bar,
                         bool is_minor = false, Key tonic = Key::C, std::uint16_t target_bars = 0) {
  ComposeRequest req;
  req.form = form;
  req.tonic = tonic;
  req.target_bars = target_bars;
  req.is_minor = is_minor;
  req.character = character;
  req.seed = seed;
  HarnessFixture fx;
  if (buildFormFixture(req, &fx) != FormDirectorStatus::Ok)
    return false;
  *plain = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
  *decorated = *plain;
  OrnamentParams params;
  params.character = character;
  params.instrument = defaultInstrumentForForm(form);
  params.tonic = tonic;
  params.mode = is_minor ? detail::Mode::Minor : detail::Mode::Major;
  params.seed = seed;
  Tick end = 0;
  for (const NoteEvent& note : plain->notes)
    end = std::max(end, note.start_tick + note.duration);
  resolveFixtureOrnamentContext(fx, form, end, &params);
  applyOrnamentPass(*decorated, params, fx.material.suspension_patterns);
  *ticks_per_bar = fx.harmony.ticksPerBar();
  return true;
}

std::vector<OrnamentFigure> ornamentFigures(const ComposeResult& result) {
  std::vector<OrnamentFigure> figures;
  for (std::size_t idx = 0; idx < result.notes.size(); ++idx) {
    const NoteProvenance& prov = result.provenance[idx];
    if (prov.source != NoteSource::Ornament)
      continue;
    const NoteEvent& note = result.notes[idx];
    auto found = std::find_if(figures.begin(), figures.end(), [&](const OrnamentFigure& fig) {
      return fig.voice == note.voice && fig.authored_start == prov.authored_start_tick;
    });
    if (found == figures.end()) {
      figures.push_back({note.voice, prov.authored_start_tick, prov.authored_pitch, {}});
      found = figures.end() - 1;
    }
    found->notes.push_back(note);
  }
  for (OrnamentFigure& fig : figures) {
    std::sort(fig.notes.begin(), fig.notes.end(), [](const NoteEvent& lhs, const NoteEvent& rhs) {
      return lhs.start_tick < rhs.start_tick;
    });
  }
  return figures;
}

// Upper, main, lower in thirty-seconds, then the main tone held.
bool isTurn(const OrnamentFigure& fig) {
  if (fig.notes.size() != 4)
    return false;
  for (std::size_t idx = 0; idx < 3; ++idx) {
    if (fig.notes[idx].duration != duration::kThirtySecondNote)
      return false;
  }
  return fig.notes[3].duration > duration::kThirtySecondNote &&
         fig.notes[0].pitch > fig.authored_pitch && fig.notes[1].pitch == fig.authored_pitch &&
         fig.notes[2].pitch < fig.authored_pitch && fig.notes[3].pitch == fig.authored_pitch;
}

// Each pitch that is the lowest another voice sounds at some tick of `tone`, below it.
std::vector<int> bassTonesUnder(const ComposeResult& result, const NoteEvent& tone) {
  std::vector<int> basses;
  const Tick tone_end = tone.start_tick + tone.duration;
  std::vector<NoteEvent> near;
  for (const NoteEvent& note : result.notes) {
    if (note.voice != tone.voice && note.start_tick < tone_end &&
        note.start_tick + note.duration > tone.start_tick)
      near.push_back(note);
  }
  for (Tick tick = tone.start_tick; tick < tone_end; ++tick) {
    int bass = -1;
    for (const NoteEvent& note : near) {
      if (note.start_tick > tick || note.start_tick + note.duration <= tick)
        continue;
      if (bass < 0 || note.pitch < bass)
        bass = note.pitch;
    }
    if (bass >= 0 && bass < tone.pitch && (basses.empty() || basses.back() != bass))
      basses.push_back(bass);
  }
  return basses;
}

}  // namespace

// The cadential trill sits on the penultimate bar's landing tone, on whichever
// beat it starts: the longest top-line tone of a quarter or longer there.
TEST(OrnamentPassTest, FinalCadenceTrillLandsOnTheCadentialToneInEveryForm) {
  std::size_t checked = 0;
  for (const FormType form : kAllForms) {
    for (const SubjectCharacter character : kAllCharacters) {
      for (std::uint32_t seed = 1; seed <= 3; ++seed) {
        ComposeResult plain;
        ComposeResult decorated;
        Tick tpb = 0;
        if (!decorateShippedForm(form, character, seed, &plain, &decorated, &tpb))
          continue;
        Tick end = 0;
        for (const NoteEvent& note : plain.notes)
          end = std::max(end, note.start_tick + note.duration);
        const Tick cadence_bar = (end + tpb - 1) / tpb - 2;
        const bool multi_voice =
            std::any_of(plain.notes.begin(), plain.notes.end(),
                        [&](const NoteEvent& note) { return note.voice != plain.notes[0].voice; });
        const NoteEvent* landing = nullptr;
        for (const NoteEvent& note : plain.notes) {
          if (note.start_tick / tpb != cadence_bar || note.duration < kTicksPerBeat)
            continue;
          bool top = true;
          bool above_bass = !multi_voice;
          for (const NoteEvent& other : plain.notes) {
            if (other.voice == note.voice || other.start_tick > note.start_tick ||
                other.start_tick + other.duration <= note.start_tick)
              continue;
            top = top && other.pitch <= note.pitch;
            above_bass = above_bass || other.pitch < note.pitch;
          }
          if (!top || !above_bass)
            continue;
          if (landing == nullptr || note.duration > landing->duration ||
              (note.duration == landing->duration && note.start_tick > landing->start_tick))
            landing = &note;
        }
        if (landing == nullptr)
          continue;  // no top-line tone of a quarter or longer to trill.
        ++checked;
        bool trilled = false;
        for (const OrnamentFigure& fig : ornamentFigures(decorated)) {
          trilled = trilled || (fig.voice == landing->voice &&
                                fig.authored_start == landing->start_tick && fig.notes.size() >= 4);
        }
        EXPECT_TRUE(trilled) << formTypeToString(form) << " " << subjectCharacterToString(character)
                             << " seed " << seed << ": no trill on the landing at tick "
                             << landing->start_tick;
      }
    }
  }
  EXPECT_GT(checked, 90u);
}

// Playful is the ornament-rich character, Severe the bare one; Noble and
// Restless sit between at one density tier.
TEST(OrnamentPassTest, TrioSonataOrnamentCountsFollowCharacterDensity) {
  for (std::uint32_t seed = 1; seed <= 3; ++seed) {
    std::array<std::size_t, 4> sites{};
    for (std::size_t chr = 0; chr < kAllCharacters.size(); ++chr) {
      ComposeResult plain;
      ComposeResult decorated;
      Tick tpb = 0;
      ASSERT_TRUE(decorateShippedForm(FormType::TrioSonata, kAllCharacters[chr], seed, &plain,
                                      &decorated, &tpb));
      sites[chr] = ornamentFigures(decorated).size();
    }
    // kAllCharacters order: Severe, Noble, Restless, Playful.
    EXPECT_LE(sites[0], sites[1]) << "seed " << seed;
    EXPECT_LE(sites[0], sites[2]) << "seed " << seed;
    EXPECT_LE(sites[1], sites[3]) << "seed " << seed;
    EXPECT_LE(sites[2], sites[3]) << "seed " << seed;
    EXPECT_GT(sites[3], 0u) << "seed " << seed;
  }
}

// The guards read no step out of a figure, because every figure closes on the written tone.
TEST(OrnamentPassTest, EveryFigureClosesOnTheWrittenToneInShippedForms) {
  for (const FormType form : kAllForms) {
    std::size_t figures = 0;
    for (const SubjectCharacter character : kAllCharacters) {
      if (!isFormCharacterCompatible(form, character))
        continue;
      for (std::uint32_t seed = 1; seed <= 3; ++seed) {
        ComposeResult plain;
        ComposeResult decorated;
        Tick tpb = 0;
        ASSERT_TRUE(decorateShippedForm(form, character, seed, &plain, &decorated, &tpb))
            << formTypeToString(form) << " " << subjectCharacterToString(character) << " seed "
            << seed;
        for (const OrnamentFigure& fig : ornamentFigures(decorated)) {
          ++figures;
          EXPECT_EQ(fig.notes.back().pitch, fig.authored_pitch)
              << formTypeToString(form) << " " << subjectCharacterToString(character) << " seed "
              << seed << " voice " << int{fig.voice} << " tick " << fig.authored_start;
        }
      }
    }
    EXPECT_GT(figures, 0u) << formTypeToString(form) << " ships no figure to read";
  }
}

// A trill's Nachschlag turns from the main tone, whatever the number of
// alternation slots: ... main, lower, main.
TEST(OrnamentPassTest, NachschlagTurnsFromTheMainToneInShippedForms) {
  std::size_t trills = 0;
  for (const FormType form : kAllForms) {
    for (const SubjectCharacter character : kAllCharacters) {
      for (std::uint32_t seed = 1; seed <= 3; ++seed) {
        ComposeResult plain;
        ComposeResult decorated;
        Tick tpb = 0;
        if (!decorateShippedForm(form, character, seed, &plain, &decorated, &tpb))
          continue;
        for (const OrnamentFigure& fig : ornamentFigures(decorated)) {
          const std::size_t size = fig.notes.size();
          if (size < 4 || fig.notes[size - 2].pitch >= fig.notes[size - 1].pitch)
            continue;  // not a figure that closes on a lower-neighbour turn.
          ++trills;
          EXPECT_EQ(fig.notes[size - 1].pitch, fig.authored_pitch);
          EXPECT_EQ(fig.notes[size - 3].pitch, fig.authored_pitch)
              << formTypeToString(form) << " seed " << seed << " voice " << int{fig.voice}
              << " tick " << fig.authored_start << ": the Nachschlag skips the main tone";
        }
      }
    }
  }
  EXPECT_GT(trills, 0u);
}

// Every turn that ships keeps its auxiliaries off a tritone with the bass over their whole
// length, save the lower one a semitone below the note.
TEST(OrnamentPassTest, ShippedTurnsMeetNoTritoneButTheSemitoneBelow) {
  std::size_t turns_over_bass = 0;
  std::size_t semitone_tritones = 0;
  for (const FormType form : kAllForms) {
    for (const SubjectCharacter character : kAllCharacters) {
      for (std::uint32_t seed = 1; seed <= 6; ++seed) {
        const bool is_minor = seed % 2 == 0;
        ComposeResult plain;
        ComposeResult decorated;
        Tick tpb = 0;
        if (!decorateShippedForm(form, character, seed, &plain, &decorated, &tpb, is_minor))
          continue;
        for (const OrnamentFigure& fig : ornamentFigures(decorated)) {
          if (!isTurn(fig))
            continue;
          bool over_bass = false;
          for (const std::size_t idx : {std::size_t{0}, std::size_t{2}}) {
            const NoteEvent& tone = fig.notes[idx];
            for (const int bass : bassTonesUnder(decorated, tone)) {
              over_bass = true;
              if ((int{tone.pitch} - bass) % 12 != 6)
                continue;
              EXPECT_EQ(int{tone.pitch} - fig.authored_pitch, -1)
                  << formTypeToString(form) << " " << subjectCharacterToString(character)
                  << " seed " << seed << " voice " << int{fig.voice} << " tick " << tone.start_tick
                  << ": auxiliary " << int{tone.pitch} << " over " << bass;
              ++semitone_tritones;
            }
          }
          turns_over_bass += over_bass ? 1 : 0;
        }
      }
    }
  }
  EXPECT_GT(turns_over_bass, 0u);
  EXPECT_GT(semitone_tritones, 0u) << "no site shows the allowed auxiliary";
}

namespace {

struct LowestTone {
  int pitch = 128;
  VoiceId voice = 0;
};

LowestTone lowestAt(const std::vector<NoteEvent>& notes, Tick tick) {
  LowestTone lowest;
  for (const NoteEvent& note : notes) {
    if (note.start_tick <= tick && tick < note.start_tick + note.duration &&
        int{note.pitch} < lowest.pitch)
      lowest = {note.pitch, note.voice};
  }
  return lowest;
}

// The fourth over the bass included.
bool dissonantOver(int bass, int pitch) {
  const int above = (pitch - bass) % 12;
  return above != 0 && above != 3 && above != 4 && above != 7 && above != 8 && above != 9;
}

// The onset of the figure's written tone where the figure opens on a dissonance with the bass that
// this tone does not resolve: another bass has come, and it is dissonant with that too. Counts the
// dissonant openings another bass comes under into `moved`.
std::optional<Tick> unresolvedLanding(const ComposeResult& result, const OrnamentFigure& figure,
                                      std::size_t* moved) {
  const NoteEvent& opening = figure.notes.front();
  const int bass = lowestAt(result.notes, opening.start_tick).pitch;
  if (opening.pitch == figure.authored_pitch ||
      bass >= std::min(int{opening.pitch}, figure.authored_pitch) ||
      !dissonantOver(bass, opening.pitch))
    return std::nullopt;
  const Tick landing =
      std::find_if(figure.notes.begin(), figure.notes.end(), [&](const NoteEvent& tone) {
        return tone.pitch == figure.authored_pitch;
      })->start_tick;
  const int bass_under = lowestAt(result.notes, landing).pitch;
  if (bass_under == bass)
    return std::nullopt;
  ++*moved;
  if (!dissonantOver(bass_under, figure.authored_pitch))
    return std::nullopt;
  return landing;
}

// Whether the lines before decoration go on from `landing` into a consonance. The first voice to
// move decides: the lowest by a step under the written tone, or the figure's own voice by a step,
// or both at once by a step. Where they go together and the lowest leaps, the figure's voice steps
// on from the minor seventh over it.
bool resolvesAfter(const std::vector<NoteEvent>& plain, const OrnamentFigure& figure,
                   Tick landing) {
  std::vector<NoteEvent> line;
  for (const NoteEvent& note : plain) {
    if (note.voice == figure.voice && note.start_tick >= figure.authored_start)
      line.push_back(note);
  }
  std::sort(line.begin(), line.end(), [](const NoteEvent& lhs, const NoteEvent& rhs) {
    return lhs.start_tick < rhs.start_tick;
  });
  constexpr Tick kSeam = duration::kThirtySecondNote;
  std::size_t next = 1;
  Tick end = line.front().start_tick + line.front().duration;
  while (next < line.size() && line[next].pitch == line.front().pitch &&
         line[next].start_tick <= end + kSeam) {
    end = line[next].start_tick + line[next].duration;
    ++next;
  }
  const LowestTone under = lowestAt(plain, landing);
  const auto steps = [](int from, int onto) { return from != onto && std::abs(onto - from) <= 2; };
  for (Tick tick = landing + 1; tick < end; ++tick) {
    const LowestTone onward = lowestAt(plain, tick);
    if (onward.pitch == under.pitch)
      continue;
    return onward.voice == under.voice && steps(under.pitch, onward.pitch) &&
           !dissonantOver(onward.pitch, figure.authored_pitch);
  }
  if (next == line.size() || line[next].start_tick > end + kSeam)
    return false;
  const LowestTone onward = lowestAt(plain, line[next].start_tick);
  const bool bass_leaps = onward.pitch != under.pitch &&
                          !(onward.voice == under.voice && steps(under.pitch, onward.pitch));
  return onward.voice != figure.voice && !dissonantOver(onward.pitch, line[next].pitch) &&
         steps(figure.authored_pitch, line[next].pitch) &&
         (!bass_leaps || (figure.authored_pitch - under.pitch) % 12 == 10);
}

// Figures of one kind by how they open.
struct Openings {
  int off_written = 0;  ///< On another tone than the written one.
  int on_written = 0;
};

constexpr std::size_t kLeanTones = 2;
constexpr std::size_t kSlideTones = 3;
constexpr std::size_t kTurnTones = 4;
constexpr std::size_t kTrillTones = 5;  // or more.

// The figures of `tones` tones a note of `length` ticks at `pitch` takes on the downbeat, or after
// a quarter at `lead` when that is not 0, over a bass that alternates `first` and `next`, a stroke
// every `stroke` ticks, or stays on `next` once there where it does not come back. The cadence's
// two bars are left out: their trill may open from below.
Openings openingsOverBass(SubjectCharacter character, std::size_t tones, std::uint8_t lead,
                          std::uint8_t pitch, std::uint8_t first, std::uint8_t next, Tick stroke,
                          Tick length = duration::kHalfNote, bool comes_back = true) {
  Openings openings;
  for (std::uint32_t seed = 1; seed <= 16; ++seed) {
    ComposeResult r;
    const auto add = [&](const NoteEvent& note) {
      r.notes.push_back(note);
      r.provenance.push_back(composeProv(note.voice));
    };
    for (int bar = 0; bar < 16; ++bar) {
      const Tick start = barToTick(bar);
      const Tick upbeat = lead == 0 ? 0 : kTicksPerBeat;
      for (Tick at = 0; at < kTicksPerBar; at += stroke) {
        // The bass counts from the written note, so its first stroke lies under it.
        const Tick from_written = at + kTicksPerBar - upbeat;
        const Tick strokes = from_written % kTicksPerBar / stroke;
        const bool on_first = comes_back ? strokes % 2 == 0 : strokes == 0;
        add(makeNote(start + at, std::min(stroke, kTicksPerBar - at), on_first ? first : next, 1));
      }
      if (lead != 0)
        add(makeNote(start, upbeat, lead, 0));
      add(makeNote(start + upbeat, length, pitch, 0));
      add(makeNote(start + upbeat + length, kTicksPerBar - upbeat - length, pitch, 0));
    }
    r.tracks = Renderer{}.render(r.notes);
    OrnamentParams p = baseParams();
    p.character = character;
    p.seed = seed;
    applyOrnamentPass(r, p, kNoSuspensions);
    for (const OrnamentFigure& figure : ornamentFigures(r)) {
      if (figure.voice != 0 ||
          figure.authored_start % kTicksPerBar != (lead == 0 ? 0 : kTicksPerBeat))
        continue;
      if (std::min(figure.notes.size(), kTrillTones) != tones ||
          figure.authored_start >= barToTick(14))
        continue;
      const NoteEvent& opening = figure.notes.front();
      if (opening.pitch != figure.authored_pitch)
        ++openings.off_written;
      else
        ++openings.on_written;
    }
  }
  return openings;
}

constexpr std::uint8_t kNoLead = 0;
constexpr int kNoAuxiliary = -1;  // the tones at an auxiliary are not counted

// How the trills on a half note `main` open in a C minor line that comes to it from `before` and
// goes on to `onward`, over a G that `bass_before` leads to, and how many tones they sound at
// `auxiliary`.
struct TrillsBetween {
  int on_written = 0;
  int off_written = 0;
  int auxiliaries = 0;
};
TrillsBetween trillsBetween(std::uint8_t before, std::uint8_t main, std::uint8_t onward,
                            int auxiliary, std::uint8_t bass_before = 43) {
  HarmonicPlan plan;
  plan.is_minor = true;
  TrillsBetween trills;
  for (std::uint32_t seed = 1; seed <= 16; ++seed) {
    ComposeResult r;
    for (int bar = 0; bar < 16; ++bar) {
      const Tick start = barToTick(bar);
      for (const NoteEvent& note :
           {makeNote(start, kTicksPerBeat * 3, 43, 1),
            makeNote(start + kTicksPerBeat * 3, kTicksPerBeat, bass_before, 1),
            makeNote(start, kTicksPerBeat * 2, main, 0),
            makeNote(start + kTicksPerBeat * 2, kTicksPerBeat, onward, 0),
            makeNote(start + kTicksPerBeat * 3, kTicksPerBeat, before, 0)}) {
        r.notes.push_back(note);
        r.provenance.push_back(composeProv(note.voice));
      }
    }
    r.tracks = Renderer{}.render(r.notes);
    OrnamentParams p = baseParams();
    p.mode = detail::Mode::Minor;
    p.harmonic_plan = &plan;
    p.seed = seed;
    applyOrnamentPass(r, p, kNoSuspensions);
    // The first bar is come to from nothing, and a cadence trill may open from below.
    for (const OrnamentFigure& figure : ornamentFigures(r)) {
      if (figure.voice != 0 || figure.authored_start % kTicksPerBar != 0 ||
          figure.authored_start < barToTick(1) || figure.authored_start >= barToTick(14) ||
          figure.notes.size() < kTrillTones)
        continue;
      ++(figure.notes.front().pitch == main ? trills.on_written : trills.off_written);
      trills.auxiliaries += static_cast<int>(std::count_if(
          figure.notes.begin(), figure.notes.end(),
          [&](const NoteEvent& note) { return static_cast<int>(note.pitch) == auxiliary; }));
    }
  }
  return trills;
}

}  // namespace

// A trill whose upper tone is dissonant with a bass that moves on in eighths opens on its written
// tone where that would land in a dissonance too, though the bass runs with the upper tone.
TEST(OrnamentPassTest, TrillOpensOnTheWrittenToneWhereTheBassLeavesItUnresolved) {
  struct Row {
    std::uint8_t first;
    std::uint8_t next;
    Tick stroke;
    Tick length;
    bool comes_back;
    bool reopens;
    const char* what;
  };
  constexpr Tick kEighths = duration::kEighthNote;
  constexpr Tick kDottedEighths = kEighths + duration::kSixteenthNote;
  constexpr Tick kHalf = duration::kHalfNote;
  constexpr Tick kDottedHalf = kHalf + duration::kQuarterNote;
  for (const Row& row : {
           Row{47, 48, kEighths, kHalf, true, true, "fourth, then a second"},
           Row{50, 57, kEighths, kHalf, true, true, "second, then a fourth"},
           Row{53, 57, kEighths, kHalf, true, true, "seventh, then a fourth"},
           Row{50, 52, kEighths, kHalf, false, true, "octaves if its upper tone ran with the bass"},
           Row{50, 52, kDottedEighths, kDottedHalf, false, true, "the same under a dotted half"},
           Row{47, 59, kEighths, kHalf, true, false, "fourth, then a third"},
           Row{47, 47, kEighths, kHalf, true, false, "fourth over a repeated bass"},
           Row{47, 48, duration::kQuarterNote, kHalf, true, false, "fourth over a held bass"},
           Row{48, 57, kEighths, kHalf, true, false, "third"},
       }) {
    const Openings openings =
        openingsOverBass(SubjectCharacter::Playful, kTrillTones, kNoLead,
                         /*pitch=*/62, row.first, row.next, row.stroke, row.length, row.comes_back);
    EXPECT_GT(row.reopens ? openings.on_written : openings.off_written, 0) << row.what;
    EXPECT_EQ(row.reopens ? openings.off_written : openings.on_written, 0) << row.what;
  }
}

// E flat stands above 74 in C minor. A trill opens on it, or on the written tone where that is
// nearer to a line a seventh away, or where E flat goes up to E natural.
TEST(OrnamentPassTest, TrillOpensOnTheWrittenToneWhereASeventhOrAChromaticStepLeadsToTheUpper) {
  struct Row {
    std::uint8_t before;
    std::uint8_t onward;
    bool on_written;
    const char* what;
  };
  for (const Row& row : {
           Row{67, 72, false, "a sixth up"},
           Row{66, 72, false, "nine semitones up"},
           Row{65, 72, true, "a minor seventh up"},
           Row{64, 72, true, "a major seventh up"},
           Row{63, 72, false, "an octave up"},
           Row{62, 72, false, "a ninth up"},
           Row{86, 72, false, "eleven semitones down, the written tone an octave"},
           Row{75, 76, true, "E flat, the figure's upper tone E natural"},
           Row{75, 72, false, "E flat, the figure's upper tone the same"},
           Row{76, 72, false, "E natural, the figure's upper tone E flat"},
           Row{72, 76, false, "a step below the written tone"},
       }) {
    const TrillsBetween trills = trillsBetween(row.before, /*main=*/74, row.onward, 75);
    EXPECT_GT(row.on_written ? trills.on_written : trills.off_written, 0) << row.what;
    EXPECT_EQ(row.on_written ? trills.off_written : trills.on_written, 0) << row.what;
  }
}

// D over a G the bass steps up to is a hidden fifth, which the auxiliary covers.
TEST(OrnamentPassTest, TrillKeepsItsAuxiliaryWhereTheWrittenToneArrivesOnAHiddenPerfect) {
  const TrillsBetween trills =
      trillsBetween(/*before=*/65, /*main=*/74, /*onward=*/72, 75, /*bass_before=*/41);
  EXPECT_GT(trills.off_written, 0);
  EXPECT_EQ(trills.on_written, 0);
}

// The line comes to the auxiliary by a minor seventh. The written tone, struck over G, is a fourth
// or a ninth there: a trill opens on it where the line steps on into a consonance, and keeps its
// auxiliary where the line leaves the dissonance open.
TEST(OrnamentPassTest, TrillKeepsItsAuxiliaryWhereTheWrittenToneStrikesADissonanceLeftOpen) {
  struct Row {
    std::uint8_t before;
    std::uint8_t main;
    std::uint8_t onward;
    bool on_written;
    const char* what;
  };
  for (const Row& row : {
           Row{64, 72, 71, true, "a fourth, down a step to a third"},
           Row{64, 72, 79, false, "a fourth, up to an octave by leap"},
           Row{64, 72, 77, false, "a fourth, up to a seventh"},
           Row{60, 68, 67, true, "a ninth, down a step to an octave"},
           Row{60, 68, 74, false, "a ninth, up to a fifth by leap"},
       }) {
    const TrillsBetween trills = trillsBetween(row.before, row.main, row.onward, kNoAuxiliary);
    EXPECT_GT(row.on_written ? trills.on_written : trills.off_written, 0) << row.what;
    EXPECT_EQ(row.on_written ? trills.off_written : trills.on_written, 0) << row.what;
  }
}

// Two voices trill on one beat, the upper's auxiliary a seventh up. Opened on its written tone
// it would run in perfect intervals with the lower trill, so both stand as they are. One known
// place: prelude and fugue, restless, G major, 128 bars, seed 1.
TEST(OrnamentPassTest, NoFigureGivesWayToATrillThatWouldOpenOnItsWrittenTone) {
  ComposeResult plain;
  ComposeResult decorated;
  Tick ticks_per_bar = 0;
  ASSERT_TRUE(decorateShippedForm(FormType::PreludeAndFugue, SubjectCharacter::Restless, 1, &plain,
                                  &decorated, &ticks_per_bar, /*is_minor=*/false, Key::G, 128));
  const Tick beat = 79 * ticks_per_bar;
  std::vector<VoiceId> trilling;
  for (const OrnamentFigure& figure : ornamentFigures(decorated)) {
    if (figure.authored_start == beat && figure.notes.size() >= kTrillTones)
      trilling.push_back(figure.voice);
  }
  std::sort(trilling.begin(), trilling.end());
  EXPECT_EQ(trilling, (std::vector<VoiceId>{0, 1}));
}

// F to E natural is a major seventh, which a trill may not open by; opened on the written tone, it
// takes E natural inside, for the line goes on to it.
TEST(OrnamentPassTest, TrillOpenedOnTheWrittenToneTakesTheInflectionTheLineGoesOnTo) {
  EXPECT_GT(trillsBetween(/*before=*/65, /*main=*/74, /*onward=*/76, 76).auxiliaries, 0);
  EXPECT_EQ(trillsBetween(/*before=*/65, /*main=*/74, /*onward=*/76, 75).auxiliaries, 0);
}

bool isSlide(const OrnamentFigure& figure) {
  return figure.notes.size() == kSlideTones && figure.notes[0].pitch < figure.notes[1].pitch &&
         figure.notes[1].pitch < figure.notes[2].pitch;
}

// Whether `figure` opens a fourth over the lowest tone, struck with it or, with `struck` false,
// held from before.
bool opensOnFourth(const ComposeResult& result, const OrnamentFigure& figure, bool struck) {
  const NoteEvent& opening = figure.notes.front();
  const LowestTone lowest = lowestAt(result.notes, opening.start_tick);
  if ((int{opening.pitch} - lowest.pitch) % 12 != 5)
    return false;
  return struck == std::any_of(result.notes.begin(), result.notes.end(), [&](const auto& note) {
           return note.voice == lowest.voice && note.start_tick == opening.start_tick;
         });
}

// The slides two upper lines take when both leap up over a bass that strikes with them: the top one
// from 71 to 76 through 72, the middle one from 62 to 67 through 64. Under a plain 76 the middle
// slide would open on a hidden octave, so it is only let in beside the top one.
struct SlidesOfTwo {
  int top = 0;
  int middle_beside_it = 0;
  int middle_alone = 0;  ///< Under a top line left plain.
};
SlidesOfTwo slidesOfTwoLines(std::uint8_t bass) {
  SlidesOfTwo slides;
  for (std::uint32_t seed = 1; seed <= 64; ++seed) {
    ComposeResult r;
    for (int bar = 0; bar < 16; ++bar) {
      const Tick start = barToTick(bar);
      const Tick arrival = start + kTicksPerBeat * 2;
      for (const NoteEvent& note :
           {makeNote(start, kTicksPerBeat * 2, 71, 0), makeNote(start, kTicksPerBeat * 2, 62, 1),
            makeNote(start, kTicksPerBeat * 2, 50, 2), makeNote(arrival, kTicksPerBeat * 2, 76, 0),
            makeNote(arrival, kTicksPerBeat * 2, 67, 1),
            makeNote(arrival, kTicksPerBeat * 2, bass, 2)}) {
        r.notes.push_back(note);
        r.provenance.push_back(composeProv(note.voice));
      }
    }
    r.tracks = Renderer{}.render(r.notes);
    OrnamentParams p = baseParams();  // Playful: the slide belongs to its vocabulary.
    p.seed = seed;
    applyOrnamentPass(r, p, kNoSuspensions);
    const std::vector<OrnamentFigure> figures = ornamentFigures(r);
    for (const OrnamentFigure& figure : figures) {
      if (!isSlide(figure))
        continue;
      if (figure.voice == 0) {
        ++slides.top;
        continue;
      }
      const auto above = std::find_if(figures.begin(), figures.end(), [&](const auto& other) {
        return other.voice == 0 && other.authored_start == figure.authored_start;
      });
      if (above == figures.end())
        ++slides.middle_alone;
      else if (isSlide(*above))
        ++slides.middle_beside_it;
    }
  }
  return slides;
}

// A slide that would open a fourth over a bass struck with it is left out, and with it the slide
// under it that only stood beside it. Over a bass a third below, both stand.
TEST(OrnamentPassTest, SlideOnAStruckFourthGoesPlainWithTheOneItCovered) {
  const SlidesOfTwo over_third = slidesOfTwoLines(/*bass=*/45);
  EXPECT_GT(over_third.top, 0);
  EXPECT_GT(over_third.middle_beside_it, 0);
  EXPECT_EQ(over_third.middle_alone, 0);
  const SlidesOfTwo over_fourth = slidesOfTwoLines(/*bass=*/43);
  EXPECT_EQ(over_fourth.top, 0);
  EXPECT_EQ(over_fourth.middle_alone, 0);
}

// No slide that ships on a quarter beat opens a fourth over a bass struck with it, whatever the
// character. Over a held bass, where Bach writes them, such slides stay.
TEST(OrnamentPassTest, ShippedSlidesOpenOnNoFourthOverAStruckBass) {
  constexpr std::uint16_t kBars = 64;
  std::size_t slides = 0;
  std::size_t held_fourths = 0;
  for (const FormType form : kAllForms) {
    for (const SubjectCharacter character : kAllCharacters) {
      std::size_t of_character = 0;
      for (std::uint32_t seed = 9; seed <= 12; ++seed) {
        for (const bool is_minor : {false, true}) {
          ComposeResult plain;
          ComposeResult decorated;
          Tick tpb = 0;
          if (!decorateShippedForm(form, character, seed, &plain, &decorated, &tpb, is_minor,
                                   test::shippedTonic(seed), kBars))
            continue;
          for (const OrnamentFigure& figure : ornamentFigures(decorated)) {
            if (!isSlide(figure))
              continue;
            ++of_character;
            held_fourths += opensOnFourth(decorated, figure, /*struck=*/false) ? 1 : 0;
            if (figure.authored_start % kTicksPerBeat != 0)
              continue;
            EXPECT_FALSE(opensOnFourth(decorated, figure, /*struck=*/true))
                << formTypeToString(form) << " " << subjectCharacterToString(character)
                << (is_minor ? " minor" : " major") << " seed " << seed << " voice "
                << int{figure.voice} << " tick " << figure.authored_start;
          }
        }
      }
      if (of_character > 0)
        std::printf("[slide-opening] %-20s %-10s slides %zu\n", formTypeToString(form),
                    subjectCharacterToString(character), of_character);
      slides += of_character;
    }
  }
  std::printf("[slide-opening] slides %zu, on a fourth over a held bass %zu\n", slides,
              held_fourths);
  EXPECT_GT(slides, held_fourths);
  EXPECT_GT(held_fourths, 0u);
}

// A lean, a turn and a slide have no other opening. Where the bass that comes under the written
// tone steps back to a consonance, they stay; where it leaps on, they are not placed.
TEST(OrnamentPassTest, ShortFigureIsNotPlacedWhereNothingResolvesItsLanding) {
  struct Bass {
    std::uint8_t first;
    std::uint8_t next;
  };
  struct Row {
    SubjectCharacter character;
    std::size_t tones;
    std::uint8_t lead;
    std::uint8_t pitch;
    Bass steps_back;
    Bass leaps_back;
    Tick written;  ///< From the opening to the written tone.
    const char* what;
  };
  for (const Row& row : {
           Row{SubjectCharacter::Severe,
               kLeanTones,
               kNoLead,
               62,
               {47, 48},
               {47, 57},
               duration::kQuarterNote,
               "lean"},
           Row{SubjectCharacter::Noble,
               kTurnTones,
               kNoLead,
               72,
               {48, 50},
               {48, 55},
               duration::kThirtySecondNote,
               "turn"},
           Row{SubjectCharacter::Playful,
               kSlideTones,
               57,
               64,
               {49, 47},
               {49, 54},
               duration::kSixteenthNote,
               "slide"},
       }) {
    const auto placed = [&](const Bass& bass, Tick stroke) {
      return openingsOverBass(row.character, row.tones, row.lead, row.pitch, bass.first, bass.next,
                              stroke)
          .off_written;
    };
    EXPECT_GT(placed(row.steps_back, row.written), 0) << row.what << " over a bass that steps on";
    EXPECT_EQ(placed(row.leaps_back, row.written), 0) << row.what << " over a bass that leaps on";
    EXPECT_GT(placed(row.leaps_back, 2 * row.written), 0) << row.what << " over a held bass";
  }
}

namespace {

// The leans on a half note `written` that a bass `under` comes under, where both lines go on
// together at the half bar, to `onward` over `bass_onward`.
int leansLeftTogether(std::uint8_t written, std::uint8_t onward, std::uint8_t under,
                      std::uint8_t bass_onward) {
  int leans = 0;
  for (std::uint32_t seed = 1; seed <= 16; ++seed) {
    ComposeResult r;
    for (int bar = 0; bar < 16; ++bar) {
      const Tick start = barToTick(bar);
      for (const NoteEvent& note :
           {makeNote(start, kTicksPerBeat, 48, 1),
            makeNote(start + kTicksPerBeat, kTicksPerBeat, under, 1),
            makeNote(start + kTicksPerBeat * 2, kTicksPerBeat * 2, bass_onward, 1),
            makeNote(start, kTicksPerBeat * 2, written, 0),
            makeNote(start + kTicksPerBeat * 2, kTicksPerBeat * 2, onward, 0)}) {
        r.notes.push_back(note);
        r.provenance.push_back(composeProv(note.voice));
      }
    }
    r.tracks = Renderer{}.render(r.notes);
    OrnamentParams p = baseParams();
    p.character = SubjectCharacter::Severe;
    p.seed = seed;
    applyOrnamentPass(r, p, kNoSuspensions);
    for (const OrnamentFigure& figure : ornamentFigures(r)) {
      leans += figure.voice == 0 && figure.notes.size() == kLeanTones &&
                       figure.authored_start % kTicksPerBar == 0
                   ? 1
                   : 0;
    }
  }
  return leans;
}

}  // namespace

// Over a bass that comes under it, a lean may stand on a dissonance both lines leave together: by
// a step each, or from a minor seventh the line steps on from while the bass leaps.
TEST(OrnamentPassTest, LeanLeftWithTheBassStepsOnFromItsDissonance) {
  // C over B, a minor second, to D over G, and C over G, a fourth, to D over B: the line steps, the
  // bass leaps.
  EXPECT_EQ(leansLeftTogether(/*written=*/72, /*onward=*/74, /*under=*/47, /*bass_onward=*/43), 0);
  EXPECT_EQ(leansLeftTogether(72, 74, 43, 47), 0);
  // C over D, a minor seventh: to B over G the line steps; to G over B it leaps over a bass that
  // leaps, and to G over C over one that steps.
  EXPECT_GT(leansLeftTogether(72, 71, 50, 43), 0);
  EXPECT_EQ(leansLeftTogether(72, 67, 50, 47), 0);
  EXPECT_EQ(leansLeftTogether(72, 67, 50, 48), 0);
  // The same seventh, both by a step.
  EXPECT_GT(leansLeftTogether(72, 71, 50, 52), 0);
}

namespace {

struct Stroke {
  std::uint8_t pitch;
  Tick duration;
};
using RepeatedBars = std::array<std::vector<Stroke>, 3>;  // From the top voice down.

// The leans on a whole note `written` of `voice` between the bars the two other voices repeat.
int leansOnWholeNote(VoiceId voice, std::uint8_t written, RepeatedBars lines, detail::Mode mode,
                     const HarmonicPlan* plan) {
  lines[voice].assign(1, Stroke{written, kTicksPerBar});
  int leans = 0;
  for (std::uint32_t seed = 1; seed <= 16; ++seed) {
    ComposeResult r;
    OrnamentParams p = baseParams();
    p.character = SubjectCharacter::Severe;
    p.mode = mode;
    p.harmonic_plan = plan;
    p.seed = seed;
    for (VoiceId line = 0; line < lines.size(); ++line) {
      if (line != voice)
        p.exempt_voices.push_back(line);
      for (int bar = 0; bar < 16; ++bar) {
        Tick start = barToTick(bar);
        for (const Stroke& stroke : lines[line]) {
          r.notes.push_back(makeNote(start, stroke.duration, stroke.pitch, line));
          r.provenance.push_back(composeProv(line));
          start += stroke.duration;
        }
        EXPECT_EQ(start, barToTick(bar + 1));
      }
    }
    r.tracks = Renderer{}.render(r.notes);
    applyOrnamentPass(r, p, kNoSuspensions);
    for (const OrnamentFigure& figure : ornamentFigures(r)) {
      if (figure.voice == voice && figure.notes.size() == kLeanTones &&
          figure.notes.front().duration == duration::kHalfNote)
        ++leans;
    }
  }
  return leans;
}

}  // namespace

// A lean held through the second beat is refused where another bass tone has come in an augmented
// fourth below it by that beat, however short it is. It stays over the tone it was struck on, over
// its own resolution, over a diminished fifth, over a tone between the beats and against a voice
// that is not the lowest.
TEST(OrnamentPassTest, LeanIsNotHeldOntoABeatOverAnAugmentedFourth) {
  constexpr Tick kSixteenth = duration::kSixteenthNote;
  constexpr Tick kEighth = duration::kEighthNote;
  constexpr Tick kDotted = kEighth + kSixteenth;
  constexpr Tick kQuarter = duration::kQuarterNote;
  constexpr Tick kHalf = duration::kHalfNote;
  const std::vector<Stroke> still = {{79, kTicksPerBar}};
  const std::vector<Stroke> leaning;
  const std::vector<Stroke> onto_b = {
      {43, kDotted}, {45, kSixteenth}, {47, kDotted}, {45, kSixteenth}, {43, kHalf}};
  const std::vector<Stroke> onto_a_flat = {
      {43, kDotted}, {41, kSixteenth}, {44, kDotted}, {41, kSixteenth}, {43, kHalf}};
  const std::vector<Stroke> onto_b_flat = {
      {48, kDotted}, {45, kSixteenth}, {46, kDotted}, {48, kSixteenth}, {46, kHalf}};
  const std::vector<Stroke> moving_top = {{76, kEighth}, {77, kEighth}, {81, kEighth},
                                          {83, kEighth}, {84, kEighth}, {83, kEighth},
                                          {81, kEighth}, {79, kEighth}};
  const std::vector<Stroke> walking_onto_f = {{45, kDotted},    {43, kSixteenth}, {41, kDotted},
                                              {43, kSixteenth}, {45, kDotted},    {52, kSixteenth},
                                              {48, kDotted},    {45, kSixteenth}};
  HarmonicPlan in_f;
  in_f.modulations.push_back({0, 0, 5, false, false, ModulationType::Phrase});
  HarmonicPlan in_g;
  in_g.modulations.push_back({0, 0, 7, false, false, ModulationType::Phrase});
  const auto leans = [&](std::uint8_t written, const std::vector<Stroke>& bass,
                         detail::Mode mode = detail::Mode::Major,
                         const HarmonicPlan* plan = nullptr) {
    return leansOnWholeNote(1, written, {{still, leaning, bass}}, mode, plan);
  };

  // B held over F2, going down to A.
  EXPECT_EQ(leansOnWholeNote(1, 57, {{moving_top, leaning, walking_onto_f}}, detail::Mode::Major,
                             nullptr),
            0);
  // F2 for a quarter, which the guard against a sustained dissonance refuses as well.
  EXPECT_EQ(leans(57, {{45, kQuarter}, {41, kQuarter}, {45, kHalf}}), 0);
  EXPECT_EQ(leans(57, {{45, kDotted}, {41, kEighth}, {45, kTicksPerBar - kDotted - kEighth}}), 0);
  // Struck over F2, which comes again on the second beat.
  EXPECT_GT(leans(57, {{41, kEighth}, {45, kEighth}, {41, kEighth}, {45, kHalf + kEighth}}), 0);
  // Between the beats, on the lean's own beat, and where the lean has gone down to A.
  EXPECT_GT(leans(57, {{45, kSixteenth}, {41, kEighth}, {45, kTicksPerBar - kDotted}}), 0);
  EXPECT_GT(leans(57, {{41, kDotted}, {45, kTicksPerBar - kDotted}}), 0);
  EXPECT_GT(leans(57, {{45, kHalf}, {41, kDotted}, {45, kHalf - kDotted}}), 0);
  // C over B2, its resolution, B then standing over F2; F over B2, a diminished fifth.
  EXPECT_GT(leans(59, onto_b), 0);
  EXPECT_GT(leans(59, {{43, kHalf + kQuarter}, {41, kDotted}, {43, kSixteenth}}), 0);
  EXPECT_GT(leans(64, onto_b), 0);
  // The same tones by the key: D over A flat or G sharp, E over B flat or A sharp.
  EXPECT_EQ(leans(60, onto_a_flat, detail::Mode::Minor), 0);
  EXPECT_GT(leans(60, onto_a_flat), 0);
  EXPECT_EQ(leans(62, onto_b_flat, detail::Mode::Major, &in_f), 0);
  EXPECT_GT(leans(62, onto_b_flat), 0);
  // A bass tone foreign to the key is spelled raised: F2 below B in G major is E sharp.
  EXPECT_GT(
      leans(57, {{45, kDotted}, {43, kSixteenth}, {41, kDotted}, {43, kSixteenth}, {45, kHalf}},
            detail::Mode::Major, &in_g),
      0);
  // B in the top voice over a middle F, D2 being the lowest.
  EXPECT_GT(leansOnWholeNote(0, 69,
                             {{leaning,
                               {{55, kQuarter}, {53, kDotted}, {55, kHalf + kSixteenth}},
                               {{38, kTicksPerBar}}}},
                             detail::Mode::Major, nullptr),
            0);
}

namespace {

// The figures on the head of bar `at`, where `lead` goes to `written` over `bass`, with `arrivals`
// as the heads a leading tone was made to rise to.
std::vector<OrnamentFigure> figuresOnHead(int at, SubjectCharacter character, std::uint32_t seed,
                                          std::uint8_t lead, std::uint8_t written,
                                          std::uint8_t bass, const std::vector<Tick>& arrivals,
                                          detail::Mode mode = detail::Mode::Major) {
  ComposeResult r;
  for (int bar = 0; bar < 16; ++bar) {
    const Tick start = barToTick(bar);
    for (const NoteEvent& note :
         {makeNote(start, kTicksPerBar, bass, 1), makeNote(start, kTicksPerBeat * 2, written, 0),
          makeNote(start + kTicksPerBeat * 2, kTicksPerBeat * 2, lead, 0)}) {
      r.notes.push_back(note);
      r.provenance.push_back(composeProv(note.voice));
    }
  }
  r.tracks = Renderer{}.render(r.notes);
  OrnamentParams p = baseParams();
  p.character = character;
  p.seed = seed;
  p.tonic_arrival_ticks = arrivals;
  p.mode = mode;
  applyOrnamentPass(r, p, kNoSuspensions);
  std::vector<OrnamentFigure> figures = ornamentFigures(r);
  figures.erase(std::remove_if(figures.begin(), figures.end(),
                               [&](const OrnamentFigure& figure) {
                                 return figure.voice != 0 || figure.authored_start != barToTick(at);
                               }),
                figures.end());
  return figures;
}

}  // namespace

// On a head a leading tone was made to rise to, a figure that opens on a ninth or fourth over the
// bass goes plain, by step or by leap. On a consonance it stays, and so does one on another head.
TEST(OrnamentPassTest, NoFigureOpensOnANinthOrFourthWhereALeadingToneArrives) {
  const std::vector<Tick> here = {barToTick(3), barToTick(7)};
  const std::vector<Tick> elsewhere = {barToTick(3), barToTick(8)};
  for (const SubjectCharacter character : {SubjectCharacter::Severe, SubjectCharacter::Noble}) {
    const auto figures = [&](std::uint8_t lead, std::uint8_t bass, const std::vector<Tick>& heads) {
      return figuresOnHead(7, character, 7, lead, /*written=*/72, bass, heads).size();
    };
    const char* name = subjectCharacterToString(character);
    EXPECT_EQ(figures(71, 48, {}), 1u) << name;
    EXPECT_EQ(figures(71, 48, elsewhere), 1u) << name;
    EXPECT_EQ(figures(71, 48, here), 0u) << name << " B to D over C";
    EXPECT_EQ(figures(71, 45, here), 0u) << name << " B to D over A";
    EXPECT_EQ(figures(76, 48, here), 0u) << name << " E to D over C";
    EXPECT_EQ(figures(71, 41, here), 1u) << name << " B to D over F";
  }
}

// In minor a figure on that head goes under the tonic to the leading tone just heard, B natural,
// and on any other head to B flat.
TEST(OrnamentPassTest, AFigureWhereALeadingToneArrivesTakesThatToneBelowTheTonic) {
  const auto below = [](const std::vector<Tick>& heads) {
    const std::vector<OrnamentFigure> figures =
        figuresOnHead(7, SubjectCharacter::Noble, 7, /*lead=*/71, /*written=*/72, /*bass=*/43,
                      heads, detail::Mode::Minor);
    if (figures.size() != 1 || !isTurn(figures.front()))
      return -1;
    return int{figures.front().notes[2].pitch};
  };
  EXPECT_EQ(below({barToTick(7)}), 71);
  EXPECT_EQ(below({barToTick(6)}), 70);
}

// In the next bar head a trill leapt into on a ninth or fourth opens on its written tone. One come
// to by step or on a consonance keeps its auxiliary, and so does one after any other bar.
TEST(OrnamentPassTest, TrillLeaptIntoFromALeadingTonesArrivalOpensOnItsWrittenTone) {
  struct Openings {
    int written = 0;
    int upper = 0;
  };
  const auto openings = [](std::uint8_t lead, std::uint8_t bass, const std::vector<Tick>& heads) {
    Openings count;
    for (std::uint32_t seed = 1; seed <= 16; ++seed) {
      for (const OrnamentFigure& figure :
           figuresOnHead(8, SubjectCharacter::Playful, seed, lead, /*written=*/64, bass, heads)) {
        if (figure.notes.size() <= kTurnTones)
          continue;
        const int opening = figure.notes.front().pitch;
        ++(opening == figure.authored_pitch ? count.written : count.upper);
      }
    }
    return count;
  };
  const std::vector<Tick> before = {barToTick(7)};
  const Openings plain = openings(60, 48, {});
  EXPECT_GT(plain.upper, 0);
  EXPECT_EQ(plain.written, 0);
  const Openings leapt = openings(60, 48, before);
  EXPECT_EQ(leapt.written, plain.upper) << "C to F over C";
  EXPECT_EQ(leapt.upper, 0) << "C to F over C";
  EXPECT_EQ(openings(67, 48, before).written, 0) << "G to F over C";
  EXPECT_GT(openings(67, 48, before).upper, 0) << "G to F over C";
  EXPECT_EQ(openings(60, 45, before).written, 0) << "C to F over A";
  EXPECT_EQ(openings(60, 48, {barToTick(6), barToTick(9)}).written, 0) << "after another bar";
}

// The passacaglia lists the heads it writes again, and what ships there and at the next heads
// keeps to that.
TEST(OrnamentPassTest, ShippedPassacagliasOpenNoNinthOrFourthWhereALeadingToneArrives) {
  test::ShippedSurface slice;
  slice.forms = {FormType::Passacaglia};
  std::size_t heads = 0;
  std::size_t figured = 0;
  std::size_t opened_on_written = 0;
  for (const test::ShippedCell& cell : test::shippedRequestCells(slice)) {
    HarnessFixture fx;
    ASSERT_EQ(buildFormFixture(cell.request, &fx), FormDirectorStatus::Ok) << test::cellName(cell);
    if (fx.tonic_arrival_ticks.empty())
      continue;
    heads += fx.tonic_arrival_ticks.size();
    ComposeResult plain;
    ComposeResult decorated;
    Tick tpb = 0;
    ASSERT_TRUE(decorateShippedForm(cell.request.form, cell.request.character, cell.request.seed,
                                    &plain, &decorated, &tpb, cell.request.is_minor,
                                    cell.request.tonic, cell.request.target_bars));
    const auto arrives = [&](Tick tick) {
      return std::find(fx.tonic_arrival_ticks.begin(), fx.tonic_arrival_ticks.end(), tick) !=
             fx.tonic_arrival_ticks.end();
    };
    for (const OrnamentFigure& figure : ornamentFigures(decorated)) {
      const Tick onset = figure.authored_start;
      const bool on_arrival = arrives(onset);
      if (!on_arrival && (onset < tpb || !arrives(onset - tpb)))
        continue;
      ++figured;
      int from = 0;
      Tick latest = 0;
      for (const NoteEvent& note : decorated.notes) {
        if (note.voice == figure.voice && note.start_tick < onset && note.start_tick >= latest) {
          latest = note.start_tick;
          from = note.pitch;
        }
      }
      const int opening = figure.notes.front().pitch;
      const int above = (opening - lowestAt(decorated.notes, onset).pitch) % 12;
      const bool stepped = std::abs(opening - from) <= interval::kMajor2nd;
      opened_on_written += !on_arrival && opening == figure.authored_pitch ? 1 : 0;
      if (on_arrival || !stepped) {
        EXPECT_TRUE(above != interval::kMajor2nd && above != interval::kPerfect4th)
            << test::cellName(cell) << " voice " << int{figure.voice} << " tick " << onset
            << " from " << from << " to " << opening;
      }
    }
  }
  std::printf(
      "[tonic-arrival] heads %zu, figures there and at the next %zu, opened on the written "
      "tone at the next %zu\n",
      heads, figured, opened_on_written);
  EXPECT_GT(heads, 0u);
  EXPECT_GT(figured, 0u);
  EXPECT_GT(opened_on_written, 0u);
}

// No trill that ships opens on a dissonance its written tone leaves unresolved, and no shorter
// figure does where the lines do not go on to resolve it. The forms whose bass moves under such an
// opening are named by kind, so that none of them passes unread.
TEST(OrnamentPassTest, ShippedFiguresAreNotLeftOnADissonance) {
  constexpr std::uint16_t kBars = 64;
  constexpr std::array<FormType, 3> kTrilled = {{
      FormType::Fugue,
      FormType::PreludeAndFugue,
      FormType::GoldbergVariations,
  }};
  constexpr std::array<FormType, 5> kShort = {{
      FormType::Fugue,
      FormType::PreludeAndFugue,
      FormType::ToccataAndFugue,
      FormType::TrioSonata,
      FormType::GoldbergVariations,
  }};
  // The short figures of this grid left on a dissonance the lines go on to resolve; no other form
  // has one.
  constexpr std::array<std::pair<FormType, std::size_t>, 4> kResolvedAfterPins = {{
      {FormType::Fugue, 9},
      {FormType::PreludeAndFugue, 4},
      {FormType::TrioSonata, 2},
      {FormType::ToccataAndFugue, 2},
  }};
  for (const FormType form : kAllForms) {
    std::size_t trills = 0;
    std::size_t short_figures = 0;
    std::size_t resolved_after = 0;
    for (const SubjectCharacter character : kAllCharacters) {
      for (std::uint32_t seed = 9; seed <= 12; ++seed) {
        for (const bool is_minor : {false, true}) {
          ComposeResult plain;
          ComposeResult decorated;
          Tick tpb = 0;
          if (!decorateShippedForm(form, character, seed, &plain, &decorated, &tpb, is_minor,
                                   test::shippedTonic(seed), kBars))
            continue;
          for (const OrnamentFigure& figure : ornamentFigures(decorated)) {
            const bool trill = figure.notes.size() >= kTrillTones;
            const std::optional<Tick> landing =
                unresolvedLanding(decorated, figure, trill ? &trills : &short_figures);
            if (!landing)
              continue;
            const bool resolved = !trill && resolvesAfter(plain.notes, figure, *landing);
            resolved_after += resolved ? 1 : 0;
            EXPECT_TRUE(resolved) << formTypeToString(form) << " "
                                  << subjectCharacterToString(character)
                                  << (is_minor ? " minor" : " major") << " seed " << seed
                                  << " voice " << int{figure.voice} << " tick "
                                  << figure.authored_start << " tones " << figure.notes.size();
          }
        }
      }
    }
    std::printf(
        "[ornament-opening] %-20s dissonant openings the bass moves under: trills %zu, shorter "
        "figures %zu, of them resolved after the landing %zu\n",
        formTypeToString(form), trills, short_figures, resolved_after);
    const auto pin = std::find_if(kResolvedAfterPins.begin(), kResolvedAfterPins.end(),
                                  [&](const auto& entry) { return entry.first == form; });
    EXPECT_EQ(resolved_after, pin == kResolvedAfterPins.end() ? 0u : pin->second)
        << formTypeToString(form);
    if (std::find(kTrilled.begin(), kTrilled.end(), form) != kTrilled.end())
      EXPECT_GT(trills, 0u) << formTypeToString(form);
    if (std::find(kShort.begin(), kShort.end(), form) != kShort.end())
      EXPECT_GT(short_figures, 0u) << formTypeToString(form);
  }
}

// --- Untouched core pipeline (opt-in guarantee) ----------------------------

TEST(OrnamentPassTest, ComposerRunUnaffectedWithoutPass) {
  // Sanity: a fresh fixture run produces no Ornament-source notes — the pass is
  // strictly opt-in and never invoked by Composer::run.
  ComposeResult r = twoVoiceFixture(8);
  EXPECT_TRUE(noOrnamentSourceNotes(r));
}

TEST(OrnamentPassTest, DeclaredChainStaysPlainEndToEnd) {
  ComposeResult r = twoVoiceFixture(8);
  std::vector<NoteEvent> before;
  for (const NoteEvent& note : r.notes) {
    if (note.voice == 0 && note.start_tick >= 960 && note.start_tick <= 4800)
      before.push_back(note);
  }
  // Two chained patterns: the note starting at 2880 resolves the first and prepares the second.
  const std::vector<SuspensionPattern> chain = {
      {SuspensionType::Sus4_3, 960, 1920, 2880, 67, 67, 65, 0},
      {SuspensionType::Sus4_3, 2880, 3840, 4800, 65, 65, 64, 0}};
  applyOrnamentPass(r, baseParams(), chain);

  std::vector<NoteEvent> after;
  for (const NoteEvent& note : r.notes) {
    if (note.voice == 0 && note.start_tick >= 960 && note.start_tick <= 4800)
      after.push_back(note);
  }
  ASSERT_FALSE(before.empty());
  ASSERT_EQ(after.size(), before.size());
  for (std::size_t i = 0; i < before.size(); ++i) {
    EXPECT_EQ(after[i].start_tick, before[i].start_tick);
    EXPECT_EQ(after[i].duration, before[i].duration);
    EXPECT_NE(after[i].source, BachNoteSource::Ornament);
  }
}

namespace {

// Signed step from the pitch `voice` sounds at `tick` to its next different
// pitch; 0 when the voice never changes pitch after `tick`.
int firstPitchChangeAfter(const std::vector<NoteEvent>& notes, VoiceId voice, Tick tick) {
  std::vector<NoteEvent> line;
  for (const NoteEvent& note : notes) {
    if (note.voice == voice)
      line.push_back(note);
  }
  std::sort(line.begin(), line.end(), [](const NoteEvent& lhs, const NoteEvent& rhs) {
    return lhs.start_tick < rhs.start_tick;
  });
  int held = -1;
  for (const NoteEvent& note : line) {
    if (note.start_tick <= tick) {
      if (tick < note.start_tick + note.duration)
        held = note.pitch;
      continue;
    }
    if (held >= 0 && note.pitch != held)
      return static_cast<int>(note.pitch) - held;
  }
  return 0;
}

}  // namespace

// The resolution tone of a declared cadential six-four is approached from its
// own upper auxiliary, so its trill keeps the appuy opening. On the composed
// and the shipped array alike the fourth's first pitch change is the step down
// to the third, including where the cadence hash would pick the von-unten.
TEST(OrnamentPassTest, CadentialSixFourTrillLeavesTheFourthByStep) {
  constexpr VoiceId kTop = 0;
  int von_unten_sites = 0;
  for (FormType form : {FormType::Fugue, FormType::PreludeAndFugue}) {
    for (bool minor : {false, true}) {
      for (std::uint32_t seed = 1; seed <= 8; ++seed) {
        ComposeRequest request;
        request.form = form;
        request.is_minor = minor;
        request.character = SubjectCharacter::Severe;
        request.seed = seed;
        request.tonic = test::shippedTonic(seed);
        const test::ProductGateResult gate = test::runProductGate(request);
        const std::string cell = std::to_string(static_cast<int>(form)) +
                                 (minor ? " minor" : " major") + " seed " + std::to_string(seed);
        ASSERT_TRUE(gate.built) << cell;
        ASSERT_FALSE(gate.fixture.harmony.cadential_six_fours.empty()) << cell;
        const CadentialSixFour& six_four = gate.fixture.harmony.cadential_six_fours.back();
        const int bar = static_cast<int>(six_four.resolution_tick / kTicksPerBar);
        if (cadenceTrillOpensVonUnten(seed, bar, kTop))
          ++von_unten_sites;
        const int composed = firstPitchChangeAfter(gate.composed.notes, kTop, six_four.tick);
        const int shipped = firstPitchChangeAfter(gate.shipped.notes, kTop, six_four.tick);
        EXPECT_TRUE(composed == -1 || composed == -2) << cell << " composed step " << composed;
        EXPECT_TRUE(shipped == -1 || shipped == -2) << cell << " shipped step " << shipped;
      }
    }
  }
  EXPECT_GT(von_unten_sites, 0) << "no cell reached the von-unten hash at the six-four";
}

namespace {

constexpr int kTrillBar = 6;  // the bar before the last, inside the cadence window.

struct TrillOpenings {
  int below = 0;
  int above = 0;
};

// The trill on a half-note B at the head of the bar before the last, which the top comes to from
// `lead`, over G and a middle voice striking `middle` with it. Counted over the seeds whose
// placement hash opens it from below; `rest` is the silence between the lead and the trill.
TrillOpenings openingsHashedFromBelow(std::uint8_t lead, std::uint8_t middle,
                                      const std::vector<Tick>& aimed, Tick rest = 0) {
  TrillOpenings openings;
  for (std::uint32_t seed = 1; seed <= 32; ++seed) {
    if (!cadenceTrillOpensVonUnten(seed, kTrillBar, 0))
      continue;
    ComposeResult r;
    const auto add = [&](Tick start, Tick duration, std::uint8_t pitch, VoiceId voice) {
      r.notes.push_back(makeNote(start, duration, pitch, voice));
      r.provenance.push_back(composeProv(voice));
    };
    for (int bar = 0; bar <= kTrillBar + 1; ++bar) {
      const Tick start = barToTick(bar);
      add(start, kTicksPerBar, bar == kTrillBar ? 43 : 36, 2);
      add(start, kTicksPerBar, middle, 1);
      if (bar < kTrillBar) {
        for (int beat = 0; beat < 3; ++beat)
          add(start + beat * kTicksPerBeat, kTicksPerBeat, 76, 0);
        add(start + 3 * kTicksPerBeat, kTicksPerBeat - rest, lead, 0);
      }
    }
    const Tick head = barToTick(kTrillBar);
    add(head, 2 * kTicksPerBeat, 71, 0);
    add(head + 2 * kTicksPerBeat, kTicksPerBeat, 72, 0);
    add(head + 3 * kTicksPerBeat, kTicksPerBeat, 74, 0);
    add(barToTick(kTrillBar + 1), kTicksPerBar, 72, 0);
    r.tracks = Renderer{}.render(r.notes);
    OrnamentParams p = baseParams();
    p.seed = seed;
    p.aimed_trill_ticks = aimed;
    applyOrnamentPass(r, p, kNoSuspensions);
    for (const OrnamentFigure& figure : ornamentFigures(r)) {
      if (figure.voice != 0 || figure.authored_start != head)
        continue;
      const int opening = figure.notes.front().pitch;
      ++(opening < figure.authored_pitch ? openings.below : openings.above);
    }
  }
  return openings;
}

}  // namespace

// A line that comes down by step from the trill's upper tone opens the cadence trill on that tone,
// whatever the placement hash asks, across a rest too. Come to from elsewhere it opens as hashed.
TEST(OrnamentPassTest, CadenceTrillOpensFromAboveWhereItsLineStepsDownFromTheUpperTone) {
  for (const Tick rest : {Tick{0}, Tick{duration::kEighthNote}}) {
    const TrillOpenings stepped = openingsHashedFromBelow(/*lead=*/72, /*middle=*/55, {}, rest);
    EXPECT_EQ(stepped.below, 0) << "rest " << rest;
    EXPECT_GT(stepped.above, 0) << "rest " << rest;
    const TrillOpenings leapt = openingsHashedFromBelow(/*lead=*/74, /*middle=*/55, {}, rest);
    EXPECT_GT(leapt.below, 0) << "rest " << rest;
  }
}

// Where the form led its line into the trill, the opening stays the one it was led into.
TEST(OrnamentPassTest, AnAimedCadenceTrillKeepsItsHashedOpening) {
  const TrillOpenings aimed = openingsHashedFromBelow(72, 55, {barToTick(kTrillBar)});
  EXPECT_GT(aimed.below, 0);
  EXPECT_EQ(aimed.above, 0);
  const TrillOpenings elsewhere = openingsHashedFromBelow(72, 55, {barToTick(kTrillBar - 1)});
  EXPECT_EQ(elsewhere.below, 0);
  EXPECT_GT(elsewhere.above, 0);
}

// The step does not turn the opening where only the upper tone is a second or seventh from a voice:
// C over D, where A is a fifth. That adds no such stroke and cures none: the hashed A is a ninth
// over the bass, and a hashed C over that D stays. Over a voice both tones clash with, it turns.
TEST(OrnamentPassTest, CadenceTrillKeepsItsHashedOpeningWhereOnlyTheUpperToneMakesASeventh) {
  const TrillOpenings seventh = openingsHashedFromBelow(/*lead=*/72, /*middle=*/62, {});
  EXPECT_GT(seventh.below, 0);
  EXPECT_EQ(seventh.above, 0);
  const TrillOpenings both = openingsHashedFromBelow(/*lead=*/72, /*middle=*/59, {});
  EXPECT_EQ(both.below, 0);
  EXPECT_GT(both.above, 0);
}

// The cello prelude fits its last running bar to the opening of the trill it leads into, and the
// shipped trill has that opening: from the other one the implied bass may leap a tritone into it.
// The tone trilled is the leading tone, so its upper tone, the tonic, is a semitone above it.
TEST(OrnamentPassTest, CelloCadenceTrillOpensAsItsLineWasFittedTo) {
  constexpr std::uint16_t kBars = 64;
  const Tick trill = barToTick(kBars - 2);
  int from_below_after_its_upper_tone = 0;
  for (const SubjectCharacter character : test::kAllCharacters) {
    for (const std::uint32_t seed : {2u, 7u, 11u, 13u, 15u}) {
      ComposeRequest request;
      request.form = FormType::CelloPrelude;
      request.character = character;
      request.seed = seed;
      request.target_bars = kBars;
      request.tonic = test::shippedTonic(seed);
      const test::ProductGateResult gate = test::runProductGate(request);
      const std::string cell =
          std::string(subjectCharacterToString(character)) + " seed " + std::to_string(seed);
      EXPECT_TRUE(gate.ships()) << cell;
      EXPECT_EQ(gate.fixture.aimed_trill_ticks, std::vector<Tick>{trill}) << cell;
      const std::vector<OrnamentFigure> figures = ornamentFigures(gate.shipped);
      const auto figure =
          std::find_if(figures.begin(), figures.end(),
                       [&](const OrnamentFigure& fig) { return fig.authored_start == trill; });
      ASSERT_NE(figure, figures.end()) << cell;
      const bool below = figure->notes.front().pitch < figure->authored_pitch;
      EXPECT_EQ(below, cadenceTrillOpensVonUnten(seed, kBars - 2, 0)) << cell;
      if (below && test::latestPitchBefore(gate.shipped.notes, 0, trill) ==
                       static_cast<int>(figure->authored_pitch) + 1)
        ++from_below_after_its_upper_tone;
    }
  }
  EXPECT_GT(from_below_after_its_upper_tone, 0);
}

}  // namespace bach::composer
