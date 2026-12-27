// Output placement (composer/compass_placement.h) tests.

#include "composer/compass_placement.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <set>
#include <tuple>
#include <vector>

#include "application/composition_service.h"
#include "composer/composer.h"
#include "composer/counterpoint_budget.h"
#include "composer/form_director.h"
#include "composer/harmonic_plan.h"
#include "composer/harness_fixture.h"
#include "composer/material.h"
#include "composer/ornament_pass.h"
#include "composer/product_gate_test_util.h"
#include "composer/provenance.h"
#include "composer/validator.h"
#include "core/basic_types.h"
#include "core/instrument_program.h"
#include "core/pitch_utils.h"

namespace bach::composer {
namespace {

void addNote(ComposeResult* result, Tick start, Tick duration, std::uint8_t pitch, VoiceId voice) {
  NoteEvent note;
  note.start_tick = start;
  note.duration = duration;
  note.pitch = pitch;
  note.voice = voice;
  result->notes.push_back(note);
  NoteProvenance prov;
  prov.source = NoteSource::Material;
  prov.has_authored_note = true;
  prov.authored_start_tick = start;
  prov.authored_duration = duration;
  prov.authored_pitch = pitch;
  prov.voice_intent = VoiceIntent::FigurationCarrier;
  result->provenance.push_back(prov);
}

// Two bars, two voices. The upper voice climbs to C6 in bar 1 while the lower
// voice drops to A1 under it, so the score spans 51 semitones: in D no whole
// octave fits it, by two semitones above or one below.
ComposeResult wideScore(std::uint8_t first_bass = 36) {
  ComposeResult result;
  const std::uint8_t upper[2][4] = {{72, 74, 76, 77}, {79, 81, 83, 84}};
  for (int bar = 0; bar < 2; ++bar) {
    for (int beat = 0; beat < 4; ++beat) {
      addNote(&result, static_cast<Tick>(bar) * kTicksPerBar + beat * kTicksPerBeat, kTicksPerBeat,
              upper[bar][beat], 0);
    }
  }
  addNote(&result, 0, kTicksPerBar, first_bass, 1);
  addNote(&result, kTicksPerBar, kTicksPerBar, 33, 1);
  return result;
}

void expectInsideOrganCompass(const ComposeResult& result, Key key, int octave_shift) {
  for (const NoteEvent& note : result.notes) {
    const int sounding =
        static_cast<int>(note.pitch) + keyTranspositionSemitones(key) + octave_shift;
    EXPECT_GE(sounding, organ_range::kPedalLow);
    EXPECT_LE(sounding, organ_range::kManualHigh);
  }
}

const auto kAcceptAll = [](const ComposeResult&) { return true; };

TEST(CompassPlacementTest, ScoreThatFitsByWholeOctaveMovesNothing) {
  ComposeResult result;
  addNote(&result, 0, kTicksPerBar, 72, 0);
  addNote(&result, 0, kTicksPerBar, 40, 1);
  const ComposeResult before = result;
  int accept_calls = 0;
  const auto placement = placeInOutputCompass(
      &result, Material{}, HarmonicPlan{}, Key::D, InstrumentType::Organ, kTicksPerBar,
      [&accept_calls](const ComposeResult&) { return ++accept_calls > 0; });
  ASSERT_TRUE(placement.has_value());
  EXPECT_EQ(placement->octave_shift,
            selectOutputOctaveShift(before.notes, Key::D, InstrumentType::Organ).value());
  EXPECT_EQ(placement->displaced_notes, 0u);
  EXPECT_EQ(accept_calls, 0);
  for (std::size_t idx = 0; idx < result.notes.size(); ++idx)
    EXPECT_EQ(result.notes[idx].pitch, before.notes[idx].pitch);
}

TEST(CompassPlacementTest, BarOutsideTheCompassMovesAnOctaveInward) {
  ComposeResult result = wideScore(/*first_bass=*/38);
  const auto placement = placeInOutputCompass(&result, Material{}, HarmonicPlan{}, Key::D,
                                              InstrumentType::Organ, kTicksPerBar, kAcceptAll);
  ASSERT_TRUE(placement.has_value());
  expectInsideOrganCompass(result, Key::D, placement->octave_shift);
  // Moving the lone bass note of bar 1 costs one note against four for the
  // upper voice's bar, and keeps it under the upper voice.
  EXPECT_EQ(placement->octave_shift, -12);
  EXPECT_EQ(placement->displaced_notes, 1u);
  EXPECT_EQ(placement->crossing_notes, 0u);
  EXPECT_EQ(result.notes.back().pitch, 45);
  EXPECT_EQ(result.provenance.back().authored_pitch, 45);
  EXPECT_EQ(result.notes[8].pitch, 38);
}

// Over a C2 the A of bar 1, raised alone, would end the line a sixth above it: both come up.
TEST(CompassPlacementTest, BarOutsideTheCompassTakesTheToneASixthBelowIt) {
  ComposeResult result = wideScore();
  const auto placement = placeInOutputCompass(&result, Material{}, HarmonicPlan{}, Key::D,
                                              InstrumentType::Organ, kTicksPerBar, kAcceptAll);
  ASSERT_TRUE(placement.has_value());
  expectInsideOrganCompass(result, Key::D, placement->octave_shift);
  EXPECT_EQ(placement->octave_shift, -12);
  EXPECT_EQ(placement->displaced_notes, 2u);
  EXPECT_EQ(placement->crossing_notes, 0u);
  EXPECT_EQ(result.notes[8].pitch, 48);
  EXPECT_EQ(result.notes.back().pitch, 45);
}

TEST(CompassPlacementTest, PinnedNotesStayWhileAnotherPlacementExists) {
  ComposeResult result = wideScore();
  Material material;
  SuspensionPattern held;
  held.voice = 1;
  held.preparation_tick = kTicksPerBar;
  held.suspension_tick = kTicksPerBar + kTicksPerBeat;
  held.resolution_tick = kTicksPerBar + 2 * kTicksPerBeat;
  material.suspension_patterns.push_back(held);
  const auto placement = placeInOutputCompass(&result, material, HarmonicPlan{}, Key::D,
                                              InstrumentType::Organ, kTicksPerBar, kAcceptAll);
  ASSERT_TRUE(placement.has_value());
  expectInsideOrganCompass(result, Key::D, placement->octave_shift);
  EXPECT_EQ(placement->octave_shift, 0);
  EXPECT_EQ(placement->pinned_notes, 0u);
  EXPECT_EQ(result.notes.back().pitch, 33);
  for (int beat = 0; beat < 4; ++beat)
    EXPECT_LT(result.notes[4 + beat].pitch, 79);
}

TEST(CompassPlacementTest, RejectedPlacementLeavesTheScoreAsComposed) {
  ComposeResult result = wideScore();
  const ComposeResult before = result;
  const auto placement =
      placeInOutputCompass(&result, Material{}, HarmonicPlan{}, Key::D, InstrumentType::Organ,
                           kTicksPerBar, [](const ComposeResult&) { return false; });
  ASSERT_TRUE(placement.has_value());
  EXPECT_EQ(placement->displaced_notes, 0u);
  EXPECT_EQ(placement->octave_shift,
            selectOutputOctaveShift(before.notes, Key::D, InstrumentType::Organ).value());
  for (std::size_t idx = 0; idx < result.notes.size(); ++idx)
    EXPECT_EQ(result.notes[idx].pitch, before.notes[idx].pitch);
}

// Four bars in D under a line that stands on C6 throughout its last bar: the piece goes an octave
// down and the bass's A1 on the second beat of the second bar, a semitone under the pedal, comes
// up. The upper line leaps from C5 to E5 at `upper_leaps_at` and holds otherwise.
struct SeamCase {
  std::array<std::uint8_t, 4> before{45, 47, 45, 43};
  std::array<std::uint8_t, 4> around{38, 33, 35, 36};  // 0 for a rest.
  Tick upper_leaps_at = 2 * kTicksPerBar + 2 * kTicksPerBeat;
  VoiceIntent around_intent = VoiceIntent::FigurationCarrier;
  bool middle_voice = false;                    // A C3 on the last beat of the first bar.
  std::array<std::uint8_t, 4> middle_around{};  // The middle voice's second bar; 0 for a rest.
};

ComposeResult seamScore(const SeamCase& scene) {
  ComposeResult result;
  addNote(&result, 0, scene.upper_leaps_at, 72, 0);
  addNote(&result, scene.upper_leaps_at, 3 * kTicksPerBar - scene.upper_leaps_at, 76, 0);
  for (int half = 0; half < 8; ++half)
    addNote(&result, 3 * kTicksPerBar + half * kTicksPerBeat / 2, kTicksPerBeat / 2, 84, 0);
  if (scene.middle_voice)
    addNote(&result, 3 * kTicksPerBeat, kTicksPerBeat, 48, 1);
  for (int beat = 0; beat < 4; ++beat) {
    if (scene.middle_around[beat] != 0)
      addNote(&result, kTicksPerBar + beat * kTicksPerBeat, kTicksPerBeat,
              scene.middle_around[beat], 1);
  }
  for (int beat = 0; beat < 4; ++beat)
    addNote(&result, beat * kTicksPerBeat, kTicksPerBeat, scene.before[beat], 2);
  for (int beat = 0; beat < 4; ++beat) {
    if (scene.around[beat] == 0)
      continue;
    addNote(&result, kTicksPerBar + beat * kTicksPerBeat, kTicksPerBeat, scene.around[beat], 2);
    result.provenance.back().voice_intent = scene.around_intent;
  }
  addNote(&result, 2 * kTicksPerBar, 2 * kTicksPerBar, 43, 2);
  return result;
}

// The octave each tone of `voice` in the first two bars is raised by; the last two bars stay.
std::vector<int> raisedTones(const SeamCase& scene, VoiceId voice, const Material& material) {
  ComposeResult result = seamScore(scene);
  const ComposeResult before = result;
  const auto placement = placeInOutputCompass(&result, material, HarmonicPlan{}, Key::D,
                                              InstrumentType::Organ, kTicksPerBar, kAcceptAll);
  EXPECT_TRUE(placement.has_value());
  EXPECT_EQ(placement->octave_shift, -12);
  expectInsideOrganCompass(result, Key::D, placement->octave_shift);
  std::vector<int> raised;
  std::size_t moved = 0;
  for (std::size_t idx = 0; idx < result.notes.size(); ++idx) {
    const int delta = static_cast<int>(result.notes[idx].pitch) - before.notes[idx].pitch;
    moved += delta != 0 ? 1 : 0;
    EXPECT_EQ(result.provenance[idx].authored_pitch, result.notes[idx].pitch);
    if (result.notes[idx].start_tick >= 2 * kTicksPerBar)
      EXPECT_EQ(delta, 0);
    else if (result.notes[idx].voice == voice)
      raised.push_back(delta / 12);
  }
  EXPECT_EQ(placement->displaced_notes, moved);
  return raised;
}

// The octave each beat of the bass's first two bars is raised by, the upper line staying.
std::vector<int> raisedBeats(const SeamCase& scene, const Material& material = Material{}) {
  for (int octaves : raisedTones(scene, 0, material))
    EXPECT_EQ(octaves, 0);
  return raisedTones(scene, 2, material);
}

using Raised = std::vector<int>;

TEST(CompassPlacementTest, RaisedStretchBeginsInsideTheBarWhereTheLineLeapsLeast) {
  EXPECT_EQ(raisedBeats(SeamCase{}), (Raised{0, 0, 0, 0, 0, 1, 1, 1}));
}

TEST(CompassPlacementTest, RaisedStretchDoesNotBeginOnAHiddenPerfect) {
  SeamCase scene;
  scene.upper_leaps_at = kTicksPerBar + kTicksPerBeat;
  EXPECT_EQ(raisedBeats(scene), (Raised{0, 0, 0, 0, 1, 1, 1, 1}));
}

TEST(CompassPlacementTest, RaisedStretchTakesAWholeStatement) {
  SeamCase scene;
  scene.around_intent = VoiceIntent::SubjectCarrier;
  EXPECT_EQ(raisedBeats(scene), (Raised{0, 0, 0, 0, 1, 1, 1, 1}));
}

// The bar line would cost a seventh and the beat after it a hidden fifth, so the stretch begins a
// beat before the bar unless that beat has to stay where it is.
SeamCase sceneRaisedFromTheBarBefore() {
  SeamCase scene;
  scene.before = {45, 45, 47, 40};
  scene.upper_leaps_at = kTicksPerBar + kTicksPerBeat;
  return scene;
}

TEST(CompassPlacementTest, RaisedStretchMayBeginInTheBarBefore) {
  EXPECT_EQ(raisedBeats(sceneRaisedFromTheBarBefore()), (Raised{0, 0, 0, 1, 1, 1, 1, 1}));
}

TEST(CompassPlacementTest, RaisedStretchDoesNotCrossAnotherVoice) {
  SeamCase scene = sceneRaisedFromTheBarBefore();
  scene.middle_voice = true;
  EXPECT_EQ(raisedBeats(scene), (Raised{0, 0, 0, 0, 1, 1, 1, 1}));
}

TEST(CompassPlacementTest, RaisedStretchLeavesPinnedNotesOutOfIt) {
  Material material;
  SuspensionPattern held;
  held.voice = 2;
  held.preparation_tick = 3 * kTicksPerBeat;
  held.suspension_tick = 3 * kTicksPerBeat;
  held.resolution_tick = 3 * kTicksPerBeat;
  material.suspension_patterns.push_back(held);
  EXPECT_EQ(raisedBeats(sceneRaisedFromTheBarBefore(), material), (Raised{0, 0, 0, 0, 1, 1, 1, 1}));
}

TEST(CompassPlacementTest, RaisedStretchLeavesDoubledLinesTogether) {
  Material material;
  DoublingWindow window;
  window.lead_voice = 0;
  window.doubled_voice = 2;
  window.start_tick = 3 * kTicksPerBeat;
  window.end_tick = kTicksPerBar;
  material.declared_doublings.push_back(window);
  EXPECT_EQ(raisedBeats(sceneRaisedFromTheBarBefore(), material), (Raised{0, 0, 0, 0, 1, 1, 1, 1}));
}

TEST(CompassPlacementTest, OneToneIsRaisedAloneOnlyWithoutASixthBesideIt) {
  SeamCase fourths;
  fourths.around = {38, 33, 38, 38};
  EXPECT_EQ(raisedBeats(fourths), (Raised{0, 0, 0, 0, 0, 1, 0, 0}));
  // The C3 above the last beat of the first bar keeps the stretch out of it, and either start in
  // the second bar is a sixth.
  SeamCase sixth_either_way;
  sixth_either_way.before = {45, 45, 47, 40};
  sixth_either_way.around = {36, 33, 0, 38};
  sixth_either_way.middle_voice = true;
  EXPECT_EQ(raisedBeats(sixth_either_way), (Raised{0, 0, 0, 0, 1, 1, 0}));
}

// Raised from the A alone, the stretch would begin a sixth above the C before it.
TEST(CompassPlacementTest, RaisedStretchTakesAnotherToneRatherThanBeginOnASixth) {
  SeamCase scene;
  scene.around = {36, 33, 35, 36};
  EXPECT_EQ(raisedBeats(scene), (Raised{0, 0, 0, 0, 1, 1, 1, 1}));
}

// The bass's whole bar, raised, would stand over the middle voice's first tone of it.
TEST(CompassPlacementTest, LineGoesBackWhereTheSettledBassLeavesItRoom) {
  SeamCase scene;
  scene.middle_around = {48, 53, 52, 0};
  EXPECT_EQ(raisedBeats(scene), (Raised{0, 0, 0, 0, 0, 1, 1, 1}));
  EXPECT_EQ(raisedTones(scene, 1, Material{}), (Raised{0, 0, 0}));
}

TEST(CompassPlacementTest, LineMakesRoomOnlyWithTheTonesTheRaisedBassWouldCross) {
  SeamCase scene;
  scene.middle_around = {48, 43, 52, 0};
  EXPECT_EQ(raisedBeats(scene), (Raised{0, 0, 0, 0, 0, 1, 1, 1}));
  EXPECT_EQ(raisedTones(scene, 1, Material{}), (Raised{0, 1, 0}));
}

// A three-voice chaconne-shaped score spanning 36-92 (56 semitones): it fits the
// violin compass 36-96 in C, but in G neither +7 (43-99) nor -5 (31-87) does.
ComposeResult violinScore() {
  ComposeResult result;
  const std::uint8_t upper[2][4] = {{72, 74, 76, 77}, {86, 88, 90, 92}};
  for (int bar = 0; bar < 2; ++bar) {
    for (int beat = 0; beat < 4; ++beat) {
      addNote(&result, static_cast<Tick>(bar) * kTicksPerBar + beat * kTicksPerBeat, kTicksPerBeat,
              upper[bar][beat], 0);
    }
    addNote(&result, static_cast<Tick>(bar) * kTicksPerBar, kTicksPerBar, 60, 1);
    addNote(&result, static_cast<Tick>(bar) * kTicksPerBar, kTicksPerBar, 36, 2);
  }
  return result;
}

// The violin's compass is placed by the same mechanism as the organ's: where no
// whole-octave displacement fits, the bar holding the outside notes moves an
// octave inward.
TEST(CompassPlacementTest, PreferredCompassIsPlacedLikeAHardOne) {
  ComposeResult result = violinScore();
  const auto placement = placeInOutputCompass(&result, Material{}, HarmonicPlan{}, Key::G,
                                              InstrumentType::Violin, kTicksPerBar, kAcceptAll);
  ASSERT_TRUE(placement.has_value());
  EXPECT_GT(placement->displaced_notes, 0u);
  const InstrumentPitchRange range = pitchRangeFor(InstrumentType::Violin);
  for (const NoteEvent& note : result.notes) {
    const int sounding =
        static_cast<int>(note.pitch) + keyTranspositionSemitones(Key::G) + placement->octave_shift;
    EXPECT_GE(sounding, static_cast<int>(range.low));
    EXPECT_LE(sounding, static_cast<int>(range.high));
  }
}

// The same score in a key where a whole-octave displacement fits is left as
// composed, at the displacement the writer would have chosen anyway.
TEST(CompassPlacementTest, PreferredCompassLeavesAFittingScoreUntouched) {
  ComposeResult result = violinScore();
  const ComposeResult before = result;
  const auto placement = placeInOutputCompass(&result, Material{}, HarmonicPlan{}, Key::C,
                                              InstrumentType::Violin, kTicksPerBar, kAcceptAll);
  ASSERT_TRUE(placement.has_value());
  EXPECT_EQ(placement->displaced_notes, 0u);
  EXPECT_EQ(placement->octave_shift,
            selectOutputOctaveShift(before.notes, Key::C, InstrumentType::Violin).value());
  for (std::size_t idx = 0; idx < result.notes.size(); ++idx)
    EXPECT_EQ(result.notes[idx].pitch, before.notes[idx].pitch);
}

// Composed in the key it is placed in, as the product does, the chaconne at 128
// bars spans 48-56 semitones and every note sounds inside the violin compass.
TEST(CompassPlacementTest, ChaconneSoundsInsideTheViolinCompassInEveryKey) {
  const InstrumentPitchRange range = pitchRangeFor(InstrumentType::Violin);
  constexpr std::uint32_t kSeeds[3] = {1u, 2u, 4u};
  for (int tonic = 0; tonic < 12; ++tonic) {
    const Key key = static_cast<Key>(tonic);
    const std::uint32_t seed = kSeeds[tonic % 3];
    for (bool minor : {false, true}) {
      ComposeRequest request;
      request.form = FormType::Chaconne;
      request.is_minor = minor;
      request.tonic = key;
      request.character = SubjectCharacter::Noble;
      request.target_bars = 128;
      request.seed = seed;
      HarnessFixture fixture;
      ASSERT_EQ(buildFormFixture(request, &fixture), FormDirectorStatus::Ok);
      ComposeResult result = Composer{}.run(fixture.material, fixture.harmony, fixture.voice_plan);
      std::uint32_t total = 0;
      for (const NoteEvent& note : result.notes)
        total = std::max(total, note.start_tick + note.duration);
      OrnamentParams ornament;
      ornament.character = request.character;
      ornament.instrument = InstrumentType::Violin;
      ornament.tonic = key;
      ornament.mode = request.is_minor ? detail::Mode::Minor : detail::Mode::Major;
      ornament.seed = seed;
      ornament.bpm = application::kDefaultBpm;
      resolveFixtureOrnamentContext(fixture, request.form, total, &ornament);
      applyOrnamentPass(result, ornament, fixture.material.suspension_patterns);
      const auto placement = placeInOutputCompass(
          &result, fixture.material, fixture.harmony, key, InstrumentType::Violin,
          fixture.harmony.ticksPerBar(), [&](const ComposeResult& placed) {
            ValidationReport report =
                Validator{}.validate(placed.notes, placed.provenance, fixture.harmony,
                                     fixture.material, ValidationScope::FinalScore);
            applyCounterpointBudget(request.form, &report);
            return report.failures.empty();
          });
      ASSERT_TRUE(placement.has_value());
      for (const NoteEvent& note : result.notes) {
        const int sounding =
            static_cast<int>(note.pitch) + keyTranspositionSemitones(key) + placement->octave_shift;
        EXPECT_GE(sounding, static_cast<int>(range.low))
            << "key " << tonic << " minor " << minor << " seed " << seed;
        EXPECT_LE(sounding, static_cast<int>(range.high))
            << "key " << tonic << " minor " << minor << " seed " << seed;
      }
    }
  }
}

// The leaps between touching tones of a line: a rest of up to a quarter keeps the line going.
struct LineLeaps {
  std::size_t successions = 0;
  std::size_t wide = 0;  // A fourth or wider.
  std::size_t sixths = 0;
};

void countLeaps(const std::vector<NoteEvent>& notes, VoiceId voice, LineLeaps* leaps) {
  std::vector<NoteEvent> line;
  std::copy_if(notes.begin(), notes.end(), std::back_inserter(line),
               [voice](const NoteEvent& note) { return note.voice == voice; });
  std::sort(line.begin(), line.end(), [](const NoteEvent& lhs, const NoteEvent& rhs) {
    return lhs.start_tick < rhs.start_tick;
  });
  for (std::size_t idx = 1; idx < line.size(); ++idx) {
    const Tick end = line[idx - 1].start_tick + line[idx - 1].duration;
    if (line[idx].start_tick < end || line[idx].start_tick > end + kTicksPerBeat)
      continue;
    const int size =
        std::abs(static_cast<int>(line[idx].pitch) - static_cast<int>(line[idx - 1].pitch));
    ++leaps->successions;
    leaps->wide += size >= interval::kPerfect4th ? 1 : 0;
    leaps->sixths += size == interval::kMinor6th || size == interval::kMajor6th ? 1 : 0;
  }
}

// Every shipped fugue-form request. No note a declaration pins and none inside a declared doubling
// changes its octave, and the bass of the placed pieces leaps by the pinned number of sixths.
TEST(CompassPlacementTest, ShippedPiecesMoveNoDeclaredToneAndKeepTheBassLeapCounts) {
  struct Pin {
    FormType form;
    std::size_t placed;
    LineLeaps bass;
  };
  // Every shipped request is read, so these rows bind by themselves. Sixths move with the tones the
  // bass is given and with the pieces placed: fugue 329 to 337 over one piece more, F&F 181 to 161
  // over two fewer.
  const Pin pins[] = {
      {FormType::Fugue, 68, {32064, 3031, 337}},
      {FormType::PreludeAndFugue, 73, {22854, 3925, 341}},
      {FormType::FantasiaAndFugue, 32, {3696, 1330, 161}},
      {FormType::ToccataAndFugue, 25, {2053, 603, 39}},
  };
  constexpr VoiceId kBass = 2;
  for (const Pin& pin : pins) {
    SCOPED_TRACE(formTypeToString(pin.form));
    std::size_t placed = 0;
    LineLeaps bass;
    test::ShippedSurface slice;
    slice.forms = {pin.form};
    test::sweepShippedCells(slice, [&](const test::ShippedCell& cell,
                                       const test::ProductGateResult& gate) {
      if (gate.placement.displaced_notes == 0)
        return;
      ++placed;
      EXPECT_EQ(gate.placement.pinned_notes, 0u) << test::cellName(cell);
      countLeaps(gate.shipped.notes, kBass, &bass);
      std::set<std::tuple<VoiceId, Tick, int>> composed;
      for (const NoteEvent& note : gate.composed.notes)
        composed.emplace(note.voice, note.start_tick, note.pitch);
      for (std::size_t idx = 0; idx < gate.shipped.notes.size(); ++idx) {
        const VoiceId voice = gate.shipped.notes[idx].voice;
        const NoteProvenance& prov = gate.shipped.provenance[idx];
        const Tick start =
            prov.has_authored_note ? prov.authored_start_tick : gate.shipped.notes[idx].start_tick;
        const int pitch =
            prov.has_authored_note ? prov.authored_pitch : gate.shipped.notes[idx].pitch;
        for (const DoublingWindow& window : gate.fixture.material.declared_doublings) {
          if ((window.lead_voice == voice || window.doubled_voice == voice) &&
              window.start_tick <= start && start < window.end_tick) {
            EXPECT_EQ(composed.count({voice, start, pitch}), 1u)
                << test::cellName(cell) << " voice " << static_cast<int>(voice) << " at " << start;
          }
        }
      }
    });
    EXPECT_EQ(placed, pin.placed);
    EXPECT_EQ(bass.successions, pin.bass.successions);
    EXPECT_EQ(bass.wide, pin.bass.wide);
    EXPECT_EQ(bass.sixths, pin.bass.sixths);
  }
}

}  // namespace
}  // namespace bach::composer
