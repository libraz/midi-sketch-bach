#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <optional>
#include <utility>
#include <vector>

#include "composer/arc.h"
#include "composer/aria_bass_relief.h"
#include "composer/arrival_relief.h"
#include "composer/bar_material.h"
#include "composer/cadenced_progression.h"
#include "composer/character_profile.h"
#include "composer/delayed_resolution.h"
#include "composer/figuration.h"
#include "composer/figuration_palette.h"
#include "composer/form_builders.h"
#include "composer/material.h"
#include "composer/material_pair_guard.h"
#include "composer/minor_material.h"
#include "composer/motif_ops.h"
#include "composer/span.h"
#include "composer/texture_helpers.h"
#include "composer/voice_intent.h"
#include "core/basic_types.h"
#include "core/instrument_program.h"
#include "core/pitch_utils.h"
#include "core/seed_decision.h"

namespace bach::composer {

// ---------------------------------------------------------------------------
// The Goldberg-style immutable-bass variation set.
//
// Honours ResolvedRequest length / mode / character / arc. It reuses the proven
// GoldbergVariations (goldberg) note language -- an immutable tiled ground under
// rising-density scalar-wave variations -- but generalises the layout to any
// snapped bar count, derives the per-variation design from (seed, indices) only,
// and selects the ground from the mode.
// ---------------------------------------------------------------------------

// --- Goldberg variation framework ------------------------------------------

GoldbergVariationKind goldbergVariationKind(std::size_t variation_index) {
  // BWV988 scheme: every third variation is a canon (variations 3, 6, ..., 27),
  // at a rising imitation interval (unison, 2nd, 3rd, ... 9th). `variation_index`
  // is zero-based, so the 1-based variation number is variation_index + 1; a
  // canon is variation number v where v % 3 == 0. The final variation of the
  // full 30-variation set (v == 30) is NOT a canon: it is the densest figuration
  // peak (the BWV988 "Quodlibet" slot), so the canon rule is capped at v < 30.
  const std::size_t variation_number = variation_index + 1;
  if (variation_number == 30)
    return GoldbergVariationKind::Quodlibet;
  if (variation_number % 3 == 0 && variation_number < 30)
    return GoldbergVariationKind::Canon;
  return GoldbergVariationKind::Figuration;
}

namespace {

using detail::Mode;

// d''' (MIDI 86): the top of the harpsichord compass this music was written for.
constexpr int kKeyboardTop = 86;

// G2: the coda's dominant, struck on the final approach beat.
constexpr int kCodaBassDominant = 43;

// The bass the closing bars sound instead of the aria bass: the coda's dominant from
// the final approach beat, then its tonic through the final bar. `support` (the aria
// bass just before the approach) and `major_close` let a reader state the close the
// middle voice will sound there.
struct GoldbergCodaBass {
  bool present = false;
  Tick approach_tick = 0;
  int tonic = 0;
  int support = -1;
  bool major_close = false;
};

// The Goldberg ground tables live in kGoldbergGroundsMajor /
// kGoldbergGroundsMinor (seed-selected design variants, period 4 bars, all
// tones C2-region chord roots so the variation downbeat anchoring stays
// consonant and the ground tiles exactly).

// Goldberg figuration palette (design table): the pattern idiom each
// non-climax figuration variation block takes, rotated by (the bass contour
// phase + variation_index) so consecutive variations alternate idioms. The climax
// block and variation 30 are design values (the densest anchored scalar wave)
// and bypass the rotation; aria and canon blocks have their own layouts.
// No kArpeggio here: broken-chord blocks raise the melodic-interval cost (the
// dominant scorer feature) and the goldberg sits close to the model
// threshold, so its rotation keeps to the stepwise idioms.
constexpr PatternKind kGoldbergPalette[2] = {PatternKind::kScalarWave, PatternKind::kFiguraCorta};

// Per-bar chord for the ground cycle: the chord root IS the ground tone's
// pitch class, with the diatonic triad quality on that degree (in minor the V
// is the harmonic-minor major dominant), so the harmony stays consonant with
// the bass for every ground variant.
BarChord goldbergBarChord(std::uint8_t ground_pitch, Mode mode) {
  const std::uint8_t pc = static_cast<std::uint8_t>(ground_pitch % 12u);
  return {pc, detail::diatonicTriadMinor(pc, mode == Mode::Minor)};
}

// The eight eighth-note positions of one aria-bass bar. Each bar articulates
// its root, third and fifth and returns to the root on both structural accents,
// so the bass does not merely hold the bar's root: it states the bar chord
// within the bar. Any voice above that figures the same triad therefore meets
// it on a perfect interval off the downbeat as readily as on it, which is why
// this shape is stated once and read by everything that has to answer for it.
//
// The first half connects the root to its third and back through the scale
// degree between them, the way a continuo bass walks; the second half states
// the triad downwards from the fifth into the next bar's root. A bar built
// only from root, third and fifth moves by a third or a fifth at every one of
// its eight positions, which is what makes a chain of same-direction thirds the
// bass's whole vocabulary -- the melodic-interval cost the figuration above is
// already written to keep down. Positions one and three carry the fill: both
// are metrically weak, and both are approached and left by step, so the tone is
// a passing/neighbour tone rather than an accented dissonance.
//
// `fill_thirds` is settled once for the whole piece from the ground itself, so
// every reader of this shape sees the same bass.
constexpr Tick kAriaBassUnit = kTicksPerBeat / 2;
// The finest the aria bass ever moves: a return may dot or re-articulate its
// tones, which halves the eighth the skeleton is written on.
constexpr Tick kAriaBassFinestUnit = kTicksPerBeat / 4;

// The four tones a walking aria-bass bar is written with, low to high.
constexpr std::uint8_t kAriaBassRoot = 0;
constexpr std::uint8_t kAriaBassPassing = 1;  // the scale degree between root and third
constexpr std::uint8_t kAriaBassThird = 2;
constexpr std::uint8_t kAriaBassFifth = 3;

using AriaBassContour = std::array<std::uint8_t, 8>;

// The order the aria states its bar in, and the one every other order is
// measured against.
constexpr AriaBassContour kAriaBassReferenceOrder = {
    kAriaBassRoot, kAriaBassPassing, kAriaBassThird, kAriaBassPassing,
    kAriaBassRoot, kAriaBassFifth,   kAriaBassThird, kAriaBassRoot};

// A move between two different tones is a step when one of them is the passing
// tone and the other its neighbour, and a chord-tone leap otherwise. The
// passing tone has no other way in or out.
constexpr bool ariaBassMoveIsStep(std::uint8_t from, std::uint8_t to) {
  return (from == kAriaBassPassing || to == kAriaBassPassing) && (from + 1 == to || to + 1 == from);
}

constexpr bool ariaBassMoveIsAllowed(std::uint8_t from, std::uint8_t to) {
  if (from == to)
    return false;
  return ariaBassMoveIsStep(from, to) || (from != kAriaBassPassing && to != kAriaBassPassing);
}

constexpr int ariaBassLeapCount(const AriaBassContour& order) {
  int leaps = 0;
  for (std::size_t pos = 1; pos < order.size(); ++pos) {
    if (!ariaBassMoveIsStep(order[pos - 1], order[pos]))
      ++leaps;
  }
  return leaps;
}

struct AriaBassContourFamily {
  std::array<AriaBassContour, 16> members{};
  std::size_t count = 0;
};

// Every order of the bar's tones that keeps what the reference order promises:
// the ground tone on both structural accents and on the last eighth and nowhere
// else, so the seam into the next bar is the ground's own motion and the bar
// never circles its root; a chord tone on every even position, which is where
// the beats fall when the bar is stated in equal eighths; the passing tone only
// between its two neighbours; the whole triad stated; and no more leaps than
// the reference takes, since leaps are the melodic-interval cost the walking
// bass exists to keep down. The reference is member zero; the rest follow in
// enumeration order.
//
// Which positions sound on the beats is a property of the surface, not of the
// order: a surface that spreads the tones unequally brings other positions onto
// them. So a member is admissible on a surface only if, on every beat of that
// surface where the reference order sounds a chord tone, the member sounds one
// too. ariaBassContourSuitsSurface reads the beats off the surface's own layout
// and every choice of a member asks it.
constexpr AriaBassContourFamily ariaBassContourFamily() {
  AriaBassContourFamily family;
  family.members[0] = kAriaBassReferenceOrder;
  family.count = 1;
  const int leap_budget = ariaBassLeapCount(kAriaBassReferenceOrder);
  constexpr unsigned kToneCount = 4;
  constexpr unsigned kFreeSlots = 6;  // positions one to six; both ends are the ground
  unsigned orders = 1;
  for (unsigned slot = 0; slot < kFreeSlots; ++slot)
    orders *= kToneCount;
  for (unsigned code = 0; code < orders; ++code) {
    AriaBassContour order{};
    unsigned digits = code;
    for (std::size_t pos = 1; pos <= kFreeSlots; ++pos) {
      order[pos] = static_cast<std::uint8_t>(digits % kToneCount);
      digits /= kToneCount;
    }
    bool valid = true;
    bool has_third = false;
    bool has_fifth = false;
    for (std::size_t pos = 1; pos < order.size() && valid; ++pos) {
      const bool ground_position = pos == 4 || pos + 1 == order.size();
      valid = ariaBassMoveIsAllowed(order[pos - 1], order[pos]) &&
              (pos % 2 != 0 || order[pos] != kAriaBassPassing) &&
              ground_position == (order[pos] == kAriaBassRoot);
      has_third = has_third || order[pos] == kAriaBassThird;
      has_fifth = has_fifth || order[pos] == kAriaBassFifth;
    }
    if (!valid || !has_third || !has_fifth || ariaBassLeapCount(order) > leap_budget)
      continue;
    bool is_reference = true;
    for (std::size_t pos = 0; pos < order.size(); ++pos)
      is_reference = is_reference && order[pos] == kAriaBassReferenceOrder[pos];
    if (is_reference || family.count >= family.members.size())
      continue;
    family.members[family.count++] = order;
  }
  return family;
}

constexpr AriaBassContourFamily kAriaBassContours = ariaBassContourFamily();
constexpr std::size_t kAriaBassReferenceContour = 0;
static_assert(kAriaBassContours.count > 1, "the aria bass needs an order to depart to");

// `contour` indexes kAriaBassContours. A bar that cannot walk -- the plain triad
// statement below -- has one order only, whichever contour is asked for.
std::array<int, 8> goldbergAriaBassBar(int root, Mode mode, bool fill_thirds, std::size_t contour) {
  const BarChord chord = goldbergBarChord(static_cast<std::uint8_t>(root), mode);
  const int third = root + (chord.minor ? 3 : 4);
  const int fifth = root + 7;
  const std::array<int, 8> plain = {root, third, fifth, third, root, fifth, third, root};
  if (!fill_thirds)
    return plain;
  // The scale degree between root and third, read under the bar's own harmony:
  // over a minor-key dominant that is the raised sixth, which is the only tone
  // that reaches the major third by step instead of by an augmented second.
  const detail::ChordSpec spec{chord.root_pc, chord.minor};
  const int fill = detail::melodicScaleStep(root, /*direction=*/1, mode, &spec);
  // A ground tone whose third the scale cannot reach by a single step keeps the
  // plain triad statement rather than inventing a chromatic passing tone.
  if (fill <= root || fill >= third)
    return plain;
  const std::array<int, 4> tones = {root, fill, third, fifth};
  const AriaBassContour& order = kAriaBassContours.members[contour % kAriaBassContours.count];
  std::array<int, 8> bar{};
  for (std::size_t pos = 0; pos < bar.size(); ++pos)
    bar[pos] = tones[order[pos]];
  return bar;
}

// The surface one four-bar statement of the aria bass is laid out on.
//
// A variation set holds its harmonic skeleton still and varies only the surface,
// so a return states the same tones under the same bar chord and departs from
// the aria in how they are spread through the bar or how densely each is
// articulated, and in the order the bar walks them (kAriaBassContours). No
// departure moves a tone to another octave -- the bass already sits on the floor
// of the compass, and carrying it up an octave would put it through the canon
// follower, whose band is fixed by the imitation interval.
enum class AriaBassSurface {
  Plain,          // eight equal eighths: the statement every return answers to
  Dotted,         // rhythm: long-short inside each beat
  PulsedAccents,  // density: the beat-head tones re-articulated as sixteenths
  Gathering,      // rhythm: each half-bar accelerates into the next
};

// The departures the returns rotate through. The aria itself and its da capo
// state the bass plainly -- the aria returns as it began -- so no departure is
// ever the plain statement and a return can never meet the aria's own surface.
//
// Deliberately a short list, and reused rather than extended. A set whose bass
// wore a fresh surface on every cycle would not be varying anything: what the
// ear follows through a variation set is one bass recognised again under a
// treatment it has heard before, so the departures come back around.
constexpr std::array<AriaBassSurface, 3> kAriaBassDepartures = {
    {AriaBassSurface::Dotted, AriaBassSurface::PulsedAccents, AriaBassSurface::Gathering}};

AriaBassSurface goldbergAriaBassSurface(int block_index, bool is_aria_block) {
  if (is_aria_block || block_index <= 0)
    return AriaBassSurface::Plain;
  const std::size_t slot = static_cast<std::size_t>(block_index - 1) % kAriaBassDepartures.size();
  return kAriaBassDepartures[slot];
}

// How one four-bar statement of the aria bass is stated: the surface it is laid
// out on and the order its bars walk their tones in. Passed whole to everything
// that writes or reads the bass, so no reader can see a different line.
struct AriaBassTreatment {
  AriaBassSurface surface = AriaBassSurface::Plain;
  std::size_t contour = kAriaBassReferenceContour;
};

// Spread the eight tones of one bar over a surface, from `base`.
void layOutAriaBassBar(std::vector<MaterialNote>& out, Tick base, const std::array<int, 8>& phrase,
                       AriaBassSurface surface) {
  constexpr Tick kSixteenth = kAriaBassFinestUnit;
  constexpr Tick kDottedEighth = kAriaBassUnit + kSixteenth;
  switch (surface) {
    case AriaBassSurface::Dotted:
      for (std::size_t beat = 0; beat < 4; ++beat) {
        const Tick head = base + static_cast<Tick>(beat) * kTicksPerBeat;
        out.push_back(materialNote(head, kDottedEighth, phrase[beat * 2]));
        out.push_back(materialNote(head + kDottedEighth, kSixteenth, phrase[beat * 2 + 1]));
      }
      break;
    case AriaBassSurface::PulsedAccents:
      for (std::size_t beat = 0; beat < 4; ++beat) {
        const Tick head = base + static_cast<Tick>(beat) * kTicksPerBeat;
        out.push_back(materialNote(head, kSixteenth, phrase[beat * 2]));
        out.push_back(materialNote(head + kSixteenth, kSixteenth, phrase[beat * 2]));
        out.push_back(materialNote(head + kAriaBassUnit, kAriaBassUnit, phrase[beat * 2 + 1]));
      }
      break;
    case AriaBassSurface::Gathering:
      for (std::size_t half = 0; half < 2; ++half) {
        const Tick head = base + static_cast<Tick>(half) * kHalf;
        const std::size_t first = half * 4;
        out.push_back(materialNote(head, kTicksPerBeat, phrase[first]));
        out.push_back(materialNote(head + kTicksPerBeat, kAriaBassUnit, phrase[first + 1]));
        out.push_back(
            materialNote(head + kTicksPerBeat + kAriaBassUnit, kSixteenth, phrase[first + 2]));
        out.push_back(materialNote(head + kTicksPerBeat + kAriaBassUnit + kSixteenth, kSixteenth,
                                   phrase[first + 3]));
      }
      break;
    case AriaBassSurface::Plain:
    default:
      for (std::size_t pos = 0; pos < phrase.size(); ++pos) {
        out.push_back(materialNote(base + static_cast<Tick>(pos) * kAriaBassUnit, kAriaBassUnit,
                                   phrase[pos]));
      }
      break;
  }
}

// Whether a contour may be stated on a surface: its passing tone sounds on no
// beat the reference order keeps a chord tone on. The positions a surface puts
// on the beats are read off the surface's own layout, by laying out a bar whose
// tones are their position numbers, so a surface added later is answered for
// without being listed here. The reference suits every surface by definition.
bool ariaBassContourSuitsSurface(std::size_t contour, AriaBassSurface surface) {
  constexpr std::array<int, 8> kPositions = {0, 1, 2, 3, 4, 5, 6, 7};
  std::vector<MaterialNote> laid;
  laid.reserve(16);
  layOutAriaBassBar(laid, /*base=*/0, kPositions, surface);
  const AriaBassContour& order = kAriaBassContours.members[contour % kAriaBassContours.count];
  for (const MaterialNote& note : laid) {
    // A tone is on a beat when a beat falls anywhere inside it.
    const Tick next_beat = ((note.start_tick + kTicksPerBeat - 1) / kTicksPerBeat) * kTicksPerBeat;
    if (next_beat >= note.start_tick + note.duration)
      continue;
    const std::size_t pos = note.pitch;
    if (order[pos] == kAriaBassPassing && kAriaBassReferenceOrder[pos] != kAriaBassPassing)
      return false;
  }
  return true;
}

// Lay one aria-bass bar out as treated. Every contour opens on the ground tone,
// so the bar head is the same under any treatment.
void appendAriaBassBar(std::vector<MaterialNote>& out, int bar, int root, Mode mode,
                       bool fill_thirds, const AriaBassTreatment& treatment) {
  layOutAriaBassBar(out, barTick(bar),
                    goldbergAriaBassBar(root, mode, fill_thirds, treatment.contour),
                    treatment.surface);
}

// Diatonic transpose a pitch UP by `degrees` scale steps (degrees may be 0 =
// unison). Octave membership is preserved because scaleUp walks the scale.
int transposeUp(int pitch, int degrees, Mode mode, const detail::ChordSpec* chord = nullptr) {
  return degrees <= 0 ? pitch : detail::scaleUp(pitch, degrees, mode, chord);
}

// Append an aria bar (the m=2 two-half-notes SPECIAL layout from GoldbergVariations): a
// half note on the wave start, then a half note on the NEXT CHORD TONE up. Both
// half notes are chord tones of the bar's triad, so each sampled beat (the bar's
// two half-note onsets) is consonant against the ground tone below (itself a
// chord root). Used for the opening aria and (when N >= 24) the da-capo
// restatement.
void appendAriaBar(PassacagliaVariation& var, int bar, const BarChord& chord, Mode mode,
                   int register_base, int offset) {
  const detail::ChordSpec harmony{chord.root_pc, chord.minor};
  const int start = snapUpToChordTone(detail::scaleUp(register_base, offset, mode, &harmony),
                                      chord.root_pc, chord.minor);
  const Tick base = barTick(bar);
  var.notes.push_back(materialNote(base, kHalf, start));
  var.notes.push_back(
      materialNote(base + kHalf, kHalf, chordToneAbove(start, chord.root_pc, chord.minor)));
}

// Highest tone of `chord`'s triad at or under `ceiling`.
int triadToneAtOrBelow(int ceiling, const BarChord& chord) {
  const int third = chord.minor ? 3 : 4;
  const int triad_pc[3] = {chord.root_pc % 12, (chord.root_pc + third) % 12,
                           (chord.root_pc + 7) % 12};
  auto is_triad = [&](int midi) {
    const int pcl = ((midi % 12) + 12) % 12;
    return pcl == triad_pc[0] || pcl == triad_pc[1] || pcl == triad_pc[2];
  };
  int tone = ceiling;
  while (tone > 0 && !is_triad(tone))
    --tone;
  return tone;
}

// Snapped goldberg figuration start with the keyboard ceiling applied. The
// figure built on the start (the contour ladder, the figura corta cell) rises
// up to a ninth above it, so a start more than a ninth under the keyboard top
// would carry the line past the top of the compass. Walk such starts down to
// the highest chord tone at or under the cap -- the arc's climax register lift
// compresses against the instrument ceiling, exactly as the real keyboard
// writing does.
int goldbergFigurationStart(int register_base, int offset, const BarChord& chord, Mode mode,
                            int keyboard_top) {
  const detail::ChordSpec harmony{chord.root_pc, chord.minor};
  const int snapped = snapUpToChordTone(detail::scaleUp(register_base, offset, mode, &harmony),
                                        chord.root_pc, chord.minor);
  const int start_ceiling = keyboard_top - 9;
  return snapped > start_ceiling ? triadToneAtOrBelow(start_ceiling, chord) : snapped;
}

// A ninth over this start stays under every keyed keyboard top, so the step-down
// below never needs to reach it.
[[maybe_unused]] constexpr int kFigurationStartFloor = 60;

// Lay one figuration bar from `start`. Figure 0 is the one every bar falls back
// on, so while a laid tone rises past `keyboard_top` its start steps down one chord
// tone and the bar is laid again; any other figure is laid once for the gate to judge.
template <typename LayBar>
void layUnderKeyboardTop(std::vector<MaterialNote>& notes, int start, const BarChord& chord,
                         int keyboard_top, int figure, const LayBar& lay_bar) {
  std::vector<MaterialNote> laid;
  for (;;) {
    laid.clear();
    lay_bar(start, laid);
    if (figure != 0 ||
        std::all_of(laid.begin(), laid.end(), [keyboard_top](const MaterialNote& note) {
          return static_cast<int>(note.pitch) <= keyboard_top;
        }))
      break;
    start = triadToneAtOrBelow(start - 1, chord);
    assert(start >= kFigurationStartFloor);
  }
  notes.insert(notes.end(), laid.begin(), laid.end());
}

// Append a figuration variation bar: a downbeat-anchored scalar wave with
// `notes_per_beat` subdivision (1 = quarters, 2 = eighths, 4 = sixteenths).
// `figure` selects the anchor contour the wave is drawn over.
void appendVariationBar(PassacagliaVariation& var, int bar, const BarChord& chord, Mode mode,
                        int notes_per_beat, int register_base, int offset, int keyboard_top,
                        int figure = 0) {
  layUnderKeyboardTop(var.notes,
                      goldbergFigurationStart(register_base, offset, chord, mode, keyboard_top),
                      chord, keyboard_top, figure, [&](int start, std::vector<MaterialNote>& laid) {
                        emitAnchoredBar(
                            bar, start, chord, mode, notes_per_beat,
                            [&](Tick onset, Tick dur, int pitch) {
                              laid.push_back(materialNote(onset, dur, pitch));
                            },
                            figure);
                      });
}

// Canon register anchor. Narrow canons place the dux in this upper band and
// imitate below; canons at the fifth and wider place the dux one octave lower
// and imitate above, matching the rising-interval layout without crossing the
// physical V0/V1 register order.
constexpr int kCanonLeaderBase = 72;  // C5: aligned with the figuration band.

// The leader tones a canon bar may be built on: chord tones of that bar's
// ground chord, taken downwards from the ceiling of the leader band.
//
// The band is one octave deep, which is the shallowest depth that always holds
// all three tones of a triad -- a narrower one leaves bars with a single
// candidate, and a bar with no choice cannot answer for what it collides with.
// Depth is what the band is for; the register order it used to guarantee by
// being narrow is now read off the assembled block instead, where it is a
// measured fact rather than a bound taken on trust.
//
// Always three per bar. Where the band holds fewer the last is repeated, so a
// choice over this set is always defined and never has to test for emptiness.
std::array<std::array<int, 3>, 4> canonLeaderCandidates(int pitch_ceiling, Mode mode,
                                                        const std::array<std::uint8_t, 4>& ground) {
  const int pitch_floor = pitch_ceiling - 11;
  std::array<std::array<int, 3>, 4> tones{};
  for (int bar = 0; bar < 4; ++bar) {
    const BarChord chord = goldbergBarChord(ground[static_cast<std::size_t>(bar)], mode);
    const int third = chord.minor ? 3 : 4;
    const std::array<int, 3> chord_pcs = {static_cast<int>(chord.root_pc),
                                          (static_cast<int>(chord.root_pc) + third) % 12,
                                          (static_cast<int>(chord.root_pc) + 7) % 12};
    int count = 0;
    for (int pitch = pitch_ceiling; pitch >= pitch_floor && count < 3; --pitch) {
      const int pc = pitch % 12;
      if (pc == chord_pcs[0] || pc == chord_pcs[1] || pc == chord_pcs[2])
        tones[static_cast<std::size_t>(bar)][static_cast<std::size_t>(count++)] = pitch;
    }
    // An octave-deep band cannot miss a chord tone, but fail closed to the
    // snapped one rather than to silence if a future ground table ever does.
    if (count == 0) {
      int fallback = snapUpToChordTone(pitch_floor, chord.root_pc, chord.minor);
      while (fallback > pitch_ceiling)
        fallback -= 12;
      tones[static_cast<std::size_t>(bar)][0] = fallback;
      count = 1;
    }
    while (count < 3) {
      tones[static_cast<std::size_t>(bar)][static_cast<std::size_t>(count)] =
          tones[static_cast<std::size_t>(bar)][static_cast<std::size_t>(count - 1)];
      ++count;
    }
  }
  return tones;
}

// The dux cell: a six-note soggetto with an eighth-eighth-quarter rhythm in each
// half-bar, its chord-tone beat onsets connected by contrary neighbours.
std::vector<MaterialNote> canonSoggetto(int tone, bool rising, Mode mode) {
  const int first_neighbour =
      rising ? detail::scaleUp(tone, 1, mode) : detail::scaleDown(tone, 1, mode);
  const int second_neighbour =
      rising ? detail::scaleDown(tone, 1, mode) : detail::scaleUp(tone, 1, mode);
  std::vector<MaterialNote> soggetto;
  soggetto.reserve(6);
  soggetto.push_back(materialNote(0, kEighth, tone));
  soggetto.push_back(materialNote(kEighth, kEighth, first_neighbour));
  soggetto.push_back(materialNote(kTicksPerBeat, kTicksPerBeat, tone));
  soggetto.push_back(materialNote(kHalf, kEighth, tone));
  soggetto.push_back(materialNote(kHalf + kEighth, kEighth, second_neighbour));
  soggetto.push_back(materialNote(kHalf + kTicksPerBeat, kTicksPerBeat, tone));
  return soggetto;
}

// The two lines of one canon block, before either is assigned to a voice.
struct CanonLines {
  std::vector<MaterialNote> dux;
  std::vector<MaterialNote> comes;
};

// Lay out a canon block from a leader-tone assignment. The dux states the
// soggetto once per bar, re-anchored to the same source cell; the comes is its
// diatonic transposition by the imitation interval, delayed one bar and
// truncated at the block end.
// The soggetto's neighbours alternate direction bar by bar, which is the shape
// the cell is designed to have. `rising` carries that default in and lets a
// caller depart from it where the default is what a fault is made of.
constexpr std::array<bool, 4> kCanonSoggettoParity = {{true, false, true, false}};

// One follower tone: the leader moved by `imitation_degrees` letters of the
// scale and `octave_shift` semitones, its inflection read under the harmony of
// the bar it sounds in -- the comes enters a bar late, over the next chord, so
// in minor a leader tone spelled for one chord is re-spelled for the other
// (the leading tone over the dominant, the subtonic elsewhere).
int canonFollowerPitch(int leader_pitch, int imitation_degrees, int octave_shift,
                       const BarChord& chord, Mode mode) {
  const detail::ChordSpec harmony{chord.root_pc, chord.minor};
  const int transposed =
      transposeUp(leader_pitch, imitation_degrees, mode, &harmony) + octave_shift;
  return detail::respellInScale(transposed, 0, mode, detail::chordPcMaskInKey(harmony, 0, mode));
}

CanonLines layOutCanon(const std::array<int, 4>& designed, int block_start_bar,
                       int source_register_shift, int imitation_degrees, int comes_octave_shift,
                       Mode mode, const std::array<bool, 4>& rising,
                       const std::array<std::uint8_t, 4>& ground) {
  CanonLines lines;
  lines.dux.reserve(24);
  for (int local = 0; local < 4; ++local) {
    const int bar = block_start_bar + local;
    const int tone = designed[static_cast<std::size_t>(bar % 4)] + source_register_shift;
    const auto source = canonSoggetto(tone, rising[static_cast<std::size_t>(local)], mode);
    auto anchored = motif_ops::reanchorMelody(source, barTick(bar));
    lines.dux.insert(lines.dux.end(), anchored.begin(), anchored.end());
  }
  lines.comes.reserve(18);
  const Tick block_end = barTick(block_start_bar + 4);
  for (const auto& note : lines.dux) {
    const Tick delayed = note.start_tick + kTicksPerBar;
    if (delayed >= block_end)
      continue;
    MaterialNote copy = note;
    copy.start_tick = delayed;
    const int follower_bar = static_cast<int>(delayed / kTicksPerBar);
    copy.pitch = static_cast<std::uint8_t>(canonFollowerPitch(
        static_cast<int>(note.pitch), imitation_degrees, comes_octave_shift,
        goldbergBarChord(ground[static_cast<std::size_t>(follower_bar % 4)], mode), mode));
    lines.comes.push_back(copy);
  }
  return lines;
}

// Read a laid-out four-bar block against the aria bass it will sound over.
//
// The aria bass returns its four-bar harmonic cycle over exactly the block the
// caller names, on the surface the caller names, and it is immutable by
// contract, so the lowest of the three voices is exact here. The upper line is
// exact only for a caller that is settling it: the imitative blocks are, since
// the relief pass deliberately skips them -- a canon pair cannot be re-aimed one
// end at a time without dissolving the imitation -- but a free variation's line
// is re-aimed after its middle voice has been chosen, so for THAT caller this
// reads the figuration as it stood, not as it ships. Re-choosing the middle
// voice afterwards only moves the staleness, because the relief that moved the
// figuration read the middle voice out of the registry in turn; the two are
// settled against each other in one direction by construction.
//
// Read at the grain an external reading pairs the voices at: every onset of any
// voice, against whatever the others are sounding then.
//
// Reported worst first, so the array compares as a preference order: a crossing
// or a unison breaks the register order the form is built on, a true parallel is
// the fault the ear names, then the three weaker perfect approaches each in
// their own column, then the dissonant simultaneities. A caller with its own
// terms to weigh interleaves them.
//
// `entry` is what each voice sounds just before the block (-1 = silent), so the
// block's first onset is read as the arrival it is. `coda` is the bass that takes
// over from the aria bass in the closing bars, read where it sounds.
std::array<int, 8> goldbergBlockFaults(const std::vector<MaterialNote>& upper,
                                       const std::vector<MaterialNote>& inner, int block_start_bar,
                                       const std::array<std::uint8_t, 4>& ground, Mode mode,
                                       bool fill_thirds, const AriaBassTreatment& bass_treatment,
                                       const std::array<int, 3>& entry = {-1, -1, -1},
                                       const GoldbergCodaBass& coda = {}) {
  std::vector<MaterialNote> bass;
  bass.reserve(64);
  for (int local = 0; local < 4; ++local) {
    const int bar = block_start_bar + local;
    appendAriaBassBar(bass, bar, ground[static_cast<std::size_t>(bar % 4)], mode, fill_thirds,
                      bass_treatment);
  }
  if (coda.present && coda.approach_tick < barTick(block_start_bar + 4)) {
    bass.erase(std::remove_if(
                   bass.begin(), bass.end(),
                   [&](const MaterialNote& note) { return note.start_tick >= coda.approach_tick; }),
               bass.end());
    for (MaterialNote& note : bass)
      note.duration = std::min(note.duration, coda.approach_tick - note.start_tick);
    bass.push_back(materialNote(coda.approach_tick, kTicksPerBeat, kCodaBassDominant));
    bass.push_back(materialNote(coda.approach_tick + kTicksPerBeat, kTicksPerBar, coda.tonic));
  }
  // Register order, highest first, matching the physical voice indices.
  const std::vector<MaterialNote>* voices[3] = {&upper, &inner, &bass};

  std::vector<Tick> onsets;
  for (const std::vector<MaterialNote>* voice : voices) {
    for (const MaterialNote& note : *voice)
      onsets.push_back(note.start_tick);
  }
  std::sort(onsets.begin(), onsets.end());
  onsets.erase(std::unique(onsets.begin(), onsets.end()), onsets.end());

  std::array<int, 8> score{};
  std::array<int, 3> prev = entry;
  for (const Tick tick : onsets) {
    std::array<int, 3> curr = {-1, -1, -1};
    for (std::size_t idx = 0; idx < 3; ++idx) {
      for (const MaterialNote& note : *voices[idx]) {
        if (note.start_tick <= tick && tick < note.start_tick + note.duration) {
          curr[idx] = static_cast<int>(note.pitch);
          break;
        }
      }
    }
    for (std::size_t above = 0; above < 3; ++above) {
      for (std::size_t below = above + 1; below < 3; ++below) {
        if (curr[above] < 0 || curr[below] < 0)
          continue;
        // A crossing and a meeting are counted apart, and the two kinds of
        // meeting apart from each other. Only the crossing is a rule: the
        // validator reads the register order off the notes and fails a piece
        // that inverts it. A unison is not -- it costs a pair its audible
        // independence for one onset -- but it is not one thing either. Touching
        // the immutable ground removes the independence of the voice the whole
        // form is built over; the two upper voices touching is what a canon pair
        // does when its lines cross paths. Pooled with the crossing, either
        // blemish inherits a rule's weight and the design ships a true parallel
        // octave rather than allow it: the cardinal prohibition paid for a
        // matter of taste.
        if (curr[above] < curr[below])
          ++score[0];
        else if (curr[above] == curr[below])
          ++(below == 2 ? score[2] : score[3]);
        // Read with the upper-voice table even where the lower line is the aria
        // bass, so a fourth above the ground counts as clean. Reading that pair
        // against the bass instead is correct in isolation and measurably worse
        // here: the middle voice draws from three chord tones a bar, and closing
        // the fourth leaves it choosing between a doubled leading tone and an
        // octave with the bass. The narrower table needs a wider band to spend.
        if (!isConsonantPair(curr[above], curr[below]))
          ++score[7];
        if (prev[above] < 0 || prev[below] < 0)
          continue;
        // The three weaker perfect approaches are counted apart rather than
        // pooled, in the order the tree ranks them: a hidden perfect is the same
        // fault class as a true parallel, an anti-parallel below it, a battuta
        // weakest of all. Pooled, a candidate that trades a battuta for a hidden
        // reads as no change, and the design takes whichever the enumeration
        // reached first.
        if (isStrictParallelPerfect(prev[above], curr[above], prev[below], curr[below]))
          ++score[1];
        else if (formsPerfectParallel(prev[above], curr[above], prev[below], curr[below]))
          ++score[4];
        else if (formsAntiParallelPerfect(prev[above], curr[above], prev[below], curr[below]))
          ++score[5];
        else if (formsBattuta(prev[above], curr[above], prev[below], curr[below]))
          ++score[6];
      }
    }
    prev = curr;
  }
  return score;
}

// The melodic steps of a line, entry tone included, that the key spells as an
// augmented second or fifth or a diminished third or seventh, and apart from
// them its diminished fourths.
struct AwkwardLeaps {
  int spelled = 0;
  int diminished_fourths = 0;
};
AwkwardLeaps countAwkwardLeaps(const std::vector<MaterialNote>& line, int entry_pitch, Mode mode) {
  AwkwardLeaps out;
  int prev = entry_pitch;
  for (const MaterialNote& note : line) {
    const int pitch = static_cast<int>(note.pitch);
    if (prev >= 0 && prev != pitch) {
      const detail::SpelledInterval step = detail::spelledInterval(prev, pitch, 0, mode);
      const bool aug = step.quality == detail::SpelledQuality::Augmented;
      const bool dim = step.quality == detail::SpelledQuality::Diminished;
      if ((aug && (step.number == 2 || step.number == 5)) ||
          (dim && (step.number == 3 || step.number == 7)))
        ++out.spelled;
      else if (dim && step.number == 4)
        ++out.diminished_fourths;
    }
    prev = pitch;
  }
  return out;
}

// The tones and the cell shape a canon block is assembled from.
struct CanonDesign {
  std::array<int, 4> assignment{};
  std::array<bool, 4> rising = kCanonSoggettoParity;
  // Whether the assembly kept is free of both a crossing and a true parallel.
  // A block is built from the best assembly whether or not one was reachable,
  // so this is what a caller asking "is this bass writable at all" reads.
  bool clean = false;
};

// Choose the leader tones for a canon block, and where they cannot answer on
// their own, the direction of the soggetto's neighbours as well.
//
// Exhaustive over the candidate set rather than a left-to-right walk. A bar's
// tone answers for two bars at once -- it is the dux in its own bar and the
// comes in the next -- so a per-bar cost cannot be settled before the neighbour
// it will be echoed against is known. Three tones in each of four bars is a
// small enough set to read every assembly of it exactly.
//
// The tones alone answer for every block but the widest canons, where the comes
// is pinned under the top of the keyboard and the dux above the arpeggiating
// bass and the band holds one representative of each chord tone -- no slack
// anywhere in it. Only there is the cell's own alternating shape opened as well,
// and only after the tones are proved unable to clear a crossing and a true
// parallel together. The alternation is a design value, so a departure from it
// is scored and minimised: a block that never needed one keeps it exactly.
std::optional<CanonDesign> designCanonBlockUnder(
    int pitch_ceiling, Mode mode, const std::array<std::uint8_t, 4>& ground,
    int source_register_shift, int imitation_degrees, int comes_octave_shift, bool imitate_above,
    bool fill_thirds, const AriaBassTreatment& bass_treatment, int keyboard_top) {
  const std::array<std::array<int, 3>, 4> candidates =
      canonLeaderCandidates(pitch_ceiling, mode, ground);
  CanonDesign chosen;
  std::array<int, 11> best{};
  bool have_best = false;
  bool clean = false;
  // Pass 0 holds the cell's designed alternation; pass 1 opens it. The second
  // pass runs only when the first cannot come back clean.
  for (int pass = 0; pass < 2 && !clean; ++pass) {
    const std::size_t shapes = pass == 0 ? 1u : 16u;
    std::array<std::size_t, 4> pick{};
    for (pick[0] = 0; pick[0] < 3; ++pick[0]) {
      for (pick[1] = 0; pick[1] < 3; ++pick[1]) {
        for (pick[2] = 0; pick[2] < 3; ++pick[2]) {
          for (pick[3] = 0; pick[3] < 3; ++pick[3]) {
            std::array<int, 4> assignment{};
            for (std::size_t bar = 0; bar < 4; ++bar)
              assignment[bar] = candidates[bar][pick[bar]];
            for (std::size_t shape = 0; shape < shapes; ++shape) {
              std::array<bool, 4> rising = kCanonSoggettoParity;
              int shape_deviation = 0;
              if (pass == 1) {
                for (std::size_t bar = 0; bar < 4; ++bar) {
                  rising[bar] = ((shape >> bar) & 1u) != 0u;
                  if (rising[bar] != kCanonSoggettoParity[bar])
                    ++shape_deviation;
                }
              }
              const CanonLines lines =
                  layOutCanon(assignment, /*block_start_bar=*/0, source_register_shift,
                              imitation_degrees, comes_octave_shift, mode, rising, ground);
              // Only an assembly whose upper line stays on the keyboard is scored.
              const std::vector<MaterialNote>& upper = imitate_above ? lines.comes : lines.dux;
              if (std::any_of(upper.begin(), upper.end(), [keyboard_top](const MaterialNote& note) {
                    return static_cast<int>(note.pitch) > keyboard_top;
                  }))
                continue;
              const std::array<int, 8> faults = goldbergBlockFaults(
                  imitate_above ? lines.comes : lines.dux, imitate_above ? lines.dux : lines.comes,
                  /*block_start_bar=*/0, ground, mode, fill_thirds, bass_treatment);
              // The leader's own bar-to-bar steps, which the comes inherits
              // exactly: a tritone or a seventh between adjacent bars is
              // unsingable however well it behaves against the other voices, so
              // it is weighed above the faults that only the combination
              // produces, and total travel breaks ties last so the contour walks
              // rather than leaps.
              int unsingable = 0;
              int travel = 0;
              for (std::size_t bar = 1; bar < 4; ++bar) {
                const int step = std::abs(assignment[bar] - assignment[bar - 1]);
                if (step == interval::kTritone || step >= interval::kMinor7th)
                  ++unsingable;
                travel += step;
              }
              // A crossing is a rule and comes first, a true parallel is the
              // cardinal prohibition and comes next, and the leader's
              // singability follows because the comes inherits every step of it.
              // Only then a voice touching the ground, the upper pair touching
              // each other, the weaker perfect approaches in their own descending
              // order, the dissonance, the departure from the cell's designed
              // shape and the distance travelled: preferences in descending
              // weight, and none of them worth a parallel.
              const std::array<int, 11> score = {faults[0], faults[1],       unsingable, faults[2],
                                                 faults[3], faults[4],       faults[5],  faults[6],
                                                 faults[7], shape_deviation, travel};
              if (!have_best || score < best) {
                best = score;
                chosen.assignment = assignment;
                chosen.rising = rising;
                have_best = true;
              }
              clean = clean || (faults[0] == 0 && faults[1] == 0);
            }
          }
        }
      }
    }
  }
  if (!have_best)
    return std::nullopt;
  // A clean assembly, where one exists, is always the one kept: the crossing
  // and the true parallel are the first two terms of the score.
  chosen.clean = clean;
  return chosen;
}

// designCanonBlockUnder at the leader's ceiling, stepped down a semitone at a time
// while no assembly keeps the upper line on the keyboard.
CanonDesign designCanonBlock(int pitch_ceiling, Mode mode,
                             const std::array<std::uint8_t, 4>& ground, int source_register_shift,
                             int imitation_degrees, int comes_octave_shift, bool imitate_above,
                             bool fill_thirds, const AriaBassTreatment& bass_treatment,
                             int keyboard_top) {
  for (int ceiling = pitch_ceiling;; --ceiling) {
    assert(ceiling >= pitch_ceiling - 12);
    const std::optional<CanonDesign> design = designCanonBlockUnder(
        ceiling, mode, ground, source_register_shift, imitation_degrees, comes_octave_shift,
        imitate_above, fill_thirds, bass_treatment, keyboard_top);
    if (design)
      return *design;
  }
}

// Everything about a canon block that follows from its imitation interval
// alone. Derived in one place so the probe that asks whether a ground can be
// written in canon at all and the builder that writes it read the same layout.
//
// Unison through fourth canons imitate below: physical V0 is the dux and V1 the
// comes. Fifth and wider canons imitate above: physical V1 is the lower dux and
// V0 the comes. This preserves the validator's V0 > V1 register convention
// while making the wide canon's musical direction genuinely upward.
struct CanonLayout {
  bool imitate_above = false;
  int source_register_shift = 0;
  // Octaves the comes sits from the dux on top of the imitation interval.
  int comes_octave_shift = 0;
  int design_ceiling = 0;
};

CanonLayout canonLayout(int imitation_degrees) {
  CanonLayout layout;
  layout.imitate_above = imitation_degrees >= 4;
  layout.source_register_shift = layout.imitate_above ? -12 : 12;
  layout.comes_octave_shift = layout.imitate_above ? 12 : -24;
  layout.design_ceiling = imitation_degrees >= 8 ? 70 : kCanonLeaderBase;
  return layout;
}

// The imitation intervals the form can reach: canon number c = variation
// number / 3 runs 1..9 across the full BWV988 set, and the interval is c - 1
// diatonic degrees above the unison.
constexpr int kCanonImitationDegreeCount = 9;

// The block a canon at `imitation_degrees` occupies: canon number c is
// imitation_degrees + 1, it is variation number 3c, and the block index equals
// the variation number. Read here so the probe below and the builder ask for the
// same bass surface.
int canonBlockIndex(int imitation_degrees) {
  return 3 * (imitation_degrees + 1);
}

// Whether the walking aria bass leaves every canon interval writable. The
// filled bass moves by step where the plain triad statement leapt, which gives
// a canon's two voices one more chance to meet a perfect interval in parallel;
// a ground that leaves some imitation interval with no assignment clearing both
// a crossing and a true parallel takes the plain bass instead. The answer
// follows from the ground alone, so it is settled once and the bass and every
// reader of it agree for the whole piece.
//
// Asked of the reference order, which is the one a canon block falls back to.
bool ariaBassFillAdmitsEveryCanon(Mode mode, const std::array<std::uint8_t, 4>& ground,
                                  int keyboard_top) {
  for (int imitation_degrees = 0; imitation_degrees < kCanonImitationDegreeCount;
       ++imitation_degrees) {
    const CanonLayout layout = canonLayout(imitation_degrees);
    const CanonDesign probe = designCanonBlock(
        layout.design_ceiling, mode, ground, layout.source_register_shift, imitation_degrees,
        layout.comes_octave_shift, layout.imitate_above, /*fill_thirds=*/true,
        {goldbergAriaBassSurface(canonBlockIndex(imitation_degrees), /*is_aria_block=*/false),
         kAriaBassReferenceContour},
        keyboard_top);
    if (!probe.clean)
      return false;
  }
  return true;
}

// The order a canon block's bass walks its bars in: the first member of the
// family, taken in rotation from `first_contour`, under which the canon can
// still be written clear of a crossing and a true parallel, among those the
// block's surface can state. The reference order is in the rotation and
// ariaBassFillAdmitsEveryCanon has already answered for it, so a walking bass
// always finds one; a plain bass has a single order.
std::size_t admitCanonBassContour(int imitation_degrees, Mode mode,
                                  const std::array<std::uint8_t, 4>& ground, bool fill_thirds,
                                  AriaBassSurface surface, std::size_t first_contour,
                                  int keyboard_top) {
  if (!fill_thirds)
    return kAriaBassReferenceContour;
  const CanonLayout layout = canonLayout(imitation_degrees);
  for (std::size_t turn = 0; turn < kAriaBassContours.count; ++turn) {
    const std::size_t contour = (first_contour + turn) % kAriaBassContours.count;
    if (contour == kAriaBassReferenceContour)
      break;
    if (!ariaBassContourSuitsSurface(contour, surface))
      continue;
    const CanonDesign probe =
        designCanonBlock(layout.design_ceiling, mode, ground, layout.source_register_shift,
                         imitation_degrees, layout.comes_octave_shift, layout.imitate_above,
                         fill_thirds, {surface, contour}, keyboard_top);
    if (probe.clean)
      return contour;
  }
  return kAriaBassReferenceContour;
}

// Build one canonic variation block (a 4-bar window).
void buildCanonBlock(PassacagliaVariation& principal, std::vector<MaterialNote>& inner_notes,
                     int block_start_bar, int imitation_degrees, Mode mode,
                     const std::array<std::uint8_t, 4>& ground, bool fill_thirds,
                     const AriaBassTreatment& bass_treatment, int keyboard_top) {
  const CanonLayout layout = canonLayout(imitation_degrees);
  const bool imitate_above = layout.imitate_above;
  const int source_register_shift = layout.source_register_shift;
  const CanonDesign designed = designCanonBlock(
      layout.design_ceiling, mode, ground, source_register_shift, imitation_degrees,
      layout.comes_octave_shift, imitate_above, fill_thirds, bass_treatment, keyboard_top);
  const CanonLines lines =
      layOutCanon(designed.assignment, block_start_bar, source_register_shift, imitation_degrees,
                  layout.comes_octave_shift, mode, designed.rising, ground);

  if (imitate_above) {
    principal.notes.insert(principal.notes.end(), lines.comes.begin(), lines.comes.end());
    inner_notes.insert(inner_notes.end(), lines.dux.begin(), lines.dux.end());
  } else {
    principal.notes.insert(principal.notes.end(), lines.dux.begin(), lines.dux.end());
    inner_notes.insert(inner_notes.end(), lines.comes.begin(), lines.comes.end());
  }
}

// --- The middle voice through the free variations ---------------------------

// The band the middle voice is written in. Its ceiling sits clear of the
// figuration's C5 anchor; the band is one octave deep below that, so it always
// holds all three tones of a triad and the line never has to leave it.
//
// A block whose figuration descends into the band cannot also be filled there:
// the ceiling follows the figuration down until the band would reach the aria
// bass's own ceiling (the fifth above its highest ground tone), and a block that
// would push it further keeps its two voices. The space the middle voice exists
// to fill is already occupied there.
constexpr int kInnerBandCeiling = 67;     // G4.
constexpr int kInnerBandMinCeiling = 64;  // Lowest ceiling clearing the bass.

// Fold a pitch class into the inner band, which is the octave ending on
// `ceiling`.
int goldbergInnerBandTone(int pitch_class, int ceiling) {
  int pitch = 60 + ((pitch_class - 60) % 12 + 12) % 12;
  while (pitch > ceiling)
    pitch -= 12;
  return pitch;
}

// The band ceiling a block admits, or -1 when the block keeps two voices
// because its figuration has come down into the middle register itself.
int goldbergInnerBandCeilingFor(const std::vector<MaterialNote>& upper) {
  int lowest = kInnerBandCeiling + 1;
  for (const MaterialNote& note : upper)
    lowest = std::min(lowest, static_cast<int>(note.pitch));
  const int ceiling = std::min(kInnerBandCeiling, lowest - 1);
  return ceiling >= kInnerBandMinCeiling ? ceiling : -1;
}

// The three tones each bar of the ground cycle offers the middle voice: the
// chord tones of that bar's triad, one representative of each inside the band.
std::array<std::array<int, 3>, 4> innerBandCandidates(int ceiling, Mode mode,
                                                      const std::array<std::uint8_t, 4>& ground) {
  std::array<std::array<int, 3>, 4> tones{};
  for (std::size_t local = 0; local < 4; ++local) {
    const BarChord chord = goldbergBarChord(ground[local], mode);
    const int third = chord.minor ? 3 : 4;
    tones[local] = {goldbergInnerBandTone(chord.root_pc, ceiling),
                    goldbergInnerBandTone(chord.root_pc + third, ceiling),
                    goldbergInnerBandTone(chord.root_pc + 7, ceiling)};
  }
  return tones;
}

// How one bar of the middle voice is laid out.
//
// Every surface fills its bar completely and none of them moves faster than the
// half note. A middle voice taking the figuration's pace would be a second
// figuration; one that never re-articulated would be a pedal. What is varied
// between them is how the held harmony is struck, which is the same thing the
// aria bass varies underneath.
enum class InnerSurface {
  Held,         // One whole note: the bar's harmony taken as a single tone.
  Pulsed,       // The same tone struck again at the half bar.
  Approaching,  // Held to the last beat, then out to meet the next bar.
};

// Rotated over the blocks that carry a middle voice rather than over the block
// index, so two consecutive filled blocks never state the harmony the same way
// however many two-voice blocks separate them.
constexpr std::array<InnerSurface, 3> kInnerSurfaces = {
    {InnerSurface::Held, InnerSurface::Pulsed, InnerSurface::Approaching}};

void appendInnerBar(std::vector<MaterialNote>& out, int bar, int tone, int exit_tone,
                    InnerSurface surface) {
  const Tick base = barTick(bar);
  switch (surface) {
    case InnerSurface::Pulsed:
      out.push_back(materialNote(base, kHalf, tone));
      out.push_back(materialNote(base + kHalf, kHalf, tone));
      break;
    case InnerSurface::Approaching:
      out.push_back(materialNote(base, kTicksPerBar - kTicksPerBeat, tone));
      out.push_back(materialNote(base + kTicksPerBar - kTicksPerBeat, kTicksPerBeat, exit_tone));
      break;
    case InnerSurface::Held:
    default:
      out.push_back(materialNote(base, kTicksPerBar, tone));
      break;
  }
}

// The tone the bar leaves on: another chord tone of the same bar -- so the exit
// is as consonant with the bass as the tone it left -- chosen as the closest one
// to where the next bar begins.
int innerExitTone(const std::array<int, 3>& candidates, int tone, int target) {
  int exit_tone = tone;
  int best = -1;
  for (const int candidate : candidates) {
    if (candidate == tone)
      continue;
    const int distance = std::abs(candidate - target);
    if (best < 0 || distance < best) {
      best = distance;
      exit_tone = candidate;
    }
  }
  return exit_tone;
}

bool closeGoldbergOnCoda(std::vector<MaterialNote>& variation, std::vector<MaterialNote>& inner,
                         Tick final_bar_tick, Tick approach_tick, int coda_support,
                         int coda_dominant, int coda_tonic, bool major_close);

// Write the middle voice of one free variation block.
//
// The block above it is already settled, the aria bass under it is immutable, so
// the whole three-voice surface follows from the four tones chosen here and is
// read before any of them is committed -- the same closed reading the canon
// blocks are designed by, at the same grain. Exhaustive over the three tones in
// each of four bars: a bar's tone answers for its own bar and for how the next
// one is reached, so it cannot be settled left to right.
//
// Ranked worst first: a crossing is a rule and a true parallel is the cardinal
// prohibition, then a bar stated twice inside one block -- which is a variation
// set failing at the one thing it is for -- then a voice touching the ground or
// the figuration, the weaker perfect approaches, the dissonances, and last the
// distance travelled, because the closest voice leading is the one an inner
// voice is written with. The line kept is then the one with the fewest awkward
// leaps among those no worse than the best on any perfect-motion, crossing,
// unison or repeat count and on diminished fourths.
std::vector<MaterialNote> designInnerLine(const std::vector<MaterialNote>& upper, int ceiling,
                                          int block_start_bar, Mode mode,
                                          const std::array<std::uint8_t, 4>& ground,
                                          bool fill_thirds, const AriaBassTreatment& bass_treatment,
                                          InnerSurface surface, const std::array<int, 3>& entry,
                                          const GoldbergCodaBass& coda) {
  const std::array<std::array<int, 3>, 4> candidates = innerBandCandidates(ceiling, mode, ground);
  const bool closes = coda.present && coda.support >= 0 &&
                      coda.approach_tick < barTick(block_start_bar + 4) &&
                      coda.approach_tick >= barTick(block_start_bar);
  struct Candidate {
    std::array<int, 10> score;
    AwkwardLeaps leaps;
    std::vector<MaterialNote> line;
  };
  std::vector<Candidate> pool;
  pool.reserve(81);
  std::size_t best = 0;
  std::array<std::size_t, 4> pick{};
  for (pick[0] = 0; pick[0] < 3; ++pick[0]) {
    for (pick[1] = 0; pick[1] < 3; ++pick[1]) {
      for (pick[2] = 0; pick[2] < 3; ++pick[2]) {
        for (pick[3] = 0; pick[3] < 3; ++pick[3]) {
          std::array<int, 4> tones{};
          for (std::size_t local = 0; local < 4; ++local)
            tones[local] = candidates[local][pick[local]];
          std::array<int, 4> exits{};
          std::vector<MaterialNote> line;
          line.reserve(8);
          for (std::size_t local = 0; local < 4; ++local) {
            // The ground cycle is four bars long and the blocks are aligned to
            // it, so the bar after the block's last one carries the block's
            // first harmony: the line leads back into the tone it opened on.
            const int target = tones[(local + 1) % 4];
            exits[local] = innerExitTone(candidates[local], tones[local], target);
            appendInnerBar(line, block_start_bar + static_cast<int>(local), tones[local],
                           exits[local], surface);
          }
          // A block holding the final approach is read as it will sound: the close
          // replaces the line's tail from the approach beat and retunes the variation there.
          std::array<int, 8> faults{};
          if (closes) {
            std::vector<MaterialNote> sounding_upper = upper;
            std::vector<MaterialNote> sounding_line = line;
            closeGoldbergOnCoda(sounding_upper, sounding_line, coda.approach_tick + kTicksPerBeat,
                                coda.approach_tick, coda.support, kCodaBassDominant, coda.tonic,
                                coda.major_close);
            faults = goldbergBlockFaults(sounding_upper, sounding_line, block_start_bar, ground,
                                         mode, fill_thirds, bass_treatment, entry, coda);
          } else {
            faults = goldbergBlockFaults(upper, line, block_start_bar, ground, mode, fill_thirds,
                                         bass_treatment, entry, coda);
          }
          // Every bar of a block is laid out on the same surface, so two of them
          // that state the same tones are the same bar. A block that repeats a
          // bar verbatim is not varying anything, which is why this is weighed
          // among the faults rather than after them: it outranks the taste terms
          // and the count of passing clashes with the figuration, and yields
          // only to the crossing and the true parallel.
          int repeated = 0;
          int travel = 0;
          for (std::size_t local = 0; local < 4; ++local) {
            for (std::size_t other = local + 1; other < 4; ++other) {
              if (tones[local] == tones[other] &&
                  (surface != InnerSurface::Approaching || exits[local] == exits[other]))
                ++repeated;
            }
            if (local > 0)
              travel += std::abs(tones[local] - tones[local - 1]);
          }
          // The weaker perfect approaches by keyboard inner-voice rarity: anti, battuta, hidden.
          const std::array<int, 10> score = {faults[0], faults[1], repeated,  faults[2], faults[3],
                                             faults[5], faults[6], faults[4], faults[7], travel};
          const AwkwardLeaps leaps = countAwkwardLeaps(line, entry[1], mode);
          if (pool.empty() || score < pool[best].score)
            best = pool.size();
          pool.push_back({score, leaps, std::move(line)});
        }
      }
    }
  }
  // Score columns 0-7 are the crossing, true parallel, repeat, unisons and the
  // three weaker perfect approaches; dissonance and travel stay free.
  const Candidate& ref = pool[best];
  std::size_t kept = best;
  for (std::size_t idx = 0; idx < pool.size(); ++idx) {
    const Candidate& cand = pool[idx];
    bool admitted = cand.leaps.diminished_fourths <= ref.leaps.diminished_fourths;
    for (std::size_t col = 0; col < 8 && admitted; ++col)
      admitted = cand.score[col] <= ref.score[col];
    if (admitted && std::make_pair(cand.leaps.spelled, cand.score) <
                        std::make_pair(pool[kept].leaps.spelled, pool[kept].score))
      kept = idx;
  }
  return std::move(pool[kept].line);
}

// A tone a canon line strikes again on a strong beat and then leaves by step downward.
struct RestruckTone {
  std::size_t index = 0;  // The second attack.
  HeldToneFigure figure;  // The two attacks as one held tone.
};

std::optional<RestruckTone> restruckToneAt(const std::vector<MaterialNote>& line, Tick beat) {
  const auto struck =
      std::lower_bound(line.begin(), line.end(), beat,
                       [](const MaterialNote& note, Tick tick) { return note.start_tick < tick; });
  if (struck == line.begin() || struck == line.end() || std::next(struck) == line.end() ||
      struck->start_tick != beat)
    return std::nullopt;
  const MaterialNote& before = *std::prev(struck);
  const MaterialNote& after = *std::next(struck);
  const int step_down = static_cast<int>(struck->pitch) - static_cast<int>(after.pitch);
  if (before.pitch != struck->pitch || before.start_tick + before.duration != beat ||
      after.start_tick != beat + struck->duration || step_down < 1 || step_down > 2)
    return std::nullopt;
  RestruckTone tone;
  tone.index = static_cast<std::size_t>(struck - line.begin());
  tone.figure.preparation_tick = before.start_tick;
  tone.figure.suspension_tick = beat;
  tone.figure.resolution_tick = after.start_tick;
  tone.figure.end_tick = after.start_tick + after.duration;
  tone.figure.held_pitch = struck->pitch;
  tone.figure.resolution_pitch = after.pitch;
  return tone;
}

// Tie the tones a canon block strikes again on its strong beats, leader and answer alike, where
// that makes a suspension in at least one of them and leaves no unprepared dissonance in the
// other. A tie over a consonance is a plain held tone and is not declared.
void tieCanonRestrikes(HarnessFixture& out, int blk) {
  constexpr std::size_t kLines = 2;
  const std::array<std::vector<MaterialNote>*, kLines> lines = {
      &out.material.goldberg_variations[static_cast<std::size_t>(blk)].notes,
      &out.material.goldberg_inner_voice};
  const std::vector<TextureVoice> texture = {
      {0, {lines[0]}}, {1, {lines[1]}}, {2, {&out.material.goldberg_aria_bass}}};
  const std::size_t leader = canonLayout(blk / 3 - 1).imitate_above ? 1 : 0;
  const Tick block_end = barTick((blk + 1) * 4);
  for (Tick beat = barTick(blk * 4) + kHalf; beat + kTicksPerBar < block_end; beat += kHalf) {
    std::array<std::optional<RestruckTone>, kLines> tones;
    std::array<HeldToneReading, kLines> readings{};
    std::array<SuspensionType, kLines> types{};
    bool admitted = true;
    for (std::size_t line = 0; line < kLines && admitted; ++line) {
      tones[line] = restruckToneAt(*lines[line], line == leader ? beat : beat + kTicksPerBar);
      if (tones[line])
        readings[line] =
            readHeldTone(out.harmony, texture, line, tones[line]->figure, &types[line]);
      admitted = tones[line] && readings[line] != HeldToneReading::kIllegal;
    }
    if (!admitted ||
        std::count(readings.begin(), readings.end(), HeldToneReading::kSuspension) == 0)
      continue;
    for (std::size_t line = 0; line < kLines; ++line) {
      std::vector<MaterialNote>& notes = *lines[line];
      const std::size_t struck = tones[line]->index;
      const HeldToneFigure& figure = tones[line]->figure;
      notes[struck - 1].duration += notes[struck].duration;
      notes.erase(notes.begin() + static_cast<std::ptrdiff_t>(struck));
      if (readings[line] != HeldToneReading::kSuspension)
        continue;
      SuspensionPattern pattern;
      pattern.type = types[line];
      pattern.voice = static_cast<VoiceId>(line);
      pattern.preparation_tick = figure.preparation_tick;
      pattern.suspension_tick = figure.suspension_tick;
      pattern.resolution_tick = figure.resolution_tick;
      pattern.preparation_pitch = figure.held_pitch;
      pattern.suspension_pitch = figure.held_pitch;
      pattern.resolution_pitch = figure.resolution_pitch;
      out.material.suspension_patterns.push_back(pattern);
    }
  }
}

// Hold the middle line of a free block over the first bar head it steps down into where that makes
// a 4-3; returns whether it did.
bool tieMiddleStep(HarnessFixture& out, int blk) {
  const std::size_t block = static_cast<std::size_t>(blk);
  std::vector<PassacagliaVariation>& variations = out.material.goldberg_variations;
  std::vector<MaterialNote>& upper = variations[block].notes;
  TextureVoice upper_voice = {0, {&upper}};
  if (block > 0)
    upper_voice.parts.push_back(&variations[block - 1].notes);
  if (block + 1 < variations.size())
    upper_voice.parts.push_back(&variations[block + 1].notes);
  const std::vector<TextureVoice> texture = {
      upper_voice,
      {1, {&out.material.goldberg_inner_voice}},
      {2, {&out.material.goldberg_aria_bass, &out.material.coda_extensions.back().notes}}};
  for (int local = 1; local < 4; ++local) {
    const Tick beat = barTick(blk * 4 + local);
    for (const Tick delay : {kTicksPerBeat / 2, kTicksPerBeat / 4}) {
      DelayedResolutionSite site;
      if (!admitDelayedResolution(out.voice_plan, out.harmony, texture, 1, beat, &site, delay) ||
          site.pattern.type != SuspensionType::Sus4_3)
        continue;
      holdOverStrongBeat(site);
      out.material.suspension_patterns.push_back(site.pattern);
      return true;
    }
  }
  return false;
}

// The kind a variation block is written as. A set too short for the da capo
// ends on its last variation, which carries the closing cadence over the coda
// bass; an imitative block cannot take it, because its comes would have to
// follow the dux into the cadence bar. That block is a free variation.
GoldbergVariationKind blockVariationKind(int blk, int num_blocks, int da_capo_block) {
  if (blk == num_blocks - 1 && da_capo_block < 0)
    return GoldbergVariationKind::Figuration;
  return goldbergVariationKind(static_cast<std::size_t>(blk - 1));
}

// Whether the middle voice steps aside for this variation block.
//
// A variation set breathes, so the third voice is not a wall. It withdraws for
// the block before every imitative one, and the canon's pair -- or the
// quodlibet's second tune -- then enters against a texture that has just thinned
// to the two outer lines. The aria and its da capo keep their own two-voice
// scoring: that is how the set begins and how it must return.
bool innerVoiceWithdraws(int blk, int num_blocks, int da_capo_block) {
  const int next = blk + 1;
  if (next >= num_blocks || next == da_capo_block)
    return false;
  return blockVariationKind(next, num_blocks, da_capo_block) != GoldbergVariationKind::Figuration;
}

// Whether a pitch belongs to the dominant triad (G, B, D in the C-tonic frame).
bool isDominantTriadTone(int pitch) {
  const int pcl = pitch % 12;
  return pcl == 7 || pcl == 11 || pcl == 2;
}

// Assemble the final cadence over the coda bass, on either exit (a free
// variation's landing or the da capo's half notes).
//
// Both upper-voice layouts hold a tone from the penultimate bar's third beat,
// chosen against the ground chord there, so the coda's dominant on the fourth
// beat may find it a non-chord tone. That beat is given to the dominant tone
// nearest the tone the line lands on (the leading tone before a tonic, a common
// tone before a fifth). The middle voice then states the cadence with the tone
// the variation leaves missing and the tonic third. Returns whether the middle
// voice was closed.
bool closeGoldbergOnCoda(std::vector<MaterialNote>& variation, std::vector<MaterialNote>& inner,
                         Tick final_bar_tick, Tick approach_tick, int coda_support,
                         int coda_dominant, int coda_tonic, bool major_close) {
  const auto held = std::find_if(variation.begin(), variation.end(), [&](const MaterialNote& note) {
    return note.start_tick <= approach_tick && approach_tick < note.start_tick + note.duration;
  });
  const int landing = soundingMaterialPitch(variation, final_bar_tick);
  if (held != variation.end() && landing >= 0 && !isDominantTriadTone(held->pitch)) {
    // Nearest first; at equal distance the leading tone.
    const auto rank = [&](int cand) { return std::abs(cand - landing) * 2 + (cand % 12 != 11); };
    int best = -1;
    for (int cand = landing - 2; cand <= landing + 2; ++cand) {
      if (isDominantTriadTone(cand) && (best < 0 || rank(cand) < rank(best)))
        best = cand;
    }
    if (best >= 0) {
      const Tick held_end = held->start_tick + held->duration;
      if (held->start_tick == approach_tick) {
        held->pitch = static_cast<std::uint8_t>(best);
      } else {
        held->duration = approach_tick - held->start_tick;
        variation.insert(held + 1, materialNote(approach_tick, held_end - approach_tick, best));
      }
    }
  }
  return closeMiddleVoiceOnCadence(inner, variation, final_bar_tick, approach_tick, kTicksPerBar,
                                   coda_support, coda_dominant, coda_tonic, major_close,
                                   /*fallback_previous=*/kInnerBandCeiling);
}

// The member of an admission set a rotation index in [0, 4) picks. The index is
// scaled rather than folded, so two indices two apart pick apart in a two-member set.
std::size_t admittedMember(std::uint32_t rotation, std::size_t size) {
  return static_cast<std::size_t>(rotation) * size / 4u;
}

}  // namespace

HarnessFixture buildGoldbergVariationsForm(const ResolvedRequest& req) {
  HarnessFixture out;
  constexpr int kCycleBars = 4;
  const int bars = static_cast<int>(req.bars);
  const Mode mode = req.mode;
  // The scale step every bar's upper line starts above the register base, drawn per piece.
  const int offset =
      static_cast<int>(rng::seedBlockChoice(req.seed, rng::SeedDecision::kGoldbergOffset, 4u));
  const detail::CharacterProfile& profile = detail::characterProfile(req.character);

  // Block layout: block 0 (bars 0-3) is the aria; blocks 1..K are 4-bar
  // figuration variations; when N >= 24 the final block restates the aria
  // (da capo). K is derived from the bar count so the variation COUNT is
  // length-driven.
  const int num_blocks = bars / kCycleBars;  // bars is snapped to a multiple of 4.
  const bool da_capo = bars >= 24;
  const int da_capo_block = da_capo ? num_blocks - 1 : -1;

  // The immutable aria bass runs to the last bar, which the explicit tonic coda
  // takes over; both ticks are read here because the bass declaration below is
  // sized against them.
  const Tick final_bar_tick = barTick(bars - 1);
  const Tick final_approach_tick = final_bar_tick - kTicksPerBeat;

  // Dedicated aria-bass declaration: the whole line, written out bar by bar. Its
  // harmonic skeleton is a four-bar cycle -- each bar articulates the root, third
  // and fifth of its ground chord and returns to the root on both structural
  // accents -- and that cycle recurs unchanged through every variation and the da
  // capo. What the declaration adds over a tiled period is the surface: a return
  // states the same tones over the same chords, laid out differently, which is
  // what makes the set a set of variations rather than a loop. The line is
  // declared once and replayed verbatim; it is not represented as Passacaglia
  // material. It is written block by block in the loop below, because the order
  // a variation's bass walks its tones in is admitted against the voices that
  // block has already settled.
  // The bass a listener hears -- ground variant and contour phase -- is one draw
  // over blocks of twelve seeds, so a seed's three nearest neighbours never share
  // it. The palette rotation takes the contour phase's parity, so each bass order
  // meets the figuration idiom its upper line is admitted against.
  static_assert(kAriaBassContours.count == 4 && detail::kGroundVariantCount == 3,
                "the bass layout draw covers four contour phases over three ground variants");
  constexpr std::uint32_t kBassLayouts = 12;
  const std::uint32_t bass_layout = rng::seedBlockChoice(
      req.seed, rng::SeedDecision::kGoldbergBassLayout, kBassLayouts, 0, /*clear=*/3);
  const std::uint32_t contour_phase = bass_layout / 3u;
  const std::uint32_t palette_phase = contour_phase % 2u;
  const std::size_t ground_variant = bass_layout % 3u;
  // Where each bar's figure rotation starts, drawn apart from the bass layout.
  const std::uint32_t figure_phase =
      rng::seedBlockChoice(req.seed, rng::SeedDecision::kGoldbergFigure, 4u);
  const auto& ground = (mode == Mode::Major) ? detail::kGoldbergGroundsMajor[ground_variant]
                                             : detail::kGoldbergGroundsMinor[ground_variant];
  // The top key the output sounds, read back through the key and the octave the
  // aria bass's C2 floor is placed in: D6 unless the key lifts that floor an octave.
  const int keyboard_top =
      std::min(kKeyboardTop, composedCompassWindow(InstrumentType::Harpsichord,
                                                   req.key_transposition_semitones, ground.front())
                                 .high);
  const bool fill_thirds = ariaBassFillAdmitsEveryCanon(mode, ground, keyboard_top);
  // Every fault read of a block reads the closing bars against the coda that sounds there.
  const GoldbergCodaBass coda_bass{true, final_approach_tick, static_cast<int>(ground.front())};
  auto bass_surface_of_block = [&](int blk) {
    return goldbergAriaBassSurface(blk, /*is_aria_block=*/blk == 0 || blk == da_capo_block);
  };
  auto declare_block_bass = [&](int blk, const AriaBassTreatment& treatment) {
    for (int local = 0; local < kCycleBars; ++local) {
      const int bar = blk * kCycleBars + local;
      if (bar + 1 >= bars)
        break;
      appendAriaBassBar(out.material.goldberg_aria_bass, bar,
                        ground[static_cast<std::size_t>(bar % kCycleBars)], mode, fill_thirds,
                        treatment);
    }
  };
  // Which member of a block's admissible contours it takes, rotated by the drawn
  // contour phase so the same block layout meets the orders in a different place.
  auto first_bass_contour_of_block = [&](int blk) {
    return static_cast<std::size_t>((contour_phase + static_cast<std::uint32_t>(blk)) %
                                    static_cast<std::uint32_t>(kAriaBassContours.count));
  };
  const std::vector<MaterialNote> no_inner_line;
  // The order a free block's bass walks its bars in: one member of the orders
  // that read no worse against the block's settled upper line than the reference
  // order does, picked by the seed's rotation. The reference is always admissible;
  // a plain bass has a single order.
  auto admit_bass_contour = [&](const std::vector<MaterialNote>& upper, int blk) {
    AriaBassTreatment admitted{bass_surface_of_block(blk), kAriaBassReferenceContour};
    if (!fill_thirds)
      return admitted;
    const std::array<int, 8> reference_faults =
        goldbergBlockFaults(upper, no_inner_line, blk * kCycleBars, ground, mode, fill_thirds,
                            admitted, {-1, -1, -1}, coda_bass);
    std::vector<std::size_t> admissible = {kAriaBassReferenceContour};
    for (std::size_t contour = 0; contour < kAriaBassContours.count; ++contour) {
      if (contour == kAriaBassReferenceContour ||
          !ariaBassContourSuitsSurface(contour, admitted.surface))
        continue;
      if (goldbergBlockFaults(upper, no_inner_line, blk * kCycleBars, ground, mode, fill_thirds,
                              {admitted.surface, contour}, {-1, -1, -1},
                              coda_bass) <= reference_faults)
        admissible.push_back(contour);
    }
    std::sort(admissible.begin(), admissible.end());
    admitted.contour = admissible[admittedMember(
        static_cast<std::uint32_t>(first_bass_contour_of_block(blk)), admissible.size())];
    return admitted;
  };
  // One statement, so the period spans the whole declaration: the carrier lays
  // the line down once instead of tiling a cycle of it.
  out.material.goldberg_aria_bass_period = final_bar_tick;
  out.material.goldberg_aria_bass_cycle = static_cast<Tick>(kCycleBars) * kTicksPerBar;

  // Middle voice (V1). It carries the canon follower through the canon blocks,
  // the second tune through the quodlibet, and a held harmony line through the
  // free variations -- so what the set is heard in is three voices, not an outer
  // pair with an occasional companion. Its notes are appended here in block
  // order, which is also tick order, and handed to one span per filled block; it
  // rests through the aria, the da capo and the blocks that withdraw before an
  // imitative one. The line carries the TrioVoiceIndependent bit, but because it
  // is the ONLY voice carrying that bit the voice_independence_threshold rule
  // stays inert (it needs >= 2 such voices), so no soft-fail is introduced.
  std::vector<MaterialNote> inner_voice;
  std::vector<int> inner_blocks;
  // Which surface the next free-variation block states its harmony on.
  std::size_t inner_surface_slot = 0;
  // The canon blocks alone, whose variation line may not be re-aimed.
  std::vector<int> canon_blocks;

  // Per-bar harmony (ground cycle, tiled). Drives the variation downbeat anchor.
  // The final bar is an explicit tonic arrival rather than one more aria-bass
  // repetition: the latter may end on V or vi depending on the selected ground
  // variant. Minor-mode cadences retain the deterministic Picardy policy.
  const BarChord final_cadence_chord = {0, mode == Mode::Minor && !electsPicardy(mode, req.seed)};
  out.harmony.tonic_pc = 0;
  out.harmony.is_minor = (mode == Mode::Minor);
  for (int bar = 0; bar < bars; ++bar) {
    const BarChord chord =
        bar == bars - 1
            ? final_cadence_chord
            : goldbergBarChord(ground[static_cast<std::size_t>(bar % kCycleBars)], mode);
    ChordEvent ce;
    ce.start_tick = barTick(bar);
    ce.root_pc = chord.root_pc;
    ce.quality = chord.minor ? ChordQuality::Minor : ChordQuality::Major;
    out.harmony.chords.push_back(ce);
  }
  stampPicardyClose(out.harmony, mode, req.seed);

  // The climax block is the arc climax cycle (~80% of the span), NOT necessarily
  // the last block. The aria (block 0) and any da-capo block are never the
  // climax.
  const int cycle_count = static_cast<int>(req.cycle_count);
  int climax_block = -1;
  for (int blk = 0; blk < num_blocks; ++blk) {
    if (blk == 0 || blk == da_capo_block)
      continue;
    const int cycle = cycle_count > 0 ? (blk * cycle_count) / num_blocks : 0;
    if (req.arc(static_cast<std::size_t>(cycle)).is_climax) {
      climax_block = blk;
      break;
    }
  }
  // If the arc placed its climax on a block we excluded (aria / da-capo), fall
  // back to the last figuration variation block so a climax is always present.
  if (climax_block < 0) {
    for (int blk = num_blocks - 1; blk >= 1; --blk) {
      if (blk != da_capo_block) {
        climax_block = blk;
        break;
      }
    }
  }

  // Variation register anchor: ~C5 region (72), well above the C2 ground.
  constexpr int kVarRegisterBase = 72;

  for (int blk = 0; blk < num_blocks; ++blk) {
    PassacagliaVariation var;
    var.voice = 0;
    var.start_tick = barTick(blk * kCycleBars);
    var.end_tick = var.start_tick + static_cast<Tick>(kCycleBars) * kTicksPerBar;
    var.is_climax = (blk == climax_block);

    const bool is_aria = (blk == 0) || (blk == da_capo_block);
    if (is_aria) {
      var.density_level = 0;
      for (int local = 0; local < kCycleBars; ++local) {
        const int bar = blk * kCycleBars + local;
        appendAriaBar(var, bar,
                      goldbergBarChord(ground[static_cast<std::size_t>(bar % kCycleBars)], mode),
                      mode, kVarRegisterBase, offset);
      }
      if (blk == num_blocks - 1) {
        // Keep the aria's m=2 rhythm at the da-capo, but turn its final bar
        // into a dominant-to-tonic upper-voice arrival over the coda bass.
        // These two notes are both consonant with the final tonic harmony.
        var.notes[var.notes.size() - 2].pitch = kVarRegisterBase + 7;
        var.notes.back().pitch = kVarRegisterBase;
      }
      // The aria returns as it began: plain surface, reference order.
      declare_block_bass(blk, {bass_surface_of_block(blk), kAriaBassReferenceContour});
      out.material.goldberg_variations.push_back(var);
      continue;
    }

    // Variation block. The variation index is the post-aria ordinal (the aria is
    // block 0; the first variation is block 1 => variation_index 0). The kind
    // dispatch routes Figuration vs Canon (BWV988: every third variation is a
    // canon at a rising imitation interval).
    const std::size_t variation_index = static_cast<std::size_t>(blk - 1);
    const std::size_t variation_number = variation_index + 1;  // 1-based (1..K).
    const int cycle = cycle_count > 0 ? (blk * cycle_count) / num_blocks : 0;
    const ArcPoint point = req.arc(static_cast<std::size_t>(cycle));
    const GoldbergVariationKind kind = blockVariationKind(blk, num_blocks, da_capo_block);
    // A free variation is filled unless it is the block that thins out before an
    // imitative one. Settled before the block is written and read afterwards,
    // because the middle voice answers to the figuration as finally laid out --
    // the piece's last block still has its cadential landing to come.
    const bool fill_middle_voice = kind == GoldbergVariationKind::Figuration &&
                                   !innerVoiceWithdraws(blk, num_blocks, da_capo_block);
    AriaBassTreatment bass_treatment{bass_surface_of_block(blk), kAriaBassReferenceContour};

    switch (kind) {
      case GoldbergVariationKind::Canon: {
        // Canon number c = variation_number / 3 (1..9 across the full set);
        // imitation interval = (c - 1) diatonic degrees above unison (unison,
        // 2nd, 3rd, ... 9th), following the BWV988 scheme. The leader runs in
        // eighths (canons cap at eighths so the two clear lines stay legible),
        // so density_level is the eighth tier regardless of the arc.
        const int canon_number = static_cast<int>(variation_number / 3);
        const int imitation_degrees = canon_number - 1;  // 0 = unison canon.
        var.density_level = 1;
        bass_treatment.contour = admitCanonBassContour(
            imitation_degrees, mode, ground, fill_thirds, bass_treatment.surface,
            first_bass_contour_of_block(blk), keyboard_top);
        buildCanonBlock(var, inner_voice, blk * kCycleBars, imitation_degrees, mode, ground,
                        fill_thirds, bass_treatment, keyboard_top);
        inner_blocks.push_back(blk);
        canon_blocks.push_back(blk);
        break;
      }
      case GoldbergVariationKind::Quodlibet: {
        // Variation 30 combines the dense principal figuration with a second,
        // independently recurring chord-tone tune in the middle register.
        var.density_level = 2;
        for (int local = 0; local < kCycleBars; ++local) {
          const int bar = blk * kCycleBars + local;
          appendVariationBar(
              var, bar, goldbergBarChord(ground[static_cast<std::size_t>(bar % kCycleBars)], mode),
              mode, 4, kVarRegisterBase, offset, keyboard_top);
        }
        bass_treatment = admit_bass_contour(var.notes, blk);
        // The tune states each bar's triad in one rotation held across the whole
        // block, so what recurs is its shape. Which rotation that is has to be
        // read off the texture rather than fixed: the bass arpeggiates the same
        // triad underneath at its own pace, so a rotation that happens to reach
        // the same chord tones in step with it doubles the bass instead of
        // answering it. Every rotation is laid out against the figuration
        // already settled above and the bass below, and the cleanest is kept.
        std::vector<MaterialNote> tune;
        std::array<int, 8> best_score{};
        for (int rotation = 0; rotation < 4; ++rotation) {
          std::vector<MaterialNote> candidate;
          candidate.reserve(16);
          for (int local = 0; local < kCycleBars; ++local) {
            const int bar = blk * kCycleBars + local;
            const BarChord chord =
                goldbergBarChord(ground[static_cast<std::size_t>(bar % kCycleBars)], mode);
            const int root_pc = chord.root_pc;
            const int third_pc = (root_pc + (chord.minor ? 3 : 4)) % 12;
            const int fifth_pc = (root_pc + 7) % 12;
            const std::array<int, 4> theme_pcs = {third_pc, fifth_pc, root_pc, fifth_pc};
            for (std::size_t beat = 0; beat < theme_pcs.size(); ++beat) {
              const int pc =
                  theme_pcs[(beat + static_cast<std::size_t>(rotation)) % theme_pcs.size()];
              const int pitch = goldbergInnerBandTone(pc, kInnerBandCeiling);
              candidate.push_back(materialNote(
                  barTick(bar) + static_cast<Tick>(beat) * kTicksPerBeat, kTicksPerBeat, pitch));
            }
          }
          const std::array<int, 8> score =
              goldbergBlockFaults(var.notes, candidate, blk * kCycleBars, ground, mode, fill_thirds,
                                  bass_treatment, {-1, -1, -1}, coda_bass);
          if (rotation == 0 || score < best_score) {
            best_score = score;
            tune = std::move(candidate);
          }
        }
        inner_voice.insert(inner_voice.end(), tune.begin(), tune.end());
        inner_blocks.push_back(blk);
        break;
      }
      case GoldbergVariationKind::Figuration:
      default: {
        int notes_per_beat = notesPerBeatFor(point, profile.density_bias);
        const bool design_peak = var.is_climax || variation_number == 30;
        if (var.is_climax)
          notes_per_beat = 4;  // the arc climax block is the densest by design.
        // The final variation of the full set (variation 30) is the design
        // secondary peak (the BWV988 Quodlibet slot): the densest figuration
        // tier directly, no search.
        if (variation_number == 30)
          notes_per_beat = 4;
        if (profile.prefer_dotted && notes_per_beat < 4)
          notes_per_beat = 2;  // Noble keeps a moderate, dignified subdivision.
        var.density_level = notes_per_beat == 1 ? 0 : (notes_per_beat == 4 ? 2 : 1);
        const int register_base = kVarRegisterBase + static_cast<int>(point.register_shift);
        // Pattern selection: the climax block and variation 30 are design
        // values (the densest anchored scalar wave); other figuration blocks
        // rotate the goldberg palette so consecutive variations alternate
        // idioms (the BWV988 figuration-type rotation).
        const PatternKind pattern = design_peak
                                        ? PatternKind::kScalarWave
                                        : kGoldbergPalette[(palette_phase + variation_index) % 2];
        using BlockFigures = std::array<int, kCycleBars>;
        auto lay_out_block = [&](const BlockFigures& figures) {
          PassacagliaVariation laid;
          for (int local = 0; local < kCycleBars; ++local) {
            const int bar = blk * kCycleBars + local;
            const BarChord chord =
                goldbergBarChord(ground[static_cast<std::size_t>(bar % kCycleBars)], mode);
            const int figure = figures[static_cast<std::size_t>(local)];
            switch (pattern) {
              case PatternKind::kFiguraCorta:
                layUnderKeyboardTop(
                    laid.notes,
                    goldbergFigurationStart(register_base, offset, chord, mode, keyboard_top),
                    chord, keyboard_top, figure, [&](int start, std::vector<MaterialNote>& cell) {
                      appendFiguraCortaBar(cell, bar, start,
                                           detail::ChordSpec{chord.root_pc, chord.minor}, mode,
                                           figure);
                    });
                break;
              case PatternKind::kScalarWave:
              default:
                appendVariationBar(laid, bar, chord, mode, notes_per_beat, register_base, offset,
                                   keyboard_top, figure);
                break;
            }
          }
          return laid.notes;
        };
        // Every bar opens on the plain anchor contour, and a peak block keeps it:
        // the peak is a design value. Elsewhere each bar in turn takes one of the
        // contours that stay inside the keyboard and leave the block reading no
        // worse against the reference bass than it already did, picked by the
        // seed's rotation. The plain contour is always admissible.
        BlockFigures figures{};
        std::vector<MaterialNote> settled = lay_out_block(figures);
        if (!design_peak) {
          const AriaBassTreatment probe_bass = bass_treatment;
          std::array<int, 8> settled_faults =
              goldbergBlockFaults(settled, no_inner_line, blk * kCycleBars, ground, mode,
                                  fill_thirds, probe_bass, {-1, -1, -1}, coda_bass);
          for (int local = 0; local < kCycleBars; ++local) {
            const std::uint32_t bar = static_cast<std::uint32_t>(blk * kCycleBars + local);
            const std::uint32_t first = (figure_phase + bar) % 4u;
            std::vector<int> admissible = {0};
            std::array<std::vector<MaterialNote>, 4> laid_by_figure;
            std::array<std::array<int, 8>, 4> faults_by_figure{};
            for (int figure = 1; figure < 4; ++figure) {
              BlockFigures trial_figures = figures;
              trial_figures[static_cast<std::size_t>(local)] = figure;
              std::vector<MaterialNote> trial = lay_out_block(trial_figures);
              const bool in_compass =
                  std::all_of(trial.begin(), trial.end(), [keyboard_top](const MaterialNote& note) {
                    return static_cast<int>(note.pitch) <= keyboard_top;
                  });
              if (!in_compass)
                continue;
              const std::array<int, 8> faults =
                  goldbergBlockFaults(trial, no_inner_line, blk * kCycleBars, ground, mode,
                                      fill_thirds, probe_bass, {-1, -1, -1}, coda_bass);
              if (faults <= settled_faults) {
                admissible.push_back(figure);
                laid_by_figure[static_cast<std::size_t>(figure)] = std::move(trial);
                faults_by_figure[static_cast<std::size_t>(figure)] = faults;
              }
            }
            const int figure = admissible[admittedMember(first, admissible.size())];
            if (figure != 0) {
              figures[static_cast<std::size_t>(local)] = figure;
              settled = std::move(laid_by_figure[static_cast<std::size_t>(figure)]);
              settled_faults = faults_by_figure[static_cast<std::size_t>(figure)];
            }
          }
        }
        var.notes = std::move(settled);
        break;
      }
    }
    // Cadential landing on the piece's final variation block (the da-capo aria
    // already closes in plain half notes, so it keeps its own layout). The
    // tiled ground does not cadence -- its final bar may sit on V or vi -- so
    // both landing tones are chosen for consonance: the final tone is the
    // tonic when the final bar's chord contains it, else the chord root; the
    // pre-final tone is its diatonic upper step when the penultimate chord
    // supports it, else the step below, else an anticipation.
    if (blk == num_blocks - 1 && !is_aria && !var.notes.empty()) {
      const BarChord final_chord = final_cadence_chord;
      const BarChord penult_chord =
          goldbergBarChord(ground[static_cast<std::size_t>((bars - 2) % kCycleBars)], mode);
      auto consonant_with = [&](int pitch, const BarChord& chord) {
        const int third = chord.minor ? 3 : 4;
        const int triad_pc[3] = {chord.root_pc % 12, (chord.root_pc + third) % 12,
                                 (chord.root_pc + 7) % 12};
        for (int tone : triad_pc) {
          if (!isConsonantIc(pitch - tone))
            return false;
        }
        return true;
      };
      int final_tone = kVarRegisterBase;  // C5 tonic by preference.
      if (!consonant_with(final_tone, final_chord)) {
        // Fall back to the final chord's root in the variation register.
        final_tone = kVarRegisterBase + ((final_chord.root_pc - kVarRegisterBase) % 12 + 12) % 12;
        if (final_tone > kVarRegisterBase + 6)
          final_tone -= 12;
      }
      int prefinal = final_tone;  // anticipation fallback.
      const detail::ChordSpec penult_spec{penult_chord.root_pc, penult_chord.minor};
      const int step_above = detail::scaleUp(final_tone, 1, mode, &penult_spec);
      if (consonant_with(step_above, penult_chord)) {
        prefinal = step_above;
      } else if (consonant_with(final_tone - 1, penult_chord)) {
        prefinal = final_tone - 1;
      }
      appendCadentialLanding(var.notes, barTick(bars - 2), kTicksPerBar, prefinal, final_tone, mode,
                             /*band_lo=*/62, /*downbeat_chord=*/nullptr,
                             /*prefer_descending=*/false, /*lift_ceiling=*/kKeyboardTop);
    }

    // A free variation's bass order is admitted against the line as it now
    // stands, cadential landing included.
    if (kind == GoldbergVariationKind::Figuration)
      bass_treatment = admit_bass_contour(var.notes, blk);
    declare_block_bass(blk, bass_treatment);

    if (fill_middle_voice) {
      const int ceiling = goldbergInnerBandCeilingFor(var.notes);
      if (ceiling > 0) {
        // The voices as they leave the previous block, so the line's first
        // tone is chosen as an arrival from them.
        const Tick entry_tick = barTick(blk * kCycleBars) - 1;
        const std::array<int, 3> entry = {
            out.material.goldberg_variations.empty()
                ? -1
                : soundingMaterialPitch(out.material.goldberg_variations.back().notes, entry_tick),
            soundingMaterialPitch(inner_voice, entry_tick),
            soundingMaterialPitch(out.material.goldberg_aria_bass, entry_tick)};
        // The close reads the aria bass this block has just declared.
        GoldbergCodaBass inner_coda = coda_bass;
        inner_coda.support =
            soundingMaterialPitch(out.material.goldberg_aria_bass, final_approach_tick - 1);
        inner_coda.major_close = !final_cadence_chord.minor;
        const std::vector<MaterialNote> line = designInnerLine(
            var.notes, ceiling, blk * kCycleBars, mode, ground, fill_thirds, bass_treatment,
            kInnerSurfaces[inner_surface_slot % kInnerSurfaces.size()], entry, inner_coda);
        ++inner_surface_slot;
        inner_voice.insert(inner_voice.end(), line.begin(), line.end());
        inner_blocks.push_back(blk);
      }
    }

    out.material.goldberg_variations.push_back(var);
  }

  out.material.goldberg_inner_voice = std::move(inner_voice);

  // VoicePlan (3 voices, strictly ordered by register so voice_crossing never
  // fires): V0 = principal variation, V1 = the middle voice, and V2 = the
  // immutable aria-bass phrase. All use dedicated Goldberg carriers.
  out.voice_plan.num_voices = 3;
  SpanId next_span_id = 0;

  Span ground_span;
  ground_span.id = next_span_id++;
  ground_span.start_tick = 0;
  ground_span.end_tick = final_approach_tick;
  ground_span.voice = 2;
  ground_span.intent = VoiceIntent::GoldbergBassCarrier;
  ground_span.subdivision = Subdivision::Quarter;
  out.voice_plan.spans.push_back(ground_span);

  // The immutable four-bar aria bass deliberately stops before the final bar.
  // Its explicit tonic coda resolves the otherwise open V/vi terminal ground.
  CodaDecl coda;
  coda.voice = 2;
  coda.notes.push_back(materialNote(final_approach_tick, kTicksPerBeat, kCodaBassDominant));
  coda.notes.push_back(materialNote(final_bar_tick, kTicksPerBar, ground.front()));
  out.material.coda_extensions.push_back(std::move(coda));

  // The variation line is the only voice that may move here. The aria
  // bass is immutable by contract -- goldberg_aria_bass_immutable demands every
  // one of its onsets verbatim -- and it is also the voice the variation runs
  // into: the bar chord's root IS the ground tone's pitch class, the variation
  // is anchored three octaves above the same class, and both derive their bar
  // tone from that one root, so they arrive congruently by construction rather
  // than by accident. Nothing in the variation loop can see this, because the
  // Goldberg builder keeps no registry of the voices it has already placed.
  // The congruence is not confined to the bar head either: the aria bass walks
  // that same triad through the bar while the variation figures it above, so
  // the two lines meet on a perfect interval off the downbeat as well.
  // Relieved here, where the whole texture is finally known, on the same terms
  // as the chorale prelude: the tone that moves is the onset before each
  // arrival. Read at the sixteenth, because that is the finest the aria bass
  // moves once a return dots or re-articulates its tones -- both lines are
  // predominantly stepwise, so they run into a perfect interval together on the
  // bass's own off-beats and not only on the beats.
  {
    ThemeToneRegistry relief_registry;
    for (const MaterialNote& note : out.material.goldberg_aria_bass) {
      if (note.start_tick < final_approach_tick)
        relief_registry.record(note.start_tick, /*voice=*/2, static_cast<int>(note.pitch),
                               note.duration);
    }
    for (const MaterialNote& note : out.material.coda_extensions.back().notes)
      relief_registry.record(note.start_tick, /*voice=*/2, static_cast<int>(note.pitch),
                             note.duration);
    for (const MaterialNote& note : out.material.goldberg_inner_voice)
      relief_registry.record(note.start_tick, /*voice=*/1, static_cast<int>(note.pitch),
                             note.duration);
    // Canon blocks stay as written. Their variation line is the canon LEADER, and
    // the follower on V1 is that leader transposed by the imitation interval;
    // moving a leader tone without moving its comes breaks the imitation the
    // block exists to state. They still stand in the line, so the tone before a
    // canon answers for the canon's own head. The quodlibet block also carries a
    // second line on V1, but that one is a free chord-tone tune rather than a copy
    // of the variation, so its figuration answers to nothing but its own line and
    // is relieved like any other -- against the tune, which the registry holds.
    std::vector<ReliefFixedWindow> canons;
    for (int blk : canon_blocks)
      canons.push_back({barTick(blk * kCycleBars), barTick((blk + 1) * kCycleBars)});
    std::vector<std::vector<MaterialNote>*> blocks;
    blocks.reserve(out.material.goldberg_variations.size());
    for (PassacagliaVariation& variation : out.material.goldberg_variations)
      blocks.push_back(&variation.notes);
    relieveArrivals(lineInTickOrder(blocks), relief_registry, /*voice=*/0,
                    /*num_voices=*/3, bars, out.harmony, ReliefLineBounds{},
                    /*arrival_grain=*/kAriaBassFinestUnit, canons);
  }

  // The middle voice was written from the ground's bar chords, which describe
  // neither the coda's dominant nor its tonic, so it states the cadence itself
  // on both exits -- after a free variation and after the da capo, where it
  // enters for the close alone. The tonic third is what makes the final bar a
  // triad over the outer voices' tonic. Assembled after the relief above, so
  // the cadence has the last word on the final bar.
  const bool inner_closed = closeGoldbergOnCoda(
      out.material.goldberg_variations.back().notes, out.material.goldberg_inner_voice,
      final_bar_tick, final_approach_tick,
      soundingMaterialPitch(out.material.goldberg_aria_bass, final_approach_tick - 1),
      kCodaBassDominant, static_cast<int>(ground.front()), !final_cadence_chord.minor);
  // A final block that carried no middle voice gets a span for the close alone.
  const bool close_needs_span =
      inner_closed && (inner_blocks.empty() || inner_blocks.back() != num_blocks - 1);

  Span coda_span;
  coda_span.id = next_span_id++;
  coda_span.start_tick = final_approach_tick;
  coda_span.end_tick = barTick(bars);
  coda_span.voice = 2;
  coda_span.intent = VoiceIntent::CodaCarrier;
  coda_span.subdivision = Subdivision::Quarter;
  out.voice_plan.spans.push_back(coda_span);

  ChordEvent approach;
  approach.start_tick = final_approach_tick;
  approach.root_pc = 7;
  approach.quality = ChordQuality::Dominant7;
  approach.degree = RomanNumeral::V;
  approach.function = HarmonicFunction::D;
  approach.has_degree = true;
  out.harmony.chords.insert(out.harmony.chords.end() - 1, approach);
  out.harmony.cadences.push_back({final_bar_tick, CadenceType::ImperfectAuthentic});

  // V0 principal line: one dedicated variation span per block.
  for (int blk = 0; blk < num_blocks; ++blk) {
    Span var_span;
    var_span.id = next_span_id++;
    var_span.start_tick = barTick(blk * kCycleBars);
    var_span.end_tick = var_span.start_tick + static_cast<Tick>(kCycleBars) * kTicksPerBar;
    var_span.voice = 0;
    var_span.intent = VoiceIntent::GoldbergVariationCarrier;
    var_span.subdivision = Subdivision::Quarter;
    out.voice_plan.spans.push_back(var_span);
  }

  // V1 middle voice: one span per filled block -- canon followers, the
  // Quodlibet tune, and the held harmony of the free variations.
  for (int blk : inner_blocks) {
    Span follower_span;
    follower_span.id = next_span_id++;
    follower_span.start_tick = barTick(blk * kCycleBars);
    follower_span.end_tick =
        follower_span.start_tick + static_cast<Tick>(kCycleBars) * kTicksPerBar;
    follower_span.voice = 1;
    follower_span.intent = VoiceIntent::GoldbergInnerVoiceCarrier;
    follower_span.subdivision = Subdivision::Quarter;
    out.voice_plan.spans.push_back(follower_span);
  }
  if (close_needs_span) {
    Span close_span;
    close_span.id = next_span_id++;
    close_span.start_tick = final_approach_tick;
    close_span.end_tick = barTick(bars);
    close_span.voice = 1;
    close_span.intent = VoiceIntent::GoldbergInnerVoiceCarrier;
    close_span.subdivision = Subdivision::Quarter;
    out.voice_plan.spans.push_back(close_span);
  }

  // Last, on the texture as it sounds: a tie moves no pitch, so nothing above reads otherwise.
  for (int blk : canon_blocks)
    tieCanonRestrikes(out, blk);
  // The held tone marks single free variations: the one after a block that has it goes without.
  bool last_free_block_tied = false;
  for (int blk : inner_blocks) {
    if (blockVariationKind(blk, num_blocks, da_capo_block) == GoldbergVariationKind::Figuration)
      last_free_block_tied = !last_free_block_tied && tieMiddleStep(out, blk);
  }

  // The aria, its return and the closing bars keep the bass as the ground states it.
  std::vector<MaterialNote> upper;
  for (const PassacagliaVariation& variation : out.material.goldberg_variations)
    upper.insert(upper.end(), variation.notes.begin(), variation.notes.end());
  relieveStruckLeadingTones({&upper, &out.material.goldberg_inner_voice}, mode, kCycleBars,
                            da_capo ? da_capo_block * kCycleBars : bars - 2,
                            &out.material.goldberg_aria_bass);

  return out;
}

}  // namespace bach::composer
