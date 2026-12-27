#include "composer/figuration_palette.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdlib>
#include <set>
#include <vector>

#include "composer/bar_material.h"
#include "composer/harmonic_plan.h"
#include "composer/texture_helpers.h"

namespace bach::composer {
namespace {

// A simple C-major 4-bar cycle plan (I - V - vi - V) whose chord roots track
// the ground pitch classes, mirroring how the ground-variation builders
// construct their plans.
std::vector<CycleBar> majorCyclePlan() {
  return {
      {0, false, 60, 0},  // I : ground C, start C4.
      {7, false, 55, 7},  // V : ground G, start G3.
      {9, true, 57, 9},   // vi: ground A, start A3.
      {7, false, 55, 7},  // V : ground G, start G3.
  };
}

/// @brief True when `pitch`'s class is one of the bar's anchor pitch classes.
bool isAnchorTone(int pitch, const CycleBar& bar, detail::Mode mode) {
  const std::vector<int> pcs = barAnchorPitchClasses(bar, mode);
  const int pc = ((pitch % 12) + 12) % 12;
  return std::find(pcs.begin(), pcs.end(), pc) != pcs.end();
}

/// @brief Pitch the note list sounds at `tick`, or -1 when it rests there.
///
/// The latest-starting covering note wins, matching how the shipped-output gate
/// reads a voice: a list may hold two notes overlapping one tick, and taking the
/// first in document order pairs tones from different places in the line.
int soundingPitchOf(const std::vector<MaterialNote>& notes, Tick tick) {
  int pitch = -1;
  Tick best_start = -1;
  for (const MaterialNote& note : notes) {
    if (note.start_tick > tick || tick >= note.start_tick + note.duration)
      continue;
    if (note.start_tick >= best_start) {
      best_start = note.start_tick;
      pitch = static_cast<int>(note.pitch);
    }
  }
  return pitch;
}

/// @brief True when `pitch`'s class is a tone of the chord's triad.
bool isTriadTone(int pitch, const detail::ChordSpec& chord) {
  const int third = chord.minor ? 3 : 4;
  const int pc = ((pitch % 12) + 12) % 12;
  return pc == chord.root_pc % 12 || pc == (chord.root_pc + third) % 12 ||
         pc == (chord.root_pc + 7) % 12;
}

// --- kSawtooth ---------------------------------------------------------------

TEST(FigurationPaletteSawtooth, BeatOnsetsAreChordToneAnchors) {
  const std::vector<CycleBar> plan = majorCyclePlan();
  std::vector<MaterialNote> notes;
  appendSawtoothCycle(notes, 0, plan, /*register_shift=*/0, /*anchor_rotation=*/0,
                      /*notes_per_beat=*/2, detail::Mode::Major);

  ASSERT_EQ(notes.size(), plan.size() * 3 * 2);  // bars * beats * subdivision.
  for (std::size_t i = 0; i < notes.size(); ++i) {
    const MaterialNote& note = notes[i];
    if (note.start_tick % kTicksPerBeat != 0)
      continue;  // only beat onsets are anchor-guaranteed.
    const int bar = static_cast<int>(note.start_tick / kTicksPerBar34);
    EXPECT_TRUE(isAnchorTone(note.pitch, plan[static_cast<std::size_t>(bar)], detail::Mode::Major))
        << "beat onset at tick " << note.start_tick << " pitch " << static_cast<int>(note.pitch);
  }
}

TEST(FigurationPaletteSawtooth, AnchorsStayInsideOctaveBandAroundCenter) {
  const std::vector<CycleBar> plan = majorCyclePlan();
  for (int shift : {0, 5}) {
    std::vector<MaterialNote> notes;
    appendSawtoothCycle(notes, 0, plan, shift, /*anchor_rotation=*/1,
                        /*notes_per_beat=*/1, detail::Mode::Major);
    const int center = plan.front().low_tone + shift;
    for (const MaterialNote& note : notes) {
      EXPECT_GE(static_cast<int>(note.pitch), center - 12);
      EXPECT_LE(static_cast<int>(note.pitch), center + 12);
    }
  }
}

TEST(FigurationPaletteSawtooth, FillsStepTowardTheNextAnchorWithoutLeaps) {
  const std::vector<CycleBar> plan = majorCyclePlan();
  std::vector<MaterialNote> notes;
  appendSawtoothCycle(notes, 0, plan, 0, 0, /*notes_per_beat=*/4, detail::Mode::Major);
  // Within one beat the fill moves at most one diatonic degree per sub-note,
  // except the echappee bend on the final sub (two degrees, at most a third):
  // a fill that would land exactly on the next anchor bends one step past it
  // instead of re-attacking the anchor's pitch. Consecutive notes of the same
  // beat therefore stay within 4 semitones and never repeat a pitch.
  for (std::size_t i = 1; i < notes.size(); ++i) {
    if (notes[i].start_tick / kTicksPerBeat != notes[i - 1].start_tick / kTicksPerBeat)
      continue;
    EXPECT_LE(std::abs(static_cast<int>(notes[i].pitch) - static_cast<int>(notes[i - 1].pitch)), 4)
        << "intra-beat fill leap at tick " << notes[i].start_tick;
    EXPECT_NE(static_cast<int>(notes[i].pitch), static_cast<int>(notes[i - 1].pitch))
        << "intra-beat repeated pitch at tick " << notes[i].start_tick;
  }
}

// --- barAnchorPitchClasses ----------------------------------------------------

// Out-of-scale triad tones flatten to the scale tone a semitone below BEFORE
// the ground-consonance filter. Minor ii (D-F-A): the A flattens to Ab, which
// the filter rejects as a tritone over the D ground -- anchors are {D, F}.
TEST(FigurationPaletteAnchors, MinorTwoChordFlattensRaisedFifthAndRejectsTritone) {
  const CycleBar bar{2, true, 50, 2};  // ii over a D ground (C minor).
  const std::vector<int> pcs = barAnchorPitchClasses(bar, detail::Mode::Minor);
  EXPECT_EQ(pcs, (std::vector<int>{2, 5}));
}

// Major B-root bar (bass B treated as a major root, B-D#-F#): the D# flattens
// to D (a consonant third over the B ground); the F# flattens to F, which the
// filter rejects as a tritone -- anchors are {B, D}.
TEST(FigurationPaletteAnchors, MajorBRootFlattensThirdAndRejectsTritoneFifth) {
  const CycleBar bar{11, false, 59, 11};
  const std::vector<int> pcs = barAnchorPitchClasses(bar, detail::Mode::Major);
  EXPECT_EQ(pcs, (std::vector<int>{11, 2}));
}

// --- kScalarWave (3/4 cycle form) ---------------------------------------------

// Every beat onset of the wave must be consonant with the held ground: either
// one of the bar's anchor pitch classes or a tone whose interval class over
// the ground is consonant (thirds and sixths are as clean as chord tones).
// The free-running wave once anchored only bar downbeats, which left
// dissonant tones on the beats of entire sixteenth-tier cycles -- audible as
// sustained dissonance over the ground. Snapping is reserved for genuinely
// dissonant positions so low density tiers keep a stepwise surface.
TEST(FigurationPaletteScalarWave, BeatOnsetsAreConsonantWithGround) {
  const std::vector<CycleBar> minor_plan = {
      {0, true, 60, 0},     // i  : ground C.
      {10, false, 58, 10},  // VII: ground Bb.
      {2, true, 50, 2},     // ii : ground D (anchors flatten the raised fifth).
      {7, false, 55, 7},    // V  : ground G.
  };
  for (int notes_per_beat : {1, 2, 4}) {
    std::vector<MaterialNote> notes;
    appendScalarWaveCycle(notes, 0, minor_plan, /*band_lo=*/60, /*band_hi=*/79,
                          /*phase_rotation=*/3, /*descending_start=*/false, notes_per_beat,
                          detail::Mode::Minor);
    for (const MaterialNote& note : notes) {
      if (note.start_tick % kTicksPerBeat != 0)
        continue;  // only beat onsets are consonance-guaranteed.
      const int bar = static_cast<int>(note.start_tick / kTicksPerBar34);
      const CycleBar& plan_bar = minor_plan[static_cast<std::size_t>(bar)];
      EXPECT_TRUE(isConsonantIc(static_cast<int>(note.pitch) - plan_bar.ground_pc))
          << "npb " << notes_per_beat << " beat onset at tick " << note.start_tick << " pitch "
          << static_cast<int>(note.pitch);
    }
  }
}

TEST(FigurationPaletteScalarWave, CycleStaysInBandAndConjunct) {
  const std::vector<CycleBar> plan = majorCyclePlan();
  constexpr int kBandLo = 60;
  constexpr int kBandHi = 79;
  for (int rotation : {0, 2, 4}) {
    std::vector<MaterialNote> notes;
    appendScalarWaveCycle(notes, 0, plan, kBandLo, kBandHi, rotation,
                          /*descending_start=*/rotation % 2 == 0, /*notes_per_beat=*/2,
                          detail::Mode::Major);
    ASSERT_EQ(notes.size(), plan.size() * 3 * 2);
    for (std::size_t i = 0; i < notes.size(); ++i) {
      // Band clamp: the wave folds at the edges instead of escaping the band.
      EXPECT_GE(static_cast<int>(notes[i].pitch), kBandLo);
      EXPECT_LE(static_cast<int>(notes[i].pitch), kBandHi);
      if (i == 0)
        continue;
      // Conjunct surface: one diatonic step (<= 2 semitones) per note. A beat
      // onset may combine the wave advance with the chord-tone snap (up to
      // three diatonic steps, <= 5 semitones), never a genuine leap.
      const bool beat_head = notes[i].start_tick % kTicksPerBeat == 0;
      EXPECT_LE(std::abs(static_cast<int>(notes[i].pitch) - static_cast<int>(notes[i - 1].pitch)),
                beat_head ? 5 : 2)
          << "leap at tick " << notes[i].start_tick;
    }
  }
}

// --- kScalarWave (4/4 bar form) -----------------------------------------------

TEST(FigurationPaletteScalarWaveBar, FirstBarOpensOnTriadToneInBand) {
  const detail::ChordSpec chord{0, false};  // C major.
  constexpr int kBase = 60;
  constexpr int kCeil = 84;
  std::vector<MaterialNote> notes;
  int prev_pitch = -1;
  appendScalarWaveBar(notes, /*bar=*/0, chord, detail::Mode::Major, /*notes_per_beat=*/4, kBase,
                      kCeil, /*offset=*/2, prev_pitch);
  ASSERT_EQ(notes.size(), 16u);
  EXPECT_TRUE(isTriadTone(notes.front().pitch, chord));
  for (const MaterialNote& note : notes) {
    EXPECT_GE(static_cast<int>(note.pitch), kBase);
    EXPECT_LE(static_cast<int>(note.pitch), kCeil);
  }
  EXPECT_EQ(prev_pitch, static_cast<int>(notes.back().pitch));
}

TEST(FigurationPaletteScalarWaveBar, ChainsConjunctlyAcrossBars) {
  const detail::ChordSpec tonic{0, false};
  const detail::ChordSpec dominant{7, false};
  constexpr int kBase = 60;
  constexpr int kCeil = 84;
  std::vector<MaterialNote> notes;
  int prev_pitch = -1;
  appendScalarWaveBar(notes, 0, tonic, detail::Mode::Major, 2, kBase, kCeil, 0, prev_pitch);
  const int bar_boundary_prev = prev_pitch;
  appendScalarWaveBar(notes, 1, dominant, detail::Mode::Major, 2, kBase, kCeil, 0, prev_pitch);
  // The second bar's downbeat is the dominant chord tone nearest the previous
  // bar's last pitch (no re-snap to the band floor).
  const MaterialNote& second_bar_head = notes[8];
  EXPECT_EQ(second_bar_head.start_tick, kTicksPerBar);
  EXPECT_TRUE(isTriadTone(second_bar_head.pitch, dominant));
  EXPECT_LE(std::abs(static_cast<int>(second_bar_head.pitch) - bar_boundary_prev), 4)
      << "bar boundary should chain conjunctly, not leap to the band floor";
}

TEST(FigurationPaletteScalarWaveBar, OversizedOffsetFallsBackToBandFloorAnchor) {
  const detail::ChordSpec chord{0, false};
  constexpr int kBase = 60;
  constexpr int kCeil = 72;  // anchor window is [60, 66]: C4 / E4 only.
  std::vector<MaterialNote> notes;
  int prev_pitch = -1;
  appendScalarWaveBar(notes, 0, chord, detail::Mode::Major, 1, kBase, kCeil,
                      /*offset=*/12, prev_pitch);
  // A start offset that escapes the anchor window snaps back to the lowest
  // triad tone at or above the band floor.
  EXPECT_EQ(static_cast<int>(notes.front().pitch), 60);
}

// With rotate_figures the bar figure cycles through four shapes keyed by
// (bar + offset) % 4: broken-third chain, one dive, plain wave, triad
// arpeggio sweep. Pin the rotation breadth: one four-bar cycle produces at
// least three distinct interval multisets, and exactly the arpeggio bar
// consists of triad tones only (every step figure carries non-triad passing
// tones). Losing a figure -- or the rotation itself -- re-concentrates the
// long-form interval-bigram surface this rotation exists to spread.
TEST(FigurationPaletteScalarWaveBar, RotationCyclesFourDistinctFigures) {
  const detail::ChordSpec chord{0, false};
  int prev_pitch = -1;
  std::set<std::multiset<int>> signatures;
  int all_triad_bars = 0;
  for (int bar = 0; bar < 4; ++bar) {
    std::vector<MaterialNote> notes;
    appendScalarWaveBar(notes, bar, chord, detail::Mode::Major, /*notes_per_beat=*/4,
                        /*base_midi=*/60, /*ceil_midi=*/84, /*offset=*/0, prev_pitch,
                        /*rotate_figures=*/true);
    ASSERT_EQ(notes.size(), 16u);
    std::multiset<int> signature;
    bool all_triad = true;
    for (std::size_t idx = 0; idx < notes.size(); ++idx) {
      if (idx > 0) {
        signature.insert(static_cast<int>(notes[idx].pitch) -
                         static_cast<int>(notes[idx - 1].pitch));
      }
      all_triad = all_triad && isTriadTone(static_cast<int>(notes[idx].pitch), chord);
    }
    all_triad_bars += all_triad ? 1 : 0;
    signatures.insert(signature);
  }
  EXPECT_GE(signatures.size(), 3u) << "bar figures collapsed";
  EXPECT_EQ(all_triad_bars, 1) << "expected exactly one arpeggio-sweep bar per cycle";
}

// Triplet mode subdivides every beat into six sixteenth-triplet notes of
// exactly 80 ticks, keeping the downbeat chord-tone anchor and the stepwise
// wave surface (the tightened drive into the fugue).
TEST(FigurationPaletteScalarWaveBar, TripletModeEmits80TickNotesStillChordAnchored) {
  const detail::ChordSpec chord{0, false};  // C major.
  constexpr int kBase = 60;
  constexpr int kCeil = 84;
  std::vector<MaterialNote> notes;
  int prev_pitch = -1;
  appendScalarWaveBar(notes, /*bar=*/0, chord, detail::Mode::Major, /*notes_per_beat=*/4, kBase,
                      kCeil, /*offset=*/0, prev_pitch, /*rotate_figures=*/false, /*triplet=*/true);
  ASSERT_EQ(notes.size(), 24u);  // 6 triplets * 4 beats.
  for (const MaterialNote& note : notes) {
    EXPECT_EQ(note.duration, static_cast<Tick>(80));
    EXPECT_GE(static_cast<int>(note.pitch), kBase);
    EXPECT_LE(static_cast<int>(note.pitch), kCeil);
  }
  // The bar opens on a chord tone, and every note steps by at most one diatonic
  // step (<= 2 semitones) from the previous one -- the conjunct wave surface.
  EXPECT_TRUE(isTriadTone(notes.front().pitch, chord));
  for (std::size_t i = 1; i < notes.size(); ++i) {
    EXPECT_LE(std::abs(static_cast<int>(notes[i].pitch) - static_cast<int>(notes[i - 1].pitch)), 2)
        << "leap in triplet wave at index " << i;
  }
  // Each beat onset lands on a whole-tick beat boundary.
  for (int beat = 0; beat < 4; ++beat) {
    EXPECT_EQ(notes[static_cast<std::size_t>(beat * 6)].start_tick,
              static_cast<Tick>(beat) * kTicksPerBeat);
  }
}

TEST(FigurationPaletteScalarWaveBar, CascadeBarLeapsASixthAndFillsByContraryStep) {
  // The (bar + offset) % 4 == 2 figure is the sixth-leap cascade: with
  // offset 0, bar 2 must contain at least one ascending leap of a sixth or
  // more, and every such leap must land on a chord tone and be followed by
  // descending motion (the classical leap-then-contrary-fill resolution).
  const detail::ChordSpec chord{0, false};
  int prev_pitch = -1;
  std::vector<MaterialNote> notes;
  for (int bar = 0; bar <= 2; ++bar) {
    notes.clear();
    appendScalarWaveBar(notes, bar, chord, detail::Mode::Major, /*notes_per_beat=*/4,
                        /*base_midi=*/60, /*ceil_midi=*/84, /*offset=*/0, prev_pitch,
                        /*rotate_figures=*/true);
  }
  ASSERT_EQ(notes.size(), 16u);
  int ascending_sixth_leaps = 0;
  for (std::size_t idx = 1; idx < notes.size(); ++idx) {
    const int interval =
        static_cast<int>(notes[idx].pitch) - static_cast<int>(notes[idx - 1].pitch);
    if (interval >= 8) {
      ++ascending_sixth_leaps;
      EXPECT_TRUE(isTriadTone(static_cast<int>(notes[idx].pitch), chord))
          << "leap target at index " << idx << " is not a chord tone";
      if (idx + 1 < notes.size()) {
        EXPECT_LT(static_cast<int>(notes[idx + 1].pitch), static_cast<int>(notes[idx].pitch))
            << "leap at index " << idx << " is not filled by contrary descent";
      }
    }
  }
  EXPECT_GE(ascending_sixth_leaps, 1) << "cascade bar emitted no ascending sixth leap";
}

TEST(FigurationPaletteScalarWaveBar, RotatingBarsNeverRepeatThePreviousPitchAtTheSeam) {
  // The conjunct bar chain picks the chord tone nearest the previous bar's
  // last pitch; in rotation mode that candidate must not BE the previous
  // pitch, or nearly every bar seam stamps an interval-0 pair the corpus
  // distribution does not have.
  const detail::ChordSpec chord{0, false};
  int prev_pitch = -1;
  int last_pitch = -1;
  for (int bar = 0; bar < 8; ++bar) {
    std::vector<MaterialNote> notes;
    appendScalarWaveBar(notes, bar, chord, detail::Mode::Major, /*notes_per_beat=*/4,
                        /*base_midi=*/60, /*ceil_midi=*/84, /*offset=*/0, prev_pitch,
                        /*rotate_figures=*/true);
    ASSERT_FALSE(notes.empty());
    if (last_pitch >= 0) {
      EXPECT_NE(static_cast<int>(notes.front().pitch), last_pitch)
          << "bar " << bar << " opens by repeating the previous bar's last pitch";
    }
    last_pitch = static_cast<int>(notes.back().pitch);
  }
}

// --- kFiguration ----------------------------------------------------------------

TEST(FigurationPaletteFigurationWave, DownbeatsAreChordTonesAndLineStaysInBand) {
  const detail::ChordSpec chord{0, false};
  constexpr int kBandLo = 51;
  constexpr int kBandHi = 66;
  ThemeToneRegistry registry;
  FigurationSection section;
  int prev_anchor = 0;
  appendFigurationWaveBar(registry, section, /*bar=*/0, /*voice=*/1, chord, detail::Mode::Major,
                          /*notes_per_beat=*/2, /*offset=*/1, prev_anchor, kBandLo, kBandHi,
                          /*num_voices=*/3);
  ASSERT_EQ(section.notes.size(), 8u);
  EXPECT_TRUE(isTriadTone(section.notes.front().pitch, chord));
  for (const MaterialNote& note : section.notes) {
    EXPECT_GE(static_cast<int>(note.pitch), kBandLo);
    EXPECT_LE(static_cast<int>(note.pitch), kBandHi);
  }
  EXPECT_EQ(prev_anchor, static_cast<int>(section.notes.back().pitch));
}

TEST(FigurationPaletteFigurationWave, FormsNoPerfectParallelAgainstRegistryVoice) {
  // Earlier voice (V0): an ascending C-major scale in quarters across 4 bars --
  // the motion shape most likely to drag a same-direction line into parallels.
  ThemeToneRegistry registry;
  const int kScale[8] = {72, 74, 76, 77, 79, 81, 83, 84};
  for (int bar = 0; bar < 4; ++bar) {
    for (int beat = 0; beat < 4; ++beat) {
      const Tick tick = static_cast<Tick>(bar) * kTicksPerBar + beat * kTicksPerBeat;
      registry.record(tick, /*voice=*/0, kScale[(bar * 4 + beat) % 8], kTicksPerBeat);
    }
  }

  const detail::ChordSpec chord{0, false};
  FigurationSection section;
  int prev_anchor = 0;
  for (int bar = 0; bar < 4; ++bar) {
    appendFigurationWaveBar(registry, section, bar, /*voice=*/1, chord, detail::Mode::Major,
                            /*notes_per_beat=*/2, /*offset=*/0, prev_anchor, 51, 66,
                            /*num_voices=*/3);
  }

  // Check every consecutive pair of figuration notes against V0's concurrent
  // motion: no same-direction arrival on a perfect 5th/8th may survive.
  int parallels = 0;
  for (std::size_t i = 1; i < section.notes.size(); ++i) {
    const MaterialNote& prev = section.notes[i - 1];
    const MaterialNote& curr = section.notes[i];
    const int other_prev = registry.soundingPitchInVoice(0, prev.start_tick);
    const int other_curr = registry.soundingPitchInVoice(0, curr.start_tick);
    if (other_prev < 0 || other_curr < 0)
      continue;
    if (formsPerfectParallel(prev.pitch, curr.pitch, other_prev, other_curr))
      ++parallels;
  }
  EXPECT_EQ(parallels, 0);
}

TEST(FigurationPaletteFigurationWave, StepEscapeReachesOutsideTheWorkingWindow) {
  // The wave's step guard escapes a faulting step through three tones: the
  // reversed step and a scale third either way. The working window that keeps
  // the ordinary walk conjunct must not also bound that escape -- a third-skip
  // rejected for sitting a tone outside the window leaves the guard with only
  // the reversed step, and when that one is the parallel the wave ships it.
  //
  // Swept rather than pinned to one setting: the situation needs the window
  // edge, the earlier voice's stride and the figuration's own stride to line up,
  // and which combination does that is not something to assert by eye.
  const int kAscending[8] = {72, 74, 76, 77, 79, 81, 83, 84};
  const int kDescending[8] = {84, 83, 81, 79, 77, 76, 74, 72};
  const Tick kStrides[3] = {kTicksPerBeat, kTicksPerBeat / 2, kTicksPerBeat / 4};

  for (const bool ascending : {true, false}) {
    for (const Tick stride : kStrides) {
      for (const int notes_per_beat : {2, 4}) {
        for (int offset = 0; offset < 4; ++offset) {
          for (int transpose = -6; transpose <= 5; ++transpose) {
            SCOPED_TRACE(testing::Message() << "ascending=" << ascending << " stride=" << stride
                                            << " notes_per_beat=" << notes_per_beat
                                            << " offset=" << offset << " transpose=" << transpose);
            ThemeToneRegistry registry;
            const int* line = ascending ? kAscending : kDescending;
            int step_index = 0;
            for (Tick tick = 0; tick < 4 * kTicksPerBar; tick += stride) {
              registry.record(tick, /*voice=*/0, line[step_index % 8] + transpose, stride);
              ++step_index;
            }

            const detail::ChordSpec chord{0, false};
            FigurationSection section;
            int prev_anchor = 0;
            for (int bar = 0; bar < 4; ++bar) {
              appendFigurationWaveBar(registry, section, bar, /*voice=*/1, chord,
                                      detail::Mode::Major, notes_per_beat, offset, prev_anchor, 51,
                                      66,
                                      /*num_voices=*/3);
            }

            // Walked over the union of both voices' onsets, which is the grain the
            // shipped-output gate judges at and the grain the guard samples for:
            // reading the earlier voice only at this line's own onsets skips the
            // onsets it attacked in between and asks about a motion pair nobody
            // hears. Only true parallels are asserted. A hidden perfect is a fault
            // the escape vocabulary is sometimes allowed to settle for -- that
            // ranking is deliberate -- but a true one it never is.
            std::set<Tick> onsets;
            for (const MaterialNote& note : section.notes)
              onsets.insert(note.start_tick);
            for (Tick tick = 0; tick < 4 * kTicksPerBar; tick += stride)
              onsets.insert(tick);

            int line_prev = -1;
            int other_prev = -1;
            for (const Tick tick : onsets) {
              const int line_now = soundingPitchOf(section.notes, tick);
              const int other_now = registry.soundingPitchInVoice(0, tick);
              if (line_now < 0 || other_now < 0) {
                line_prev = -1;
                other_prev = -1;
                continue;
              }
              if (line_prev >= 0 && other_prev >= 0) {
                EXPECT_FALSE(formsStrictPerfectParallel(line_prev, line_now, other_prev, other_now))
                    << "true parallel at tick " << tick << ": " << line_prev << "->" << line_now
                    << " against " << other_prev << "->" << other_now;
              }
              line_prev = line_now;
              other_prev = other_now;
            }
          }
        }
      }
    }
  }
}

TEST(FigurationPaletteFigurationWave, BarFigureRotationVariesIntervalVocabulary) {
  // The wave rotates its bar figure by bar % 3: broken-third chain (0), one
  // fourth/fifth dive (1), plain stepwise wave (2). With no other voice in the
  // registry the vetting fallbacks never replace a figure note, so the bar
  // interval vocabulary is the figure's own.
  const detail::ChordSpec chord{0, false};
  auto bar_intervals = [&](int bar) {
    ThemeToneRegistry registry;
    FigurationSection section;
    int prev_anchor = 0;
    appendFigurationWaveBar(registry, section, bar, /*voice=*/1, chord, detail::Mode::Major,
                            /*notes_per_beat=*/2, /*offset=*/1, prev_anchor, 51, 66,
                            /*num_voices=*/3);
    std::vector<int> intervals;
    for (std::size_t i = 1; i < section.notes.size(); ++i) {
      intervals.push_back(std::abs(static_cast<int>(section.notes[i].pitch) -
                                   static_cast<int>(section.notes[i - 1].pitch)));
    }
    return intervals;
  };
  // Broken-third bar: at least two third-sized (or larger) moves.
  const std::vector<int> thirds = bar_intervals(0);
  EXPECT_GE(std::count_if(thirds.begin(), thirds.end(), [](int iv) { return iv >= 3; }), 2)
      << "broken-third bar lost its third vocabulary";
  // Dive bar: at least one fourth-or-larger leap.
  const std::vector<int> dive = bar_intervals(1);
  EXPECT_GE(std::count_if(dive.begin(), dive.end(), [](int iv) { return iv >= 4; }), 1)
      << "dive bar lost its leap";
  // Plain bar: conjunct -- steps dominate (anchor snaps may reach a third).
  const std::vector<int> plain = bar_intervals(2);
  EXPECT_GE(std::count_if(plain.begin(), plain.end(), [](int iv) { return iv <= 2; }),
            static_cast<long>(plain.size()) - 2)
      << "plain wave bar is no longer conjunct";
}

/// @brief One bar of the bass figuration in eighths under a tone the top voice holds, home on C.
std::vector<int> bassWaveUnder(int held_pitch, const detail::ChordSpec& chord, detail::Mode mode,
                               int bar, int offset) {
  HarmonicPlan plan;
  plan.is_minor = mode == detail::Mode::Minor;
  ChordEvent event;
  event.root_pc = chord.root_pc;
  event.quality = chord.minor ? composer::ChordQuality::Minor : composer::ChordQuality::Major;
  plan.chords.push_back(event);
  ThemeToneRegistry registry;
  registry.record(bar * kTicksPerBar, /*voice=*/0, held_pitch, kTicksPerBar);
  FigurationSection section;
  int prev_anchor = 0;
  appendFigurationWaveBar(registry, section, bar, /*voice=*/2, chord, mode, /*notes_per_beat=*/2,
                          offset, prev_anchor, 33, 50, /*num_voices=*/3,
                          /*cadential_close=*/false, &plan, /*head_on_chord=*/true);
  std::vector<int> pitches;
  for (const MaterialNote& note : section.notes)
    pitches.push_back(static_cast<int>(note.pitch));
  return pitches;
}

bool soundsClass(const std::vector<int>& pitches, int pitch_class) {
  return std::any_of(pitches.begin(), pitches.end(),
                     [&](int pitch) { return pitch % 12 == pitch_class; });
}

// The interval of the bar's one dive: from the third beat to the eighth after it.
int diveOf(const std::vector<int>& pitches) {
  return std::abs(pitches.at(5) - pitches.at(4));
}

TEST(FigurationPaletteFigurationWave, BassStepsAroundALetterHeldInAnotherInflection) {
  const detail::ChordSpec tonic{0, false};
  // F natural is the wave's own tone under a held D and gives way under a held F sharp.
  EXPECT_TRUE(soundsClass(bassWaveUnder(62, tonic, detail::Mode::Major, 0, 3), 5));
  EXPECT_FALSE(soundsClass(bassWaveUnder(66, tonic, detail::Mode::Major, 0, 3), 5));
  // In minor the raised leading tone, as the theme writes it, moves the lowered seventh away.
  const detail::ChordSpec major_two{2, false};
  EXPECT_TRUE(soundsClass(bassWaveUnder(70, major_two, detail::Mode::Minor, 0, 0), 10));
  EXPECT_FALSE(soundsClass(bassWaveUnder(71, major_two, detail::Mode::Minor, 0, 0), 10));
}

TEST(FigurationPaletteFigurationWave, BassDiveInMajorPrefersThePerfectIntervalToATritone) {
  EXPECT_EQ(diveOf(bassWaveUnder(62, {0, false}, detail::Mode::Major, 4, 0)), 5);
}

TEST(FigurationPaletteFigurationWave, BassDiveKeepsATritoneOntoTheChordAndInMinor) {
  // B is the third of the G major chord; the C that would replace it is no tone of it.
  const std::vector<int> onto_chord = bassWaveUnder(69, {7, false}, detail::Mode::Major, 4, 0);
  EXPECT_EQ(diveOf(onto_chord), 6);
  EXPECT_EQ(onto_chord.at(5) % 12, 11);
  EXPECT_EQ(diveOf(bassWaveUnder(60, {0, false}, detail::Mode::Minor, 4, 2)), 6);
}

// Where the bass figuration sounds: the upper voices' held tones, the chord and the passage's key.
struct WaveScene {
  detail::ChordSpec chord{0, false};
  detail::Mode mode = detail::Mode::Major;
  int top = 0;      // held by the top voice for the whole bar.
  int middle = -1;  // held by the middle voice when set.
  int bar = 0;
  int local_tonic = -1;  // the key the passage has moved to, when set.
  detail::Mode local_mode = detail::Mode::Major;
  int offset = 0;      // where in its figure the bar starts.
  int top_after = -1;  // the top voice's tone from `change` on, when set.
  int change = 0;      // the eighth at which the top voice moves.
  int voice = 2;       // the line's own voice.
};

/// @brief One bar of the bass figuration in eighths.
std::vector<int> bassWaveIn(const WaveScene& scene) {
  HarmonicPlan plan;
  plan.is_minor = scene.mode == detail::Mode::Minor;
  ChordEvent event;
  event.root_pc = scene.chord.root_pc;
  event.quality = scene.chord.minor ? composer::ChordQuality::Minor : composer::ChordQuality::Major;
  plan.chords.push_back(event);
  if (scene.local_tonic >= 0) {
    ModulationEvent modulation;
    modulation.to_tonic_pc = static_cast<std::uint8_t>(scene.local_tonic);
    modulation.to_is_minor = scene.local_mode == detail::Mode::Minor;
    plan.modulations.push_back(modulation);
  }
  ThemeToneRegistry registry;
  const Tick head = scene.bar * kTicksPerBar;
  const Tick held = scene.top_after < 0 ? kTicksPerBar : scene.change * kTicksPerBeat / 2;
  registry.record(head, /*voice=*/0, scene.top, held);
  if (scene.top_after >= 0)
    registry.record(head + held, /*voice=*/0, scene.top_after, kTicksPerBar - held);
  if (scene.middle >= 0)
    registry.record(scene.bar * kTicksPerBar, /*voice=*/1, scene.middle, kTicksPerBar);
  FigurationSection section;
  int prev_anchor = 0;
  appendFigurationWaveBar(registry, section, scene.bar, scene.voice, scene.chord, scene.mode,
                          /*notes_per_beat=*/2, scene.offset, prev_anchor, 33, 50,
                          /*num_voices=*/3, /*cadential_close=*/false, &plan,
                          /*head_on_chord=*/true);
  std::vector<int> pitches;
  for (const MaterialNote& note : section.notes)
    pitches.push_back(static_cast<int>(note.pitch));
  EXPECT_EQ(pitches.size(), 8u);
  return pitches;
}

// Each scene below makes a step sound a letter the top voice holds in another inflection, so the
// bass has to take another tone there.
TEST(FigurationPaletteFigurationWave, ToneReplacingACrossRelationStaysUnderTheMiddleVoice) {
  const std::vector<int> bass = bassWaveIn({{5, true}, detail::Mode::Major, 66, 46});
  EXPECT_LE(*std::max_element(bass.begin() + 1, bass.end()), 46);
}

TEST(FigurationPaletteFigurationWave, ToneReplacingACrossRelationMayLieAFourthAway) {
  // E flat is held: the step's E natural gives way to F, a fourth above the C before it.
  const std::vector<int> bass = bassWaveIn({{0, false}, detail::Mode::Minor, 75});
  EXPECT_FALSE(soundsClass(bass, 4));
  EXPECT_EQ(bass.at(3) % 12, 5);
}

TEST(FigurationPaletteFigurationWave, CrossRelationIsJudgedOnTheToneAsWritten) {
  // D natural against the held D flat, though the passage's key would respell it.
  WaveScene scene{{5, true}, detail::Mode::Major, 73};
  scene.local_tonic = 10;
  scene.local_mode = detail::Mode::Minor;
  EXPECT_FALSE(soundsClass(bassWaveIn(scene), 2));
}

TEST(FigurationPaletteFigurationWave, ToneReplacingACrossRelationCompletesNoShake) {
  const std::vector<int> bass = bassWaveIn({{0, true}, detail::Mode::Minor, 64});
  for (std::size_t idx = 3; idx < bass.size(); ++idx) {
    EXPECT_FALSE(bass[idx] == bass[idx - 2] && bass[idx - 1] == bass[idx - 3] &&
                 bass[idx] != bass[idx - 1])
        << "tone " << idx;
  }
}

TEST(FigurationPaletteFigurationWave, ToneReplacingACrossRelationClashesOnlyAsAChordTone) {
  // B flat would stand a tritone from the held E and is no tone of C minor.
  EXPECT_FALSE(soundsClass(bassWaveIn({{0, true}, detail::Mode::Minor, 64}), 10));
}

TEST(FigurationPaletteFigurationWave, ToneReplacingACrossRelationPrefersOneWithoutAClash) {
  // C is the chord's fifth, but a semitone over the held B; D is taken.
  const std::vector<int> bass = bassWaveIn({{5, false}, detail::Mode::Minor, 71, -1, 1});
  for (const int pitch : bass)
    EXPECT_NE((71 - pitch) % 12, 11) << pitch;
}

TEST(FigurationPaletteFigurationWave, ToneReplacingACrossRelationIsTheNearest) {
  const std::vector<int> bass = bassWaveIn({{5, false}, detail::Mode::Major, 66});
  EXPECT_LE(std::abs(bass.at(7) - bass.at(6)), 2);
}

TEST(FigurationPaletteFigurationWave, ToneReplacingACrossRelationKeepsTheStepsDirection) {
  // The step it replaces was rising, and of two tones equally far the upper one is taken.
  const std::vector<int> bass = bassWaveIn(
      {{5, false}, detail::Mode::Minor, 68, -1, 0, -1, detail::Mode::Major, /*offset=*/3});
  EXPECT_GT(bass.at(3), bass.at(2));
}

TEST(FigurationPaletteFigurationWave, ToneReplacingACrossRelationIsAMovingScaleTone) {
  // Over the held D flat the step gives way: not back onto the E it left, nor to the E flat that
  // C major lacks.
  const std::vector<int> bass = bassWaveIn({{0, false}, detail::Mode::Major, 61});
  EXPECT_NE(bass.at(1), bass.at(0));
  EXPECT_FALSE(soundsClass(bass, 3));
}

TEST(FigurationPaletteFigurationWave, ToneReplacingACrossRelationMayClashAsAChordTone) {
  // F is a semitone from the held E, but the chord's root; E flat would cross the E.
  const std::vector<int> bass = bassWaveIn({{5, true}, detail::Mode::Minor, 64});
  EXPECT_FALSE(soundsClass(bass, 3));
  EXPECT_EQ(bass.at(3) % 12, 5);
}

TEST(FigurationPaletteFigurationWave, CrossRelationIsJudgedOnTheToneAsRespelled) {
  // The passage is in D flat minor, which writes A as A flat: heard against the top voice's A.
  WaveScene scene{{0, false}, detail::Mode::Major, 69};
  scene.local_tonic = 1;
  scene.local_mode = detail::Mode::Minor;
  EXPECT_NE(bassWaveIn(scene).back() % 12, 9);
}

TEST(FigurationPaletteFigurationWave, ToneReplacingACrossRelationOpensNoWorsePerfectMotion) {
  // F rises to F sharp with the fifth eighth: the bass must not rise into a fifth under it.
  WaveScene scene{{0, true}, detail::Mode::Major, 65};
  scene.offset = 2;
  scene.top_after = 78;
  scene.change = 5;
  const std::vector<int> bass = bassWaveIn(scene);
  EXPECT_FALSE(bass.at(5) > bass.at(4) && (78 - bass.at(5)) % 12 == 7)
      << bass.at(4) << " to " << bass.at(5);
}

TEST(FigurationPaletteFigurationWave, BassDiveKeepsATritoneWhereTheFifthWouldClash) {
  // The fifth down to E would rub against the held E flat, where the tritone to F does not.
  const std::vector<int> bass = bassWaveIn({{7, false}, detail::Mode::Major, 68, 51, 1});
  EXPECT_EQ(diveOf(bass), 6);
}

TEST(FigurationPaletteFigurationWave, UpperVoiceDiveKeepsItsTritone) {
  // Only the lowest voice trades its tritone for a fourth or fifth.
  WaveScene scene{{7, false}, detail::Mode::Major, 68, -1, 1};
  scene.voice = 1;
  EXPECT_EQ(diveOf(bassWaveIn(scene)), 6);
}

// --- kArpeggio ----------------------------------------------------------------

TEST(FigurationPaletteArpeggio, AllNotesAreTriadTonesInsideBand) {
  const std::vector<CycleBar> plan = majorCyclePlan();
  constexpr int kBandLo = 60;
  constexpr int kBandHi = 79;
  for (int figure = 0; figure < 4; ++figure) {
    for (int npb : {1, 2, 4}) {
      std::vector<MaterialNote> notes;
      appendArpeggioCycle(notes, 0, plan, kBandLo, kBandHi, figure, npb, detail::Mode::Major);
      ASSERT_EQ(notes.size(), plan.size() * 3 * static_cast<std::size_t>(npb));
      for (const MaterialNote& note : notes) {
        const int bar = static_cast<int>(note.start_tick / kTicksPerBar34);
        const CycleBar& cb = plan[static_cast<std::size_t>(bar)];
        const detail::ChordSpec chord{cb.root_pc, cb.minor};
        EXPECT_TRUE(isTriadTone(note.pitch, chord))
            << "figure " << figure << " npb " << npb << " tick " << note.start_tick;
        EXPECT_GE(static_cast<int>(note.pitch), kBandLo);
        EXPECT_LE(static_cast<int>(note.pitch), kBandHi);
      }
    }
  }
}

TEST(FigurationPaletteArpeggio, FigureContoursAreDistinct) {
  const std::vector<CycleBar> plan = majorCyclePlan();
  std::vector<std::vector<std::uint8_t>> first_beats;
  for (int figure = 0; figure < 4; ++figure) {
    std::vector<MaterialNote> notes;
    appendArpeggioCycle(notes, 0, plan, 60, 79, figure, 4, detail::Mode::Major);
    std::vector<std::uint8_t> head(4);
    for (int i = 0; i < 4; ++i)
      head[static_cast<std::size_t>(i)] = notes[static_cast<std::size_t>(i)].pitch;
    for (const auto& seen : first_beats)
      EXPECT_NE(seen, head);
    first_beats.push_back(head);
  }
}

// --- kFiguraCorta ---------------------------------------------------------------

TEST(FigurationPaletteFiguraCorta, LongShortShortCellFillsEveryBeat) {
  const std::vector<CycleBar> plan = majorCyclePlan();
  std::vector<MaterialNote> notes;
  appendFiguraCortaCycle(notes, 0, plan, /*register_shift=*/0, /*anchor_rotation=*/0,
                         detail::Mode::Major);
  ASSERT_EQ(notes.size(), plan.size() * 3 * 3);
  constexpr Tick kEighth = kTicksPerBeat / 2;
  constexpr Tick kSixteenth = kTicksPerBeat / 4;
  for (std::size_t i = 0; i < notes.size(); i += 3) {
    EXPECT_EQ(notes[i].duration, kEighth);
    EXPECT_EQ(notes[i + 1].duration, kSixteenth);
    EXPECT_EQ(notes[i + 2].duration, kSixteenth);
    EXPECT_EQ(notes[i].start_tick % kTicksPerBeat, 0);
    EXPECT_EQ(notes[i + 1].start_tick, notes[i].start_tick + kEighth);
    EXPECT_EQ(notes[i + 2].start_tick, notes[i].start_tick + kEighth + kSixteenth);
  }
}

TEST(FigurationPaletteFiguraCorta, DottedCellFillsEveryBeat) {
  std::vector<MaterialNote> notes;
  const detail::ChordSpec chord{0, false};
  appendFiguraCortaBar(notes, /*bar=*/0, /*start=*/60, chord, detail::Mode::Major,
                       /*figure=*/0, /*dotted=*/true);

  ASSERT_EQ(notes.size(), 8u);
  constexpr Tick kSixteenth = kTicksPerBeat / 4;
  for (std::size_t i = 0; i < notes.size(); i += 2) {
    EXPECT_EQ(notes[i].duration, 3 * kSixteenth);
    EXPECT_EQ(notes[i + 1].duration, kSixteenth);
    EXPECT_EQ(notes[i].start_tick % kTicksPerBeat, 0u);
    EXPECT_EQ(notes[i + 1].start_tick, notes[i].start_tick + 3 * kSixteenth);
    EXPECT_EQ(notes[i + 1].start_tick + notes[i + 1].duration, notes[i].start_tick + kTicksPerBeat);
  }
}

// The beats state the anchors they are given, and the contour bar is the same line over its
// contour's own anchors.
TEST(FigurationPaletteFiguraCorta, CellsStateGivenAnchorsAndMatchTheContourBar) {
  const detail::ChordSpec chord{0, false};
  const std::array<int, 4> anchors = {60, 67, 72, 64};  // contour 3 over C4
  for (const bool dotted : {false, true}) {
    std::vector<MaterialNote> cells;
    appendFiguraCortaCells(cells, /*bar=*/2, anchors, chord, detail::Mode::Major, dotted);
    const std::size_t per_beat = dotted ? 2 : 3;
    ASSERT_EQ(cells.size(), 4 * per_beat);
    for (std::size_t beat = 0; beat < anchors.size(); ++beat) {
      EXPECT_EQ(cells[beat * per_beat].start_tick,
                2 * kTicksPerBar + static_cast<Tick>(beat) * kTicksPerBeat);
      EXPECT_EQ(static_cast<int>(cells[beat * per_beat].pitch), anchors[beat]);
    }
    std::vector<MaterialNote> contour_bar;
    appendFiguraCortaBar(contour_bar, /*bar=*/2, /*start=*/60, chord, detail::Mode::Major,
                         /*figure=*/3, dotted);
    ASSERT_EQ(cells.size(), contour_bar.size());
    for (std::size_t idx = 0; idx < cells.size(); ++idx) {
      EXPECT_EQ(cells[idx].start_tick, contour_bar[idx].start_tick);
      EXPECT_EQ(cells[idx].duration, contour_bar[idx].duration);
      EXPECT_EQ(cells[idx].pitch, contour_bar[idx].pitch) << "note " << idx;
    }
  }
}

TEST(AnchorFill, StatesGivenAnchorsAndMatchesTheAnchoredBar) {
  using Line = std::vector<std::array<int, 3>>;
  const BarChord chord{0, false};
  const std::array<int, 4> anchors = {60, 67, 72, 64};  // contour 3 over C4
  const auto into = [](Line& line) {
    return [&line](Tick start, Tick duration, int pitch) {
      line.push_back({static_cast<int>(start), static_cast<int>(duration), pitch});
    };
  };
  for (const int notes_per_beat : {1, 2, 4}) {
    for (const bool leap_fill : {false, true}) {
      Line filled;
      Line anchored;
      emitAnchorFill(/*bar=*/1, anchors, chord, detail::Mode::Major, notes_per_beat, into(filled),
                     /*alternate_fill=*/true, leap_fill);
      emitAnchoredBar(/*bar=*/1, /*start=*/60, chord, detail::Mode::Major, notes_per_beat,
                      into(anchored), /*figure=*/3, leap_fill);
      EXPECT_EQ(filled, anchored) << "notes_per_beat=" << notes_per_beat;
      ASSERT_EQ(filled.size(), static_cast<std::size_t>(4 * notes_per_beat));
      for (std::size_t beat = 0; beat < anchors.size(); ++beat)
        EXPECT_EQ(filled[beat * static_cast<std::size_t>(notes_per_beat)][2], anchors[beat]);
    }
  }
}

TEST(FigurationPaletteFiguraCorta, BeatOnsetsAreChordToneAnchorsAndCellsConjunct) {
  const std::vector<CycleBar> plan = majorCyclePlan();
  std::vector<MaterialNote> notes;
  appendFiguraCortaCycle(notes, 0, plan, 0, 1, detail::Mode::Major);
  for (std::size_t i = 0; i < notes.size(); ++i) {
    const MaterialNote& note = notes[i];
    if (note.start_tick % kTicksPerBeat == 0) {
      const int bar = static_cast<int>(note.start_tick / kTicksPerBar34);
      EXPECT_TRUE(
          isAnchorTone(note.pitch, plan[static_cast<std::size_t>(bar)], detail::Mode::Major))
          << "beat onset at tick " << note.start_tick;
    }
    if (i > 0 && notes[i].start_tick / kTicksPerBeat == notes[i - 1].start_tick / kTicksPerBeat) {
      // Cells stay within a third between consecutive notes: one diatonic step
      // for plain walks, two degrees across a turn or echappee bend (the bends
      // that keep a stalled walk from repeating a pitch).
      EXPECT_LE(std::abs(static_cast<int>(notes[i].pitch) - static_cast<int>(notes[i - 1].pitch)),
                4)
          << "intra-cell leap at tick " << notes[i].start_tick;
      EXPECT_NE(static_cast<int>(notes[i].pitch), static_cast<int>(notes[i - 1].pitch))
          << "intra-cell repeated pitch at tick " << notes[i].start_tick;
    }
  }
}

// --- kGesture --------------------------------------------------------------------

TEST(FigurationPaletteGesture, MordentOnsetThenDescendingRunThenRest) {
  const detail::ChordSpec chord{0, false};  // C major.
  constexpr int kBandLo = 48;
  constexpr int kBandHi = 84;
  std::vector<MaterialNote> dst;
  appendGestureBar(dst, /*bar=*/0, chord, detail::Mode::Major, kBandLo, kBandHi);
  ASSERT_GE(dst.size(), 3u);
  ASSERT_LE(dst.size(), 8u);
  // Mordent onset: upper diatonic neighbour, then the main (triad) tone.
  EXPECT_EQ(static_cast<int>(dst[0].pitch), detail::scaleUp(dst[1].pitch, 1, detail::Mode::Major));
  EXPECT_TRUE(isTriadTone(dst[1].pitch, chord));
  // Descending run after the mordent.
  for (std::size_t i = 2; i < dst.size(); ++i)
    EXPECT_LT(static_cast<int>(dst[i].pitch), static_cast<int>(dst[i - 1].pitch));
  // The rest of the bar is silent: emitted durations cover at most two beats.
  Tick covered = 0;
  for (const MaterialNote& note : dst) {
    covered += note.duration;
    EXPECT_GE(static_cast<int>(note.pitch), kBandLo);
    EXPECT_LE(static_cast<int>(note.pitch), kBandHi);
  }
  EXPECT_LE(covered, 2 * kTicksPerBeat);
  EXPECT_LE(dst.back().start_tick + dst.back().duration, static_cast<Tick>(2) * kTicksPerBeat);
}

TEST(FigurationPaletteGesture, RunStopsAtBandFloorInsteadOfRepeatingIt) {
  const detail::ChordSpec chord{0, false};
  // A floor right under the main tone leaves room for only a short run.
  std::vector<MaterialNote> dst;
  appendGestureBar(dst, 0, chord, detail::Mode::Major, /*band_lo=*/76, /*band_hi=*/84);
  for (std::size_t i = 1; i < dst.size(); ++i)
    EXPECT_NE(dst[i].pitch, dst[i - 1].pitch) << "repeated pitch at index " << i;
  for (const MaterialNote& note : dst)
    EXPECT_GE(static_cast<int>(note.pitch), 76);
}

// An octave drop lowers the whole gesture by exactly 12 per octave (the mordent
// and the descending run alike), preserving its shape one octave down.
TEST(FigurationPaletteGesture, OctaveDropLowersGestureByTwelve) {
  const detail::ChordSpec chord{0, false};  // C major.
  constexpr int kBandLo = 72;
  constexpr int kBandHi = 88;
  std::vector<MaterialNote> high;
  std::vector<MaterialNote> low;
  appendGestureBar(high, /*bar=*/0, chord, detail::Mode::Major, kBandLo, kBandHi,
                   /*octave_drop=*/0);
  appendGestureBar(low, /*bar=*/0, chord, detail::Mode::Major, kBandLo, kBandHi, /*octave_drop=*/1);
  ASSERT_EQ(high.size(), low.size());
  ASSERT_FALSE(high.empty());
  for (std::size_t i = 0; i < high.size(); ++i) {
    EXPECT_EQ(static_cast<int>(low[i].pitch), static_cast<int>(high[i].pitch) - 12)
        << "note " << i << " not an octave lower";
    EXPECT_EQ(low[i].start_tick, high[i].start_tick);
  }
}

// A drop that would sink the main-tone anchor below band_lo is pulled back to
// the lowest octave that still fits (here -24 clamps to -12).
TEST(FigurationPaletteGesture, OctaveDropClampsToLowestOctaveThatFits) {
  const detail::ChordSpec chord{0, false};
  constexpr int kBandLo = 72;
  constexpr int kBandHi = 88;
  std::vector<MaterialNote> drop_one;
  std::vector<MaterialNote> drop_two;
  appendGestureBar(drop_one, 0, chord, detail::Mode::Major, kBandLo, kBandHi, /*octave_drop=*/1);
  appendGestureBar(drop_two, 0, chord, detail::Mode::Major, kBandLo, kBandHi, /*octave_drop=*/2);
  ASSERT_EQ(drop_one.size(), drop_two.size());
  // The main-tone anchor (second note, after the mordent upper neighbour) stays
  // at or above band_lo, so the -24 request collapses onto the -12 gesture.
  for (std::size_t i = 0; i < drop_one.size(); ++i)
    EXPECT_EQ(drop_two[i].pitch, drop_one[i].pitch);
  EXPECT_GE(static_cast<int>(drop_two[1].pitch), kBandLo);
}

// --- kChordBlock -------------------------------------------------------------------

TEST(FigurationPaletteChordBlock, StackedTriadKeepsVoiceOrderForHalfAndWholeBlocks) {
  const detail::ChordSpec chord{0, false};
  for (Tick block_dur :
       {static_cast<Tick>(2) * kTicksPerBeat, static_cast<Tick>(4) * kTicksPerBeat}) {
    std::vector<std::vector<MaterialNote>> voices(3);
    appendChordBlockBar(voices, /*bar=*/0, chord, detail::Mode::Major, /*top_hi=*/76, block_dur);
    const std::size_t blocks = static_cast<std::size_t>(kTicksPerBar / block_dur);
    for (const auto& voice : voices)
      ASSERT_EQ(voice.size(), blocks);
    for (std::size_t blk = 0; blk < blocks; ++blk) {
      // Voice order: V0 > V1 > V2, all striking together with the block length.
      EXPECT_GT(voices[0][blk].pitch, voices[1][blk].pitch);
      EXPECT_GT(voices[1][blk].pitch, voices[2][blk].pitch);
      for (const auto& voice : voices) {
        EXPECT_TRUE(isTriadTone(voice[blk].pitch, chord));
        EXPECT_EQ(voice[blk].duration, block_dur);
        EXPECT_EQ(voice[blk].start_tick, static_cast<Tick>(blk) * block_dur);
      }
    }
    EXPECT_LE(static_cast<int>(voices[0][0].pitch), 76);
  }
}

// --- kPedalWalk --------------------------------------------------------------------

TEST(FigurationPalettePedalWalk, QuartersAlternateRootAndFifthInsideBand) {
  const detail::ChordSpec tonic{0, false};
  const detail::ChordSpec subdominant{5, false};
  constexpr int kBandLo = 28;
  constexpr int kBandHi = 50;
  std::vector<MaterialNote> dst;
  int prev_pitch = -1;
  appendPedalWalkBar(dst, 0, tonic, detail::Mode::Major, kBandLo, kBandHi, prev_pitch);
  appendPedalWalkBar(dst, 1, subdominant, detail::Mode::Major, kBandLo, kBandHi, prev_pitch);
  ASSERT_EQ(dst.size(), 8u);
  for (std::size_t i = 0; i < dst.size(); ++i) {
    const detail::ChordSpec& chord = (i < 4) ? tonic : subdominant;
    const int pc = dst[i].pitch % 12;
    const bool on_root = pc == chord.root_pc % 12;
    const bool on_fifth = pc == (chord.root_pc + 7) % 12;
    EXPECT_TRUE(on_root || on_fifth) << "pitch class " << pc << " at index " << i;
    EXPECT_EQ(dst[i].duration, kTicksPerBeat);
    EXPECT_GE(static_cast<int>(dst[i].pitch), kBandLo);
    EXPECT_LE(static_cast<int>(dst[i].pitch), kBandHi);
    if (i > 0) {
      EXPECT_LE(std::abs(static_cast<int>(dst[i].pitch) - static_cast<int>(dst[i - 1].pitch)), 12)
          << "walking leap at index " << i;
    }
  }
  EXPECT_EQ(prev_pitch, static_cast<int>(dst.back().pitch));
}

}  // namespace
}  // namespace bach::composer
