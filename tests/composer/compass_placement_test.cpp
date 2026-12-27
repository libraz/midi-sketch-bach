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
#include <utility>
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
  Material material;
  const auto placement = placeInOutputCompass(
      &result, &material, HarmonicPlan{}, Key::D, InstrumentType::Organ, kTicksPerBar,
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
  Material material;
  const auto placement = placeInOutputCompass(&result, &material, HarmonicPlan{}, Key::D,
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
  Material material;
  const auto placement = placeInOutputCompass(&result, &material, HarmonicPlan{}, Key::D,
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
  const auto placement = placeInOutputCompass(&result, &material, HarmonicPlan{}, Key::D,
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
  Material material;
  const auto placement =
      placeInOutputCompass(&result, &material, HarmonicPlan{}, Key::D, InstrumentType::Organ,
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
  bool middle_voice = false;  // `middle_pitch` on the last beat of the first bar.
  std::uint8_t middle_pitch = 48;
  std::array<std::uint8_t, 4> middle_around{};  // The middle voice's second bar; 0 for a rest.
  HarmonicPlan harmony;
};

ComposeResult seamScore(const SeamCase& scene) {
  ComposeResult result;
  addNote(&result, 0, scene.upper_leaps_at, 72, 0);
  addNote(&result, scene.upper_leaps_at, 3 * kTicksPerBar - scene.upper_leaps_at, 76, 0);
  for (int half = 0; half < 8; ++half)
    addNote(&result, 3 * kTicksPerBar + half * kTicksPerBeat / 2, kTicksPerBeat / 2, 84, 0);
  if (scene.middle_voice)
    addNote(&result, 3 * kTicksPerBeat, kTicksPerBeat, scene.middle_pitch, 1);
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
std::vector<int> raisedTones(const SeamCase& scene, VoiceId voice, Material material) {
  ComposeResult result = seamScore(scene);
  const ComposeResult before = result;
  const auto placement = placeInOutputCompass(&result, &material, scene.harmony, Key::D,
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

// One declared suspension of `voice`, a beat to each tone from beat `first` of the piece on.
SuspensionPattern heldFromBeat(VoiceId voice, int first) {
  SuspensionPattern held;
  held.voice = voice;
  held.preparation_tick = first * kTicksPerBeat;
  held.suspension_tick = (first + 1) * kTicksPerBeat;
  held.resolution_tick = (first + 2) * kTicksPerBeat;
  return held;
}

// The upper line's last bar, on C6, is declared too, so the bass is the cheaper line to move.
Material suspendedBass(std::vector<SuspensionPattern> bass) {
  Material material;
  material.suspension_patterns = std::move(bass);
  material.suspension_patterns.push_back(heldFromBeat(0, 12));
  material.suspension_patterns.push_back(heldFromBeat(0, 13));
  return material;
}

TEST(CompassPlacementTest, RaisedStretchDoesNotBeginInsideASuspension) {
  EXPECT_EQ(raisedBeats(SeamCase{}, suspendedBass({})), (Raised{0, 0, 0, 0, 0, 1, 1, 1}));
  EXPECT_EQ(raisedBeats(SeamCase{}, suspendedBass({heldFromBeat(2, 4)})),
            (Raised{0, 0, 0, 0, 1, 1, 1, 1}));
}

TEST(CompassPlacementTest, RaisedStretchDoesNotEndInsideASuspension) {
  SeamCase scene;
  scene.around = {38, 33, 38, 38};
  EXPECT_EQ(raisedBeats(scene, suspendedBass({})), (Raised{0, 0, 0, 0, 0, 1, 0, 0}));
  EXPECT_EQ(raisedBeats(scene, suspendedBass({heldFromBeat(2, 5)})),
            (Raised{0, 0, 0, 0, 0, 1, 1, 1}));
}

// The bar line stands inside the chain: the resolution of the first prepares the second.
TEST(CompassPlacementTest, RaisedStretchTakesAWholeChainOfSuspensions) {
  SeamCase scene;
  scene.before = {45, 50, 45, 43};
  EXPECT_EQ(raisedBeats(scene, suspendedBass({heldFromBeat(2, 2), heldFromBeat(2, 4)})),
            (Raised{0, 0, 1, 1, 1, 1, 1, 1}));
}

// The chain runs on past the bar after the one that is raised.
TEST(CompassPlacementTest, RaisedStretchTakesAChainThatEndsTwoBarsLater) {
  constexpr std::uint8_t kBassLine[16] = {45, 47, 45, 43, 40, 33, 38, 36,
                                          38, 36, 38, 36, 38, 36, 43, 43};
  ComposeResult result;
  for (int bar = 0; bar < 4; ++bar)
    addNote(&result, bar * kTicksPerBar, kTicksPerBar, 72, 0);
  for (int half = 0; half < 8; ++half)
    addNote(&result, 4 * kTicksPerBar + half * kTicksPerBeat / 2, kTicksPerBeat / 2, 84, 0);
  const std::size_t first_bass = result.notes.size();
  for (int beat = 0; beat < 16; ++beat)
    addNote(&result, beat * kTicksPerBeat, kTicksPerBeat, kBassLine[beat], 2);
  const ComposeResult before = result;
  Material material;
  material.suspension_patterns = {heldFromBeat(2, 5),  heldFromBeat(2, 7),  heldFromBeat(2, 9),
                                  heldFromBeat(2, 11), heldFromBeat(0, 16), heldFromBeat(0, 17)};
  const auto placement = placeInOutputCompass(&result, &material, HarmonicPlan{}, Key::D,
                                              InstrumentType::Organ, kTicksPerBar, kAcceptAll);
  ASSERT_TRUE(placement.has_value());
  expectInsideOrganCompass(result, Key::D, placement->octave_shift);
  std::vector<int> raised;
  for (std::size_t idx = first_bass; idx < result.notes.size(); ++idx)
    raised.push_back((static_cast<int>(result.notes[idx].pitch) - before.notes[idx].pitch) / 12);
  EXPECT_EQ(raised, (Raised{0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0}));
}

// The bass's three tones from beat `first` as `scene` writes them.
SuspensionPattern declaredFromBeat(const SeamCase& scene, int first) {
  SuspensionPattern held = heldFromBeat(2, first);
  const auto written = [&](int beat) {
    return beat < 4 ? scene.before[beat] : scene.around[beat - 4];
  };
  held.preparation_pitch = written(first);
  held.suspension_pitch = written(first + 1);
  held.resolution_pitch = written(first + 2);
  return held;
}

// Whether the bass's first declaration names the pitches its line has at its three ticks.
bool declarationSounds(const ComposeResult& score, const Material& material) {
  const SuspensionPattern& held = material.suspension_patterns.front();
  const auto sounds = [&](Tick tick, std::uint8_t pitch) {
    return std::any_of(score.notes.begin(), score.notes.end(), [&](const NoteEvent& note) {
      return note.voice == held.voice && note.start_tick == tick && note.pitch == pitch;
    });
  };
  return sounds(held.preparation_tick, held.preparation_pitch) &&
         sounds(held.suspension_tick, held.suspension_pitch) &&
         sounds(held.resolution_tick, held.resolution_pitch);
}

TEST(CompassPlacementTest, SuspensionMovedWholeTakesItsDeclarationAlong) {
  const SeamCase scene;
  for (const bool taken : {true, false}) {
    ComposeResult result = seamScore(scene);
    Material material = suspendedBass({declaredFromBeat(scene, 4)});
    std::vector<bool> sounded;
    const auto placement =
        placeInOutputCompass(&result, &material, HarmonicPlan{}, Key::D, InstrumentType::Organ,
                             kTicksPerBar, [&](const ComposeResult& placed) {
                               sounded.push_back(declarationSounds(placed, material));
                               return taken;
                             });
    ASSERT_TRUE(placement.has_value());
    ASSERT_FALSE(sounded.empty());
    EXPECT_TRUE(sounded.front());
    const SuspensionPattern& held = material.suspension_patterns.front();
    EXPECT_EQ(held.preparation_pitch, taken ? 50 : 38);
    EXPECT_EQ(held.suspension_pitch, taken ? 45 : 33);
    EXPECT_EQ(held.resolution_pitch, taken ? 47 : 35);
    EXPECT_TRUE(declarationSounds(result, material));
  }
}

// The C3 over the last beat of the first bar holds the preparation down, so the plan can only
// raise the other two tones; the declaration stays and the plan is refused by it.
TEST(CompassPlacementTest, SuspensionMovedInPartKeepsItsDeclaration) {
  SeamCase scene = sceneRaisedFromTheBarBefore();
  scene.middle_voice = true;
  ComposeResult result = seamScore(scene);
  const ComposeResult before = result;
  Material material = suspendedBass({declaredFromBeat(scene, 3)});
  int refused = 0;
  const auto placement = placeInOutputCompass(
      &result, &material, HarmonicPlan{}, Key::D, InstrumentType::Organ, kTicksPerBar,
      [&](const ComposeResult& placed) {
        // The bass's last beat of the first bar and first of the second.
        constexpr std::size_t kHeld = 14;
        if (placed.notes[kHeld].pitch == before.notes[kHeld].pitch &&
            placed.notes[kHeld + 1].pitch != before.notes[kHeld + 1].pitch) {
          ++refused;
          EXPECT_FALSE(declarationSounds(placed, material));
          EXPECT_EQ(material.suspension_patterns.front().preparation_pitch, 40);
          EXPECT_EQ(material.suspension_patterns.front().suspension_pitch, 38);
          EXPECT_EQ(material.suspension_patterns.front().resolution_pitch, 33);
        }
        return false;
      });
  ASSERT_TRUE(placement.has_value());
  EXPECT_EQ(refused, 1);
  EXPECT_EQ(material.suspension_patterns.front().preparation_pitch, 40);
  EXPECT_TRUE(declarationSounds(result, material));
}

// Begun at the A the stretch leaps a major seventh, begun at the bar line a minor one.
TEST(CompassPlacementTest, RaisedStretchBeginsOnAMinorSeventhRatherThanAMajorOne) {
  SeamCase scene;
  scene.before = {45, 47, 45, 36};
  scene.around = {34, 33, 35, 36};
  scene.middle_voice = true;
  EXPECT_EQ(raisedBeats(scene), (Raised{0, 0, 0, 0, 1, 1, 1, 1}));
}

// The minor seventh would now leave a C with a B2 above it: a tone that owes a step where the chord
// is G's. Where the C is the chord's root the clash is the other voice's to resolve, so the leap
// is let through.
TEST(CompassPlacementTest, RaisedStretchTakesNoMinorSeventhOffAToneThatOwesAStep) {
  SeamCase scene;
  scene.before = {45, 47, 45, 36};
  scene.around = {34, 33, 35, 36};
  scene.middle_voice = true;
  scene.middle_pitch = 47;
  scene.harmony.chords = {ChordEvent{}};
  scene.harmony.chords.front().root_pc = 7;
  EXPECT_EQ(raisedBeats(scene), (Raised{0, 0, 0, 0, 0, 1, 1, 1}));
  scene.harmony.chords.front().root_pc = 0;
  EXPECT_EQ(raisedBeats(scene), (Raised{0, 0, 0, 0, 1, 1, 1, 1}));
  // Nor under G's chord where nothing clashes with it.
  scene.harmony.chords.front().root_pc = 7;
  scene.middle_pitch = 48;
  EXPECT_EQ(raisedBeats(scene), (Raised{0, 0, 0, 0, 1, 1, 1, 1}));
}

// The C is again the chord's root under the B2, but a neighbour of the B flat it returns to.
TEST(CompassPlacementTest, RaisedStretchTakesNoMinorSeventhOffANeighbourThatReturns) {
  SeamCase scene;
  scene.before = {45, 47, 34, 36};
  scene.around = {34, 33, 35, 36};
  scene.middle_voice = true;
  scene.middle_pitch = 47;
  scene.harmony.chords = {ChordEvent{}};
  EXPECT_EQ(raisedBeats(scene), (Raised{0, 0, 0, 0, 0, 1, 1, 1}));
}

// Raised with the A's at both ends of its bar, the bass between them stands over a middle voice
// that is held where it is.
SeamCase sceneRaisedAcrossTheMiddleVoice(std::uint8_t middle) {
  SeamCase scene;
  scene.around = {33, 45, 45, 33};
  scene.middle_around = {0, middle, 0, 0};
  return scene;
}

TEST(CompassPlacementTest, RaisedStretchReturnsWhereItWouldCrossAnotherVoice) {
  const Material material = suspendedBass({heldFromBeat(1, 5)});
  EXPECT_EQ(raisedBeats(sceneRaisedAcrossTheMiddleVoice(52), material),
            (Raised{0, 0, 0, 0, 1, 0, 0, 1}));
  // Meeting the voice in unison is no crossing.
  EXPECT_EQ(raisedBeats(sceneRaisedAcrossTheMiddleVoice(57), material),
            (Raised{0, 0, 0, 0, 1, 1, 1, 1}));
}

TEST(CompassPlacementTest, RaisedStretchReturnsNoPartOfASuspension) {
  EXPECT_EQ(raisedBeats(sceneRaisedAcrossTheMiddleVoice(52),
                        suspendedBass({heldFromBeat(1, 5), heldFromBeat(2, 4)})),
            (Raised{0, 0, 0, 0, 1, 1, 1, 1}));
}

TEST(CompassPlacementTest, RaisedToneOutsideTheCompassDoesNotReturn) {
  SeamCase scene = sceneRaisedAcrossTheMiddleVoice(0);
  scene.middle_around = {44, 0, 0, 0};
  EXPECT_EQ(raisedBeats(scene, suspendedBass({heldFromBeat(1, 4)})),
            (Raised{0, 0, 0, 0, 1, 1, 1, 1}));
}

TEST(CompassPlacementTest, PieceOutsideTheCompassFailsOnce) {
  const auto failuresAt = [](std::uint8_t low, std::uint8_t high) {
    ComposeResult result;
    addNote(&result, 0, kTicksPerBar, high, 0);
    addNote(&result, 0, kTicksPerBar, low, 1);
    ValidationReport report;
    requireInsideCompass(result.notes, InstrumentType::Organ, -10, &report);
    return report.failures;
  };
  EXPECT_TRUE(failuresAt(34, 94).empty());
  for (const auto& failures : {failuresAt(33, 94), failuresAt(34, 95), failuresAt(33, 95)}) {
    ASSERT_EQ(failures.size(), 1u);
    EXPECT_EQ(failures.front().rule_id, "outside_instrument_compass");
    EXPECT_EQ(failures.front().kind, FailKind::MusicalFail);
  }
}

// Each spans the organ's compass and a semitone or two. The first lifts a suspension of the bass,
// the second the last of a chain, the third a chain longer than a bar; the fourth lifts a bass
// line that would cross the middle voice.
TEST(CompassPlacementTest, PieceWiderThanTheOrganSoundsInsideIt) {
  struct Request {
    SubjectCharacter character;
    Key tonic;
    bool is_minor;
    std::uint16_t bars;
    std::uint32_t seed;
  };
  for (const Request& wide : {Request{SubjectCharacter::Playful, Key::D, false, 124, 2},
                              Request{SubjectCharacter::Severe, Key::Cs, true, 124, 7},
                              Request{SubjectCharacter::Noble, Key::Cs, false, 64, 33},
                              Request{SubjectCharacter::Severe, Key::Cs, true, 128, 25}}) {
    ComposeRequest request;
    request.form = FormType::Fugue;
    request.character = wide.character;
    request.tonic = wide.tonic;
    request.is_minor = wide.is_minor;
    request.target_bars = wide.bars;
    request.seed = wide.seed;
    const test::ProductGateResult gate = test::runProductGate(request);
    EXPECT_TRUE(gate.ships()) << "seed " << wide.seed;
    EXPECT_GT(gate.placement.displaced_notes, 0u);
    expectInsideOrganCompass(gate.shipped, wide.tonic, gate.placement.octave_shift);
  }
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
  Material material;
  const auto placement = placeInOutputCompass(&result, &material, HarmonicPlan{}, Key::G,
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
  Material material;
  const auto placement = placeInOutputCompass(&result, &material, HarmonicPlan{}, Key::C,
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
          &result, &fixture.material, fixture.harmony, key, InstrumentType::Violin,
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

struct MovedSuspensions {
  std::size_t count = 0;
  std::size_t notes = 0;
};

// The suspensions whose declared pitches stand off the line as it was composed.
MovedSuspensions movedSuspensions(const test::ProductGateResult& gate) {
  MovedSuspensions result;
  std::set<std::size_t> moved;
  for (const SuspensionPattern& held : gate.fixture.material.suspension_patterns) {
    const bool as_composed = std::any_of(
        gate.composed.notes.begin(), gate.composed.notes.end(), [&](const NoteEvent& note) {
          return note.voice == held.voice && note.start_tick <= held.preparation_tick &&
                 held.preparation_tick < note.start_tick + note.duration &&
                 note.pitch == held.preparation_pitch;
        });
    result.count += as_composed ? 0 : 1;
    for (std::size_t idx = 0; idx < gate.shipped.notes.size(); ++idx) {
      const NoteEvent& note = gate.shipped.notes[idx];
      if (!as_composed && note.voice == held.voice && note.start_tick >= held.preparation_tick &&
          note.start_tick <= held.resolution_tick)
        moved.insert(idx);
    }
  }
  result.notes = moved.size();
  return result;
}

// The declared suspension tones that `gate`'s piece does not sound at their ticks, as written.
int unsoundedSuspensionTones(const test::ProductGateResult& gate) {
  int unsounded = 0;
  for (const SuspensionPattern& held : gate.fixture.material.suspension_patterns) {
    for (const auto& [tick, pitch] : {std::pair{held.preparation_tick, held.preparation_pitch},
                                      std::pair{held.suspension_tick, held.suspension_pitch},
                                      std::pair{held.resolution_tick, held.resolution_pitch}}) {
      bool sounds = false;
      for (std::size_t idx = 0; idx < gate.shipped.notes.size(); ++idx) {
        const NoteEvent& note = gate.shipped.notes[idx];
        const NoteProvenance& prov = gate.shipped.provenance[idx];
        const Tick start = prov.has_authored_note ? prov.authored_start_tick : note.start_tick;
        const Tick length = prov.has_authored_note ? prov.authored_duration : note.duration;
        sounds = sounds || (note.voice == held.voice && start <= tick && tick < start + length &&
                            (prov.has_authored_note ? prov.authored_pitch : note.pitch) == pitch);
      }
      unsounded += sounds ? 0 : 1;
    }
  }
  return unsounded;
}

// Every shipped fugue-form request. Of the notes a declaration pins, only those of a suspension
// moved whole change their octave, none inside a declared doubling does, and the bass of the
// placed pieces leaps by the pinned number of sixths.
TEST(CompassPlacementTest, ShippedPiecesMoveOnlyWholeSuspensionsAndKeepTheBassLeapCounts) {
  struct Pin {
    FormType form;
    std::size_t placed;
    std::size_t suspensions;
    LineLeaps bass;
  };
  // Every shipped request is read, so these rows bind by themselves. Sixths move with the tones the
  // bass is given and with the pieces placed: fugue 337 to 412 over six pieces more, prelude and
  // fugue 341 to 359 over four, all of which stand on the whole compass.
  const Pin pins[] = {
      {FormType::Fugue, 74, 10, {35825, 3405, 412}},
      {FormType::PreludeAndFugue, 77, 4, {24748, 4237, 359}},
      {FormType::FantasiaAndFugue, 32, 0, {3696, 1330, 161}},
      {FormType::ToccataAndFugue, 25, 0, {2053, 603, 39}},
  };
  constexpr VoiceId kBass = 2;
  for (const Pin& pin : pins) {
    SCOPED_TRACE(formTypeToString(pin.form));
    std::size_t placed = 0;
    std::size_t suspensions = 0;
    LineLeaps bass;
    test::ShippedSurface slice;
    slice.forms = {pin.form};
    test::sweepShippedCells(slice, [&](const test::ShippedCell& cell,
                                       const test::ProductGateResult& gate) {
      if (gate.placement.displaced_notes == 0)
        return;
      ++placed;
      const MovedSuspensions moved = movedSuspensions(gate);
      suspensions += moved.count;
      EXPECT_EQ(gate.placement.pinned_notes, moved.notes) << test::cellName(cell);
      EXPECT_EQ(unsoundedSuspensionTones(gate), 0) << test::cellName(cell);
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
    EXPECT_EQ(suspensions, pin.suspensions);
    EXPECT_EQ(bass.successions, pin.bass.successions);
    EXPECT_EQ(bass.wide, pin.bass.wide);
    EXPECT_EQ(bass.sixths, pin.bass.sixths);
  }
}

}  // namespace
}  // namespace bach::composer
