#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <optional>
#include <tuple>
#include <utility>
#include <vector>

#include "composer/arc.h"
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
#include "composer/rule_helpers.h"
#include "composer/span.h"
#include "composer/texture_helpers.h"
#include "composer/voice_intent.h"
#include "core/basic_types.h"
#include "core/pitch_utils.h"
#include "core/seed_decision.h"

namespace bach::composer {

// ---------------------------------------------------------------------------
// The chorale prelude: a cantus firmus with figuration above it.
//
// Honours ResolvedRequest length / mode / character / arc. It reuses the proven
// ChoralePrelude (chorale) note language -- a CF whose bar downbeats are an
// immutable skeleton plus a predominantly-stepwise scalar wave above it -- but
// generalises the layout to any snapped bar count, derives the CF tune from
// (seed, indices) only, and selects the diatonic scale from the mode.
// ---------------------------------------------------------------------------

namespace {

using detail::Mode;

// ----- Chorale prelude cantus-firmus tune generator ------------------------
//
// A deterministic, hymn-like chorale tune. The tune is built from 4-bar
// phrases, one whole-note structural tone per bar. Each phrase traces one of a
// small set of stepwise-dominant phrase shapes (scale-degree contours) and ends
// on a cadence degree: phrases alternate authentic (degree 1) and half (degree
// 5) cadences, and the FINAL phrase always closes on the tonic (degree 1). The
// shape selection rotates by seed and phrase index, so the tune is stable per
// seed yet varied across phrases and pieces.
//
// Scale degrees are 1-based diatonic degrees (1 = tonic). A degree is realised
// against the active mode's diatonic scale walking up from a low tonic anchor,
// so the whole tune sits in the C3-region (well below the C4+ figuration above
// it -- no voice crossing).

constexpr int kPhraseBars = 4;

// Four phrase shapes, each four 1-based scale degrees. Every shape is
// predominantly stepwise (adjacent degrees differ by <= 2) and resolves toward
// its cadence; the cadence degree itself is overwritten per phrase below, so the
// fourth entry is only a lead-in contour.
constexpr std::array<std::array<int, 4>, 4> kPhraseShapes = {{
    {1, 2, 3, 2},  // arch up to the mediant and back.
    {5, 4, 3, 2},  // gentle descent from the dominant.
    {3, 4, 5, 4},  // rise to the dominant.
    {1, 3, 2, 3},  // neighbour-rich oscillation.
}};

// Low tonic anchor for the cantus firmus (C3 = MIDI 48). Phrase degrees walk up
// the diatonic scale from here, keeping the CF in the C3-region.
constexpr int kCfTonicAnchor = 48;

// Resolve a 1-based scale degree to a MIDI pitch in the CF register for the
// given mode. Degree 1 = the tonic anchor; higher degrees walk up the scale.
int cfDegreePitch(int degree, Mode mode) {
  const int steps = degree - 1;
  return detail::scaleUp(kCfTonicAnchor, steps < 0 ? 0 : steps, mode);
}

// Build the immutable CF skeleton: one structural tone per bar over `bars` bars.
// The skeleton tiles bar-per-tone for ANY bar count (sized to `bars` exactly),
// so cantus_firmus_immutable's bar_index lookup is always in range. The cadence
// degree of each 4-bar phrase alternates authentic (1) / half (5); the final
// phrase always ends on the tonic. The leading tone is raised at cadences in
// minor (handled by the harmony mapping; the CF tone itself stays a chord tone).
std::vector<MaterialNote> buildCfSkeleton(int bars, std::uint32_t seed, Mode mode) {
  std::vector<MaterialNote> skeleton;
  skeleton.reserve(static_cast<std::size_t>(bars));
  const int num_phrases =
      (bars + kPhraseBars - 1) / kPhraseBars;  // ceil: the last phrase may be short.
  for (int phrase = 0; phrase < num_phrases; ++phrase) {
    const std::size_t shape_idx =
        (static_cast<std::size_t>(seed) + static_cast<std::size_t>(phrase)) % kPhraseShapes.size();
    const auto& shape = kPhraseShapes[shape_idx];
    const bool is_final = (phrase == num_phrases - 1);
    // Cadence degree: authentic (1) on even phrases, half (5) on odd phrases;
    // the final phrase always resolves to the tonic.
    const int cadence_degree = is_final ? 1 : ((phrase % 2 == 0) ? 1 : 5);
    for (int local = 0; local < kPhraseBars; ++local) {
      const int bar = phrase * kPhraseBars + local;
      if (bar >= bars)
        break;
      // The cadence bar (last bar of the phrase, or the final bar of the piece)
      // takes the cadence degree; other bars take the shape contour.
      const bool is_cadence_bar = (local == kPhraseBars - 1) || (bar == bars - 1);
      const int degree = is_cadence_bar ? cadence_degree : shape[static_cast<std::size_t>(local)];
      skeleton.push_back(materialNote(barTick(bar), kTicksPerBar, cfDegreePitch(degree, mode)));
    }
  }
  return skeleton;
}

// Map a CF skeleton degree to a per-bar chord whose triad contains the CF tone.
// The chord root is chosen from a small deterministic table so the CF tone is a
// chord tone of the bar's chord (required for the figuration downbeat-anchoring
// rules and for a consonant CF). Returned as (root_pc, is_minor) for the mode.
//
// CF pitch class -> harmonizing chord. For each diatonic tone we pick a triad
// (root family) that contains it. Major: I (C E G), IV (F A C), V (G B D),
// vi (A C E). Minor: i (C Eb G), iv (F Ab C), V (G B D, harmonic-minor major
// dominant), VI (Ab C Eb). The choice keeps the CF tone consonant and gives a
// hymn-like I / IV / V / vi (or i / iv / V / VI) harmonization.
// A bar chord as the scale walkers read it (detail::spellScale).
detail::ChordSpec spellingOf(const BarChord& chord) {
  return detail::ChordSpec{chord.root_pc, chord.minor};
}

BarChord chordForCfTone(int cf_pitch, Mode mode) {
  const int pc = ((cf_pitch % 12) + 12) % 12;
  if (mode == Mode::Major) {
    // Map each C-major scale degree pc to a containing triad root.
    switch (pc) {
      case 0:  // C: I.
        return {0, false};
      case 2:  // D: V (G B D).
        return {7, false};
      case 4:  // E: I (C E G).
        return {0, false};
      case 5:  // F: IV (F A C).
        return {5, false};
      case 7:  // G: V (G B D).
        return {7, false};
      case 9:  // A: vi (A C E).
        return {9, true};
      case 11:  // B: V (G B D).
        return {7, false};
      default:
        return {0, false};
    }
  }
  // Minor (C natural minor degrees: C D Eb F G Ab Bb; V is major dominant).
  switch (pc) {
    case 0:  // C: i.
      return {0, true};
    case 2:  // D: V (G B D); D is the fifth of G.
      return {7, false};
    case 3:  // Eb: i (C Eb G).
      return {0, true};
    case 5:  // F: iv (F Ab C).
      return {5, true};
    case 7:  // G: V (G B D).
      return {7, false};
    case 8:  // Ab: VI (Ab C Eb).
      return {8, false};
    case 10:  // Bb: III-ish; fall back to V's relative -> use VI containing Bb? Bb in
              // Eb major (III). Use III (Eb G Bb).
      return {3, false};
    default:
      return {0, true};
  }
}

// Append one bar of figuration (a downbeat-anchored scalar wave) to a section.
// The bar opens on a chord tone (so figuration_harmonic_consistency passes),
// then runs scalewise up the mode's scale and back down. `notes_per_beat`
// selects the subdivision (2 = eighths, 4 = sixteenths). `register_base` is the
// pitch the wave starts from before snapping to a chord tone; `offset` shifts
// the start up the scale per seed.
void appendFigurationBar(FigurationSection& section, int bar, const BarChord& chord, Mode mode,
                         int notes_per_beat, int register_base, int offset, int figure = 0,
                         bool leap_fill = false) {
  const detail::ChordSpec harmony = spellingOf(chord);
  const int snapped = snapUpToChordTone(detail::scaleUp(register_base, offset, mode, &harmony),
                                        chord.root_pc, chord.minor);
  emitAnchoredBar(
      bar, snapped, chord, mode, notes_per_beat,
      [&](Tick start, Tick dur, int pitch) {
        section.notes.push_back(materialNote(start, dur, pitch));
      },
      figure, leap_fill);
}

// Every quarter line a bar of the quarter tier may take from its chord-tone
// start: each move a diatonic step or third (at most one third, no repeated
// tone, no a-b-a-b pendulum), a chord tone on beat 3, nothing below `floor`, and
// an end between the start and the chord tone above it -- the span the anchored
// contours end in, so the next bar head is reached without a leap. Enumeration
// order is fixed, so a draw indexes it.
std::vector<std::array<int, 4>> quarterLineMembers(int start, int floor, const BarChord& chord,
                                                   Mode mode) {
  const detail::ChordSpec harmony = spellingOf(chord);
  auto move = [&](int pitch, int degrees) {
    for (int count = 0; count < std::abs(degrees); ++count)
      pitch = detail::melodicScaleStep(pitch, degrees > 0 ? 1 : -1, mode, &harmony);
    return pitch;
  };
  const int ceiling = chordToneAbove(start, chord.root_pc, chord.minor);
  static constexpr int kMoves[4] = {-2, -1, 1, 2};
  std::vector<std::array<int, 4>> members;
  for (const int first : kMoves) {
    for (const int second : kMoves) {
      for (const int last : kMoves) {
        if ((std::abs(first) == 2) + (std::abs(second) == 2) + (std::abs(last) == 2) > 1)
          continue;
        std::array<int, 4> line{start, 0, 0, 0};
        line[1] = move(line[0], first);
        line[2] = move(line[1], second);
        line[3] = move(line[2], last);
        if (!isChordTone(line[2], chord.root_pc, chord.minor) ||
            *std::min_element(line.begin(), line.end()) < floor || line[3] < start ||
            line[3] > ceiling || (line[2] == line[0] && line[3] == line[1])) {
          continue;
        }
        members.push_back(line);
      }
    }
  }
  return members;
}

// ----- Chorale prelude walking-bass (Schubler BWV645 model) ----------------
//
// The Schubler "Wachet auf" texture is a three-layer fabric: a running upper
// figuration (V0), the chorale tune in the middle (V1, the immutable cantus
// firmus), and a quarter-note walking bass below (V2) that connects the chord
// roots stepwise. This is the third layer: a continuous quarter-note line whose
// bar downbeat is the bar chord's root and whose intermediate beats step
// diatonically toward the next bar's root, kept consonant and parallel-free
// against both upper voices via the shared texture machinery.

// Walking-bass register band: C2-B2, strictly below the C3-region cantus firmus
// (whose lowest tone is C3 = 48), so the bass never crosses V1 and voice order
// V0 (C4+) > V1 (C3-region) > V2 (C2) holds at every tick.
constexpr int kBassBandLo = 36;  // C2.
constexpr int kBassBandHi = 47;  // B2.

// Ceiling for every V1 (embellished CF) tone pick: the V0 figuration's
// register floor is C4 (its downbeat anchor never sits below it, and the
// fill never dips under the bar's lowest anchor), so a V1 tone above C4
// would sit over V0's low fill tones -- a voice crossing. Equality is safe
// (the crossing rule is strict).
constexpr int kV1EmbellishCeiling = 60;  // C4.

// Widest interval arrival relief may open around a V1 tone it re-aims, beyond
// what the displaced tone spanned: a major sixth, so no passing eighth is
// reached or left by a seventh.
constexpr int kV1ReliefMaxLeap = 9;

// Fit a pitch class to the MIDI pitch inside [lo, hi] nearest a center.
int fitPcToBand(int pitch_class, int center, int lo, int hi) {
  const int base = ((pitch_class % 12) + 12) % 12;
  int best = -1;
  int best_dist = 1 << 20;
  for (int oct = lo - 12; oct <= hi + 12; oct += 12) {
    const int cand = base + oct;
    if (cand < lo || cand > hi)
      continue;
    const int dist = std::abs(cand - center);
    if (dist < best_dist) {
      best_dist = dist;
      best = cand;
    }
  }
  if (best < 0)
    best = std::min(std::max(base + 12 * ((center - base) / 12), lo), hi);
  return best;
}

// The weak-beat tone that connects two anchors a quarter apart.
//
// Every anchor of the walking bass is a tone of its bar chord, so the line
// moves anchor to anchor by the intervals a triad offers -- thirds, fourths and
// fifths -- and almost never by a step. Beats two and four of 4/4 are
// metrically weak, which frees them to leave the chord: a tone approached AND
// left by step there is a passing or neighbour tone, the ordinary way a
// continuo bass fills the thirds of its own harmony.
//
// Returns the connecting tone, or -1 when the pair admits none: a gap wider
// than a third has no single-step fill, and a candidate outside the bass band
// would take the line out of its register.
int connectingBassTone(int from, int to, Mode mode, const detail::ChordSpec& harmony) {
  const int gap = to - from;
  const int span = std::abs(gap);
  int candidate = -1;
  if (span == 3 || span == 4) {
    // A third: the scale degree between the two anchors passes through.
    candidate = detail::melodicScaleStep(from, gap, mode, &harmony);
  } else if (span <= 2) {
    // A step or a repeat: a neighbour on the far side keeps the beat moving,
    // and it is still left by step. The lower neighbour is preferred so the
    // fill leans away from the voices above rather than toward them.
    for (const int direction : {-1, 1}) {
      const int neighbour = detail::melodicScaleStep(from, direction, mode, &harmony);
      if (neighbour != to && std::abs(neighbour - from) <= 2 && std::abs(to - neighbour) <= 2) {
        candidate = neighbour;
        break;
      }
    }
  }
  if (candidate < kBassBandLo || candidate > kBassBandHi)
    return -1;
  if (std::abs(candidate - from) > 2 || std::abs(to - candidate) > 2)
    return -1;
  return candidate;
}

// True when the walking bass may take `bass` under everything sounding with it.
//
// Two conditions, and the second is not the one an upper voice would apply. The
// bass is the texture's floor, so a tone that reaches or passes a sounding line
// is a crossing whatever interval it forms. And a perfect fourth is a consonance
// BETWEEN upper voices but a dissonance against the lowest sounding line, so a
// candidate that would put one under a theme tone has to be read with the
// bass-relative table rather than the pairwise one.
bool bassCarriesUnder(int bass, const std::vector<int>& sounding) {
  for (int upper : sounding) {
    if (bass >= upper || !rule_helpers::isConsonantAboveBass(static_cast<std::uint8_t>(upper),
                                                             static_cast<std::uint8_t>(bass))) {
      return false;
    }
  }
  return true;
}

// Build the V2 walking bass over all `bars` bars and append it to `out_notes`.
// Each bar opens on the bar chord's root (a quarter note on the downbeat),
// fitted into the bass band nearest the running cursor. The remaining three
// beats of the bar step diatonically toward the NEXT bar's root, each anchor
// chosen with the shared tier-scored consonantChordTone so it stays consonant
// with the concurrent V0 / V1 tones and forms no parallel/hidden perfect against
// them. The registry already holds V0 (figuration) and V1 (embellished cantus
// firmus). Repeated-pitch runs are bounded by a run-aware nudge: a static
// harmony that would otherwise sustain the root is broken by a single diatonic
// neighbour so no quarter-note run exceeds the corpus ceiling.
void appendWalkingBass(std::vector<MaterialNote>& out_notes, ThemeToneRegistry& registry,
                       const std::vector<BarChord>& bar_chords, Mode mode) {
  const int bars = static_cast<int>(bar_chords.size());
  int cursor = (kBassBandLo + kBassBandHi) / 2;
  int line_prev = -1;
  int prev_pitch = -1;
  std::vector<int> theme_pitches;
  std::vector<ConcurrentMotion> motions;

  for (int bar = 0; bar < bars; ++bar) {
    const BarChord& chord = bar_chords[static_cast<std::size_t>(bar)];
    detail::ChordSpec spec;
    spec.root_pc = chord.root_pc;
    spec.minor = chord.minor;
    // Target the next bar's root (its band-fit pitch) so the intermediate beats
    // walk stepwise toward it; the final bar holds toward its own root.
    const BarChord& next_chord =
        bar_chords[static_cast<std::size_t>(bar + 1 < bars ? bar + 1 : bar)];
    const int next_root = fitPcToBand(next_chord.root_pc, cursor, kBassBandLo, kBassBandHi);
    // Static harmony (next root == this bar's root in the band): the walk has
    // no direction, and "hold the cursor + repeat nudge" collapsed into a
    // two-tone root/third pendulum bar after bar, concentrating the
    // interval-bigram surface on (4|-4). Aim the intermediate beats at a
    // rotating walk contour above the bar root instead (2nd-3rd-5th ascending
    // on even bars, 5th-3rd-2nd descending on odd); every target still passes
    // through consonantChordTone below, so a contour tone that clashes with
    // the sounding upper voices degrades to the nearest consonant chord tone
    // exactly as before.
    const int bar_root_fit = fitPcToBand(chord.root_pc, cursor, kBassBandLo, kBassBandHi);
    const bool static_bar = (next_root == bar_root_fit);
    static constexpr int kStaticWalkDegrees[2][3] = {{1, 2, 4}, {4, 2, 1}};

    for (int beat = 0; beat < 4; ++beat) {
      const Tick beat_tick = barTick(bar) + static_cast<Tick>(beat) * kTicksPerBeat;
      const Tick prev_tick = beat_tick - kTicksPerBeat;
      theme_pitches.clear();
      motions.clear();
      registry.concurrentThemePitches(beat_tick, /*voice=*/2, theme_pitches);
      registry.concurrentMotions(prev_tick, beat_tick, /*voice=*/2, /*num_voices=*/3, motions);

      int pitch;
      if (beat == 0) {
        // Downbeat: the bar chord's root in the bass band. A walking bass states
        // the harmony's root on each downbeat (the BWV645 foundation); the root
        // is consonant with the upper chord-tone voices by construction, so it is
        // emitted directly rather than allowing a chord-tone substitution that
        // would weaken the harmonic anchor.
        pitch = fitPcToBand(chord.root_pc, cursor, kBassBandLo, kBassBandHi);
      } else {
        // Intermediate beat: step one diatonic degree from the cursor toward the
        // next bar's root (a passing tone), then pick the nearest consonant,
        // parallel-free diatonic tone to that step target. A static bar aims
        // at the rotating walk contour instead (see above).
        int step_target = cursor;
        if (static_bar) {
          const int degree = kStaticWalkDegrees[bar % 2][beat - 1];
          step_target = detail::scaleUp(bar_root_fit, degree, mode, &spec);
        } else if (next_root != cursor) {
          step_target = detail::melodicScaleStep(cursor, next_root - cursor, mode, &spec);
        }
        step_target = std::min(std::max(step_target, kBassBandLo), kBassBandHi);
        pitch = consonantChordTone(spec, /*voice=*/2, kBassBandLo, kBassBandHi, step_target,
                                   theme_pitches, line_prev, motions, mode, /*downbeat=*/false);
      }

      // Repeat nudge: a static harmony (repeated root) or a held passing tone
      // can repeat the previous pitch. Any OFF-BEAT repeat is displaced (the
      // reference corpus almost never repeats a pitch, so even a pair reads
      // as a stalled line): first to a diatonic step neighbour that
      // is consonant against every concurrently sounding upper voice (keeping
      // the walking surface stepwise), else to the chord tone above (an
      // arpeggiated walk, consonant by construction). Downbeats are exempt
      // (the root statement is the bar's harmonic anchor and must not be
      // displaced); the off-beat fills carry the variety.
      if (pitch == prev_pitch && beat != 0) {
        int alt = -1;
        for (int cand :
             {detail::scaleUp(pitch, 1, mode, &spec), detail::scaleDown(pitch, 1, mode, &spec)}) {
          if (cand >= kBassBandLo && cand <= kBassBandHi && bassCarriesUnder(cand, theme_pitches)) {
            alt = cand;
            break;
          }
        }
        if (alt < 0) {
          const int chord_tone = chordToneAbove(pitch, chord.root_pc, chord.minor);
          if (chord_tone <= kBassBandHi)
            alt = chord_tone;
        }
        if (alt >= 0)
          pitch = alt;
      }

      // Audible-grain parallel re-check: consonantChordTone (and the repeat
      // nudge above) judge motion at quarter grain, but the upper figuration
      // moves in eighths and sixteenths -- union-onset sampling pairs this
      // beat with the LAST onset before it, a motion the quarter-grain check
      // never sees. Sampling one sixteenth back reproduces that pair for any
      // texture whose smallest value is a sixteenth (a coarser line simply
      // sustains across the sample point). Re-judge the chosen tone at that
      // grain and displace to the nearest diatonic tone that is consonant
      // with the sounding uppers and parallel-free; the tone stands when no
      // such alternative exists within a fifth.
      if (beat != 0 && prev_pitch >= 0) {
        motions.clear();
        registry.concurrentMotions(beat_tick - kSixteenth, beat_tick, /*voice=*/2,
                                   /*num_voices=*/3, motions);
        auto bass_is_parallel = [&](int cand) {
          for (const ConcurrentMotion& motion : motions) {
            if (formsPerfectParallel(prev_pitch, cand, motion.prev, motion.curr))
              return true;
          }
          return false;
        };
        if (bass_is_parallel(pitch)) {
          auto admissible = [&](int cand) {
            if (cand < kBassBandLo || cand > kBassBandHi || cand == pitch || cand == prev_pitch ||
                !detail::inScale(cand, mode, &spec)) {
              return false;
            }
            return bassCarriesUnder(cand, theme_pitches) && !bass_is_parallel(cand);
          };
          for (int dist = 1; dist <= 7; ++dist) {
            bool placed = false;
            for (const int sgn : {-1, 1}) {
              const int cand = pitch + sgn * dist;
              if (admissible(cand)) {
                pitch = cand;
                placed = true;
                break;
              }
            }
            if (placed)
              break;
          }
        }
      }

      // Forward guard on the approach beat: the next bar's downbeat states the
      // chord root without substitution (the harmonic anchor) and the bass band
      // spans a single octave, so that root's register is determined too --
      // the only freedom in the (beat 3 -> next root) motion is the beat-3 tone
      // itself. The upper voices are final at this point, so the fault formed
      // against their motion into the bar head is already knowable; re-aim the
      // approach tone when it would lock one in. The root lands relative to the
      // approach tone (band fit follows the cursor), so the candidate's own
      // landing root is recomputed per try.
      if (beat == 3 && bar + 1 < bars && prev_pitch >= 0) {
        const Tick next_bar_tick = barTick(bar + 1);
        std::vector<ConcurrentMotion> fwd_motions;
        registry.concurrentMotions(next_bar_tick - kSixteenth, next_bar_tick, /*voice=*/2,
                                   /*num_voices=*/3, fwd_motions);
        // The set of fault classes a candidate forms across BOTH ends: the
        // motion into the beat itself and the motion from it into the bar head.
        // A set rather than the tree's severity rank, because the classes are
        // counted separately in this form's shipped surface and a displacement
        // that swapped one for another would trade a column, not lower one.
        auto faultClasses = [&](int cand) {
          const int landing = fitPcToBand(next_chord.root_pc, cand, kBassBandLo, kBassBandHi);
          unsigned classes = 0;
          for (const auto& [from, to, lines] :
               {std::tuple{prev_pitch, cand, &motions}, std::tuple{cand, landing, &fwd_motions}}) {
            for (const ConcurrentMotion& motion : *lines) {
              const PairFault fault = classifyPairFault(from, to, motion.prev, motion.curr);
              if (fault != PairFault::kNone)
                classes |= 1u << (static_cast<unsigned>(fault) - 1u);
            }
          }
          return classes;
        };
        // The reach is a sixth. The bass band is a single octave, so a tone
        // near either edge has clean answers only at the far edge, out of reach
        // of a fifth; a sixth is the widest leap a walking bass takes
        // idiomatically, and the ascending distance order means it is only ever
        // used once every smaller displacement has been refused.
        const unsigned standing = faultClasses(pitch);
        constexpr unsigned kStrictClass = 1u << (static_cast<unsigned>(PairFault::kStrict) - 1u);
        auto approachable = [&](int cand) {
          return cand >= kBassBandLo && cand <= kBassBandHi && detail::inScale(cand, mode, &spec) &&
                 bassCarriesUnder(cand, theme_pitches);
        };
        bool placed = false;
        if (standing != 0) {
          for (int dist = 1; dist <= 7 && !placed; ++dist) {
            for (const int sgn : {-1, 1}) {
              const int cand = pitch + sgn * dist;
              if (!approachable(cand))
                continue;
              // Strictly fewer faults, and never a class the standing tone did
              // not already form: the displacement can only empty columns, so
              // no fault this guard removes reappears as another. A standing
              // parallel must be the column that empties: the set is per class,
              // not per voice, so a candidate that keeps the class may only have
              // moved the parallel to another voice.
              const unsigned candidate = faultClasses(cand);
              if (candidate != standing && (candidate & ~standing) == 0u &&
                  (candidate & standing & kStrictClass) == 0u) {
                pitch = cand;
                placed = true;
                break;
              }
            }
          }
        }
        // A true parallel is the one column that may not survive for want of a
        // subset or of a consonance: any strict-free in-scale tone under the
        // uppers replaces it, a passing dissonance on this weak beat being the
        // smaller fault. Fewest dissonant uppers first, then the mildest
        // remaining classes, then the nearest.
        if (!placed && (standing & kStrictClass) != 0u) {
          int best = -1;
          std::pair<int, unsigned> best_key{0, 0u};
          for (int dist = 1; dist <= 7; ++dist) {
            for (const int sgn : {-1, 1}) {
              const int cand = pitch + sgn * dist;
              if (cand < kBassBandLo || cand > kBassBandHi || !detail::inScale(cand, mode, &spec))
                continue;
              int dissonant = 0;
              bool under = true;
              for (int upper : theme_pitches) {
                under = under && cand < upper;
                if (!rule_helpers::isConsonantAboveBass(static_cast<std::uint8_t>(upper),
                                                        static_cast<std::uint8_t>(cand)))
                  ++dissonant;
              }
              const unsigned candidate = faultClasses(cand);
              const std::pair<int, unsigned> key{dissonant, candidate};
              if (under && (candidate & kStrictClass) == 0u && (best < 0 || key < best_key)) {
                best = cand;
                best_key = key;
              }
            }
          }
          if (best >= 0)
            pitch = best;
        }
      }

      out_notes.push_back(materialNote(beat_tick, kQuarterDur, pitch));
      registry.record(beat_tick, /*voice=*/2, pitch, kQuarterDur);
      line_prev = pitch;
      prev_pitch = pitch;
      cursor = pitch;
    }
  }

  // Fill the weak beats. The anchors above are chord tones by construction, so
  // the line as it stands walks by thirds and fifths; beats two and four are
  // metrically weak and may leave the chord, which is what turns those thirds
  // into steps. Run as a second pass because the fill needs the anchor on BOTH
  // sides of the beat -- a passing tone that is not left by step is an
  // unprepared dissonance, not a fill -- and the anchor after it is not chosen
  // until the beat itself has been placed.
  //
  // A substitution that would lock in a perfect parallel against either
  // neighbouring arrival is refused and the chord tone stands: the fill is a
  // melodic preference and the parallel is the cardinal prohibition.
  const Tick weak_beats[2] = {kTicksPerBeat, 3 * kTicksPerBeat};
  std::vector<ConcurrentMotion> into_beat;
  std::vector<ConcurrentMotion> out_of_beat;
  for (std::size_t idx = 1; idx + 1 < out_notes.size(); ++idx) {
    const Tick position = out_notes[idx].start_tick % kTicksPerBar;
    if (position != weak_beats[0] && position != weak_beats[1])
      continue;
    const int before = static_cast<int>(out_notes[idx - 1].pitch);
    const int standing = static_cast<int>(out_notes[idx].pitch);
    const int after = static_cast<int>(out_notes[idx + 1].pitch);
    const BarChord& fill_chord = bar_chords[std::min(
        static_cast<std::size_t>(out_notes[idx].start_tick / kTicksPerBar), bar_chords.size() - 1)];
    const int fill = connectingBassTone(before, after, mode, spellingOf(fill_chord));
    if (fill < 0 || fill == standing)
      continue;
    const Tick beat_tick = out_notes[idx].start_tick;
    const Tick next_tick = out_notes[idx + 1].start_tick;
    registry.concurrentMotions(beat_tick - kSixteenth, beat_tick, /*voice=*/2, /*num_voices=*/3,
                               into_beat);
    registry.concurrentMotions(next_tick - kSixteenth, next_tick, /*voice=*/2, /*num_voices=*/3,
                               out_of_beat);
    if (worstPairFault(before, fill, into_beat) > worstPairFault(before, standing, into_beat))
      continue;
    if (worstPairFault(fill, after, out_of_beat) > worstPairFault(standing, after, out_of_beat))
      continue;
    out_notes[idx].pitch = static_cast<std::uint8_t>(fill);
  }
}

/// Whether `bar` is the bar before a phrase's last one, where a cadential suspension stands.
bool approachesPhraseEnd(int bar, int bars) {
  return bar == bars - 2 || (bar < bars - 2 && bar % kPhraseBars == kPhraseBars - 2);
}

/// @brief Which phrase ends of the piece are approached through a suspension.
///
/// Bach suspends into about one inner phrase end in five and only slightly more often into the
/// last, so both are drawn, per seed and phrase count. Most inner ends admit no legal figure, so
/// more are asked for than will carry one.
struct CadenceDraw {
  bool final_end = false;       ///< The last phrase end tries for a suspension.
  int inner_count = 0;          ///< Most inner phrase ends that may carry one.
  std::vector<int> inner_bars;  ///< Approach bars of all inner ends, in the order to try them.
};

CadenceDraw drawCadences(int bars, std::uint32_t seed) {
  // One inner end in six admits the figure at all; two asked for in five leave 17% carrying it.
  constexpr int kInnerDraws = 5;
  constexpr int kInnerDrawsTaken = 2;
  // About half the closes admit the figure, so three draws in seven leave it at under a quarter.
  constexpr int kFinalDraws = 7;
  constexpr int kFinalDrawsTaken = 3;
  const int phrases = (bars + kPhraseBars - 1) / kPhraseBars;
  const int inner_ends = phrases - 1;
  const auto choose = [&](int modulus, int slot) {
    return static_cast<int>(rng::seedChoice(seed, rng::SeedDecision::kChoraleCadenceSuspension,
                                            static_cast<std::uint32_t>(modulus),
                                            static_cast<std::uint32_t>(3 * phrases + slot)));
  };
  CadenceDraw draw;
  draw.final_end = choose(kFinalDraws, 2) < kFinalDrawsTaken;
  if (inner_ends < 1)
    return draw;
  draw.inner_count = (kInnerDrawsTaken * inner_ends + choose(kInnerDraws, 0)) / kInnerDraws;
  // Evenly spaced ends first, then the ends after each of them.
  const int first = choose(inner_ends, 1);
  const int spacing = inner_ends / std::max(draw.inner_count, 1);
  for (int step = 0; step < spacing; ++step) {
    for (int phrase = step; phrase < inner_ends; phrase += spacing)
      draw.inner_bars.push_back(((first + phrase) % inner_ends) * kPhraseBars + kPhraseBars - 2);
  }
  return draw;
}

/// @brief Whether an installed carrier passes the clauses a delayed resolution does, with the
///        cantus as it moves inside the hold and the bass as the carrier pins it.
bool readsAsSuspension(HarnessFixture& out, std::vector<MaterialNote>& pinned_bass,
                       const SuspensionPattern& pattern) {
  // The carrier replaces the top line; its way on after the resolution is planned apart.
  const std::vector<TextureVoice> texture = {
      {0, {}}, {1, {&out.material.cf_embellished}}, {2, {&pinned_bass}}};
  HeldToneFigure figure;
  figure.preparation_tick = pattern.preparation_tick;
  figure.suspension_tick = pattern.suspension_tick;
  figure.resolution_tick = pattern.resolution_tick;
  figure.end_tick = pattern.resolution_tick + kTicksPerBeat;
  figure.held_pitch = pattern.suspension_pitch;
  figure.resolution_pitch = pattern.resolution_pitch;
  return readHeldTone(out.harmony, texture, 0, figure, nullptr) == HeldToneReading::kSuspension;
}

/// @brief Whether `upper` sounds a perfect fourth, octaves aside, above `bass`; -1 is silence.
bool standsFourthAbove(int bass, int upper) {
  return bass >= 0 && upper > bass && (upper - bass) % interval::kOctave == interval::kPerfect4th;
}

/// @brief Whether `upper` stands a fourth above a bass that stays, and does not fall a step off it.
bool leavesFourthStanding(int bass, int bass_next, int upper, int upper_next) {
  const int fall = upper - upper_next;
  return standsFourthAbove(bass, upper) && bass_next == bass && fall != 1 && fall != 2;
}

/// @brief The three finished lines around one arrival, with trial tones in place of written ones.
struct ClosingWindow {
  static constexpr std::size_t kVoices = 3;
  std::array<std::vector<MaterialNote>, kVoices> lines;  ///< Figuration, cantus, bass; in order.

  int at(std::size_t voice, Tick tick) const { return soundingMaterialPitch(lines[voice], tick); }

  /// @brief Whether the tone struck at `tick` is reached and left by a step.
  bool passes(std::size_t voice, Tick tick) const {
    const std::vector<MaterialNote>& line = lines[voice];
    for (std::size_t index = 1; index + 1 < line.size(); ++index) {
      if (line[index].start_tick != tick)
        continue;
      const auto steps = [&](const MaterialNote& from, const MaterialNote& to) {
        const int size = std::abs(static_cast<int>(to.pitch) - static_cast<int>(from.pitch));
        return from.start_tick + from.duration == to.start_tick && size > 0 &&
               size <= interval::kMajor2nd;
      };
      return steps(line[index - 1], line[index]) && steps(line[index], line[index + 1]);
    }
    return false;
  }

  bool struck(std::size_t voice, Tick tick) const {
    return std::any_of(lines[voice].begin(), lines[voice].end(),
                       [&](const MaterialNote& note) { return note.start_tick == tick; });
  }

  static constexpr std::size_t kRanksPerBeat = 4;

  /// @brief The perfect-motion rank of every pair at every sixteenth of [from, to); then, for each
  ///        beat of it and each upper line, whether a fourth stands unresolved over a staying bass
  ///        and whether a dissonance is struck with the bass and neither tone passes.
  std::vector<int> faults(Tick from, Tick to) const {
    std::vector<int> ranks;
    for (Tick tick = from; tick < to; tick += kSixteenth) {
      for (std::size_t upper = 0; upper < kVoices; ++upper) {
        for (std::size_t lower = upper + 1; lower < kVoices; ++lower) {
          ranks.push_back(perfectMotionRank(at(upper, tick - kSixteenth), at(upper, tick),
                                            at(lower, tick - kSixteenth), at(lower, tick)));
        }
      }
    }
    for (Tick tick = from; tick < to; tick += kTicksPerBeat) {
      const int bass = at(2, tick);
      const bool bass_free = struck(2, tick) && !passes(2, tick);
      for (std::size_t upper = 0; upper < 2; ++upper) {
        const int tone = at(upper, tick);
        const bool stands = leavesFourthStanding(bass, at(2, tick + kTicksPerBeat), tone,
                                                 at(upper, tick + kTicksPerBeat));
        const bool clashes = bass_free && tone >= 0 && struck(upper, tick) &&
                             !passes(upper, tick) &&
                             !rule_helpers::isConsonantAboveBass(static_cast<std::uint8_t>(tone),
                                                                 static_cast<std::uint8_t>(bass));
        ranks.push_back(stands ? 1 : 0);
        ranks.push_back(clashes ? 1 : 0);
      }
    }
    return ranks;
  }
};

constexpr int kClosingBars = 7;  // The bars from the end that the close is made ready in.

/// @brief Where the last phrase end carries no figure, re-aim figuration and walking-bass tones of
///        the bars leading to it at beats reached by a perfect-motion fault, leaving a fourth over
///        a staying bass or striking a dissonance with it that neither tone passes through.
///
/// The tones free to move are those of the two motions the beat takes part in: the figuration's and
/// the bass's tone before it, on it and after it. The cantus, the bass of a bar head and every tone
/// of an installed figure stand. A trial makes the beat clean, leaves every other fault round it
/// as it was or gone, and widens no leap into or out of a moved tone; of those the one moving the
/// fewest tones is taken, then the one moving them least. The last two bars belong to the cadence.
/// @param readings Takes the moved tones of every trial read for faults, in order; may be null.
/// @return Whether the figuration strikes no dissonance with the bass on the beat before the last
///         phrase end, or that end carries its figure.
bool clearClosingArrivals(HarnessFixture& out, int bars, ClosingReadings* readings) {
  constexpr int kV0Floor = 60;
  std::vector<MaterialNote>& top = out.material.figuration_sections.front().notes;
  std::vector<MaterialNote>& bass = out.material.trio_voices.front().notes;
  const std::vector<SuspensionPattern>& figures = out.material.suspension_patterns;
  if (std::any_of(figures.begin(), figures.end(), [&](const SuspensionPattern& figure) {
        return figure.suspension_tick == barTick(bars - 2);
      }))
    return true;
  int top_highest = 0;
  for (const MaterialNote& note : top)
    top_highest = std::max(top_highest, static_cast<int>(note.pitch));
  // The figure sounds in place of the figuration up to its resumption. It pins the bass up to the
  // beat after its resolution, and as long as the resolution is held.
  const auto in_figure = [&](Tick tick, bool upper) {
    return std::any_of(figures.begin(), figures.end(), [&](const SuspensionPattern& figure) {
      return figure.preparation_tick <= tick &&
             tick < (upper ? figure.resume_tick
                           : std::max(figure.resolution_tick + kTicksPerBeat, figure.release_tick));
    });
  };

  // The lines as they stood, which every leap is measured against.
  const std::vector<MaterialNote> written_top = top;
  const std::vector<MaterialNote> written_bass = bass;

  // Beats without an answer since a tone last moved: asking more of one finds none either.
  std::vector<Tick> unanswered;
  const auto settle = [&](Tick beat, bool with_dissonance) {
    const auto near = [&](const MaterialNote& note) {
      return note.start_tick < beat + 2 * kTicksPerBar &&
             beat < note.start_tick + note.duration + 2 * kTicksPerBar;
    };
    ClosingWindow window;
    std::array<std::vector<MaterialNote*>, ClosingWindow::kVoices> sources;
    const auto read = [&](std::size_t voice, std::vector<MaterialNote>& notes) {
      for (MaterialNote& note : notes) {
        if (near(note) && (voice != 0 || !in_figure(note.start_tick, true))) {
          window.lines[voice].push_back(note);
          sources[voice].push_back(&note);
        }
      }
    };
    read(0, top);
    for (const MaterialNote& tone : carriedTones(figures)) {
      if (!near(tone))
        continue;
      std::vector<MaterialNote>& line = window.lines[0];
      const auto place = std::find_if(line.begin(), line.end(), [&](const MaterialNote& note) {
        return note.start_tick > tone.start_tick;
      });
      sources[0].insert(sources[0].begin() + (place - line.begin()), nullptr);
      line.insert(place, tone);
    }
    read(1, out.material.cf_embellished);
    read(2, bass);

    struct Free {
      std::size_t voice;
      std::size_t index;
      int written;
      std::vector<int> trials;  ///< Tones of the local scale the note may take instead.
    };
    std::vector<Free> free;
    Tick from = beat;
    Tick to = beat + kTicksPerBeat;
    for (const std::size_t voice : {std::size_t{0}, std::size_t{2}}) {
      const std::vector<MaterialNote>& line = window.lines[voice];
      for (std::size_t index = 0; index < line.size(); ++index) {
        const Tick start = line[index].start_tick;
        const Tick end = start + line[index].duration;
        const bool in_motion = (start < beat && end > beat - kSixteenth) ||
                               (start <= beat && end > beat) ||
                               (index > 0 && start > beat && line[index - 1].start_tick <= beat);
        const bool fixed = !in_motion || sources[voice][index] == nullptr || start < barTick(1) ||
                           start >= barTick(bars - 2) ||
                           (voice == 2 && (start % kTicksPerBar == 0 || in_figure(start, false)));
        if (fixed)
          continue;
        const int written = static_cast<int>(line[index].pitch);
        Free tone{voice, index, written, {}};
        const rule_helpers::KeyContext key = rule_helpers::keyAt(out.harmony, start);
        const Mode key_mode = key.is_minor ? Mode::Minor : Mode::Major;
        const detail::PcMask chord = rule_helpers::chordPcsAt(out.harmony, start);
        const int low = voice == 2 ? kBassBandLo : kV0Floor;
        const int high = voice == 2 ? kBassBandHi : top_highest;
        for (int pitch = low; pitch <= high; ++pitch) {
          const bool in_chord = ((chord >> (pitch % interval::kOctave)) & 1u) != 0u;
          const int cantus = window.at(1, start);
          const bool with_cantus =
              voice == 2 ? pitch < cantus &&
                               rule_helpers::isConsonantAboveBass(static_cast<std::uint8_t>(cantus),
                                                                  static_cast<std::uint8_t>(pitch))
                         : pitch > cantus && isConsonantPair(pitch, cantus);
          if (pitch != written && with_cantus &&
              detail::inSpelledScale(pitch, key.tonic_pc, key_mode, chord) &&
              (in_chord || start % kTicksPerBar != 0))
            tone.trials.push_back(pitch);
        }
        free.push_back(std::move(tone));
        from = std::min(from, start);
        to = std::max(to, end);
      }
    }
    // Every motion of those tones, and every beat one of them can leave a fourth on.
    from = from / kTicksPerBeat * kTicksPerBeat - kTicksPerBeat;
    to = (to + kTicksPerBeat - 1) / kTicksPerBeat * kTicksPerBeat + kTicksPerBeat;
    const std::vector<int> standing = window.faults(from, to);
    const std::size_t pairs = ClosingWindow::kVoices;
    const std::size_t motions = static_cast<std::size_t>((to - from) / kSixteenth) * pairs;
    const std::size_t site = static_cast<std::size_t>((beat - from) / kSixteenth) * pairs;
    const std::size_t beat_site =
        motions +
        static_cast<std::size_t>((beat - from) / kTicksPerBeat) * ClosingWindow::kRanksPerBeat;
    const auto clean = [&](const std::vector<int>& ranks) {
      const auto settled = [&](std::size_t first, std::size_t count) {
        return std::all_of(ranks.begin() + static_cast<std::ptrdiff_t>(first),
                           ranks.begin() + static_cast<std::ptrdiff_t>(first + count),
                           [](int rank) { return rank == 0; });
      };
      // Per upper line a standing fourth, then a struck dissonance.
      const bool resolved = ranks[beat_site] == 0 && ranks[beat_site + 2] == 0;
      const bool consonant = ranks[beat_site + 1] == 0 && ranks[beat_site + 3] == 0;
      return settled(site, pairs) && resolved && (consonant || !with_dissonance);
    };
    if (clean(standing))
      return true;
    const bool consonant_as_written = standing[beat_site + 1] == 0;
    if (std::find(unanswered.begin(), unanswered.end(), beat) != unanswered.end())
      return consonant_as_written;

    // A trial tone is carried by the cantus and the bass at every beat it sounds on.
    const auto sits = [&](const Free& tone) {
      const std::vector<MaterialNote>& line = window.lines[tone.voice];
      const MaterialNote& note = line[tone.index];
      const int pitch = static_cast<int>(note.pitch);
      const int cantus = window.at(1, note.start_tick);
      const int low = window.at(2, note.start_tick);
      if (tone.voice == 2)
        return bassCarriesUnder(pitch, {window.at(0, note.start_tick), cantus});
      const auto carried = [&](Tick tick) {
        const int below = window.at(2, tick);
        return isConsonantPair(pitch, window.at(1, tick)) &&
               rule_helpers::isConsonantAboveBass(static_cast<std::uint8_t>(pitch),
                                                  static_cast<std::uint8_t>(below));
      };
      if (pitch <= std::max(cantus, low) || !carried(note.start_tick))
        return false;
      for (Tick tick = note.start_tick + kTicksPerBeat; tick < note.start_tick + note.duration;
           tick += kTicksPerBeat) {
        if (!carried(tick))
          return false;
      }
      return true;
    };
    // No step into or out of a moved tone is a forbidden one or wider than it was written; a second
    // is no leap.
    const auto step_sings = [&](std::size_t voice, std::size_t next) {
      const auto written = [&](std::size_t index) {
        const MaterialNote* source = sources[voice][index];
        if (source == nullptr)
          return static_cast<int>(window.lines[voice][index].pitch);
        return static_cast<int>(
            voice == 0 ? written_top[static_cast<std::size_t>(source - top.data())].pitch
                       : written_bass[static_cast<std::size_t>(source - bass.data())].pitch);
      };
      const std::vector<MaterialNote>& line = window.lines[voice];
      if (next == 0 || next >= line.size())
        return true;
      const MaterialNote& before = line[next - 1];
      const MaterialNote& after = line[next];
      const int size = std::abs(static_cast<int>(after.pitch) - static_cast<int>(before.pitch));
      const int size_written = std::abs(written(next) - written(next - 1));
      return !rule_helpers::isForbiddenMelodicLeap(before.pitch, after.pitch, out.harmony,
                                                   before.start_tick, after.start_tick) &&
             size <= std::max(size_written, static_cast<int>(interval::kMajor2nd));
    };
    const auto sings = [&](const Free& tone) {
      return step_sings(tone.voice, tone.index) && step_sings(tone.voice, tone.index + 1);
    };
    // Whether a trial tone may stand whatever the later tones of `free` take: the lines before it
    // are settled, the figuration before the bass, and so is its next tone unless that one is free.
    const auto may_stand = [&](std::size_t place) {
      const Free& tone = free[place];
      const bool next_is_free = place + 1 < free.size() && free[place + 1].voice == tone.voice &&
                                free[place + 1].index == tone.index + 1;
      return step_sings(tone.voice, tone.index) &&
             (next_is_free || step_sings(tone.voice, tone.index + 1)) &&
             (tone.voice != 2 || sits(tone));
    };
    const auto distance = [&](const std::vector<Free>& moved) {
      int total = 0;
      for (const Free& tone : moved)
        total +=
            std::abs(static_cast<int>(window.lines[tone.voice][tone.index].pitch) - tone.written);
      return total;
    };

    std::vector<Free> moved;
    std::vector<Free> best;
    int best_cost = -1;
    const auto search = [&](const auto& self, std::size_t next, std::size_t wanted) -> void {
      if (moved.size() == wanted) {
        const int cost = distance(moved);
        if ((best_cost >= 0 && cost >= best_cost) ||
            !std::all_of(moved.begin(), moved.end(), sings) ||
            !std::all_of(moved.begin(), moved.end(), sits))
          return;
        if (readings != nullptr) {
          std::vector<int>& reading = readings->emplace_back();
          for (const Free& tone : moved)
            reading.push_back(static_cast<int>(window.lines[tone.voice][tone.index].pitch));
        }
        const std::vector<int> ranks = window.faults(from, to);
        for (std::size_t index = 0; index < ranks.size(); ++index) {
          if (ranks[index] != 0 && ranks[index] != standing[index])
            return;
        }
        if (!clean(ranks))
          return;
        best_cost = cost;
        best = moved;
        for (Free& tone : best)
          tone.written = static_cast<int>(window.lines[tone.voice][tone.index].pitch);
        return;
      }
      for (std::size_t index = next; index < free.size(); ++index) {
        const Free& tone = free[index];
        moved.push_back(tone);
        for (const int pitch : tone.trials) {
          window.lines[tone.voice][tone.index].pitch = static_cast<std::uint8_t>(pitch);
          if (may_stand(index))
            self(self, index + 1, wanted);
        }
        window.lines[tone.voice][tone.index].pitch = static_cast<std::uint8_t>(tone.written);
        moved.pop_back();
      }
    };
    for (std::size_t wanted = 1; wanted <= free.size() && best.empty(); ++wanted)
      search(search, 0, wanted);
    if (best.empty()) {
      unanswered.push_back(beat);
      return consonant_as_written;
    }
    unanswered.clear();
    for (const Free& tone : best)
      sources[tone.voice][tone.index]->pitch = static_cast<std::uint8_t>(tone.written);
    return true;
  };

  // From the beat before the one that would prepare a figure in the first of these bars.
  const Tick first = barTick(std::max(2, bars - kClosingBars)) - 2 * kTicksPerBeat;
  // The motions and the standing fourths first: a struck dissonance yields its tones to them.
  bool last_beat_consonant = true;
  for (const bool with_dissonance : {false, true}) {
    for (Tick beat = first; beat < barTick(bars - 2); beat += kTicksPerBeat)
      last_beat_consonant = settle(beat, with_dissonance);
  }
  return last_beat_consonant;
}

/// @brief Hold steps of the figuration and the walking bass over strong beats as declared
///        suspensions.
///
/// Runs on the finished texture, one hold per beat. The cantus never moves, the bass is held
/// over the half bar only, and the first and last bars offer no site. A bar approaching a
/// phrase end offers none either, so the cadence draw alone decides which ends carry one.
void declareChoraleDelays(HarnessFixture& out, int bars, std::uint32_t seed) {
  std::vector<SuspensionPattern>& declared = out.material.suspension_patterns;
  std::vector<MaterialNote> carried = carriedTones(declared);
  const std::vector<TextureVoice> texture = {
      {0, {&carried, &out.material.figuration_sections.front().notes}},
      {1, {&out.material.cf_embellished}},
      {2, {&out.material.trio_voices.front().notes}}};
  constexpr std::size_t kFigurationLine = 0;
  constexpr std::size_t kBassLine = 2;
  const std::vector<MaterialNote>& top_line = out.material.figuration_sections.front().notes;
  for (int bar = 1; bar + 1 < bars; ++bar) {
    if (approachesPhraseEnd(bar, bars))
      continue;
    for (const Tick offset : {Tick{0}, static_cast<Tick>(kHalf)}) {
      const Tick beat = barTick(bar) + offset;
      std::vector<DelayedResolutionSite> members;
      for (const std::size_t held : {kFigurationLine, kBassLine}) {
        DelayedResolutionSite site;
        if ((held == kBassLine && offset == 0) ||
            !admitDelayedResolution(out.voice_plan, out.harmony, texture, held, beat, &site) ||
            overlapsDeclaredSuspension(declared, site.pattern))
          continue;
        // A bass held under a fourth would leave it standing.
        const int held_tone = static_cast<int>(site.pattern.suspension_pitch);
        if (held == kBassLine &&
            (standsFourthAbove(held_tone,
                               soundingMaterialPitch(out.material.cf_embellished, beat)) ||
             standsFourthAbove(held_tone, soundingTopPitch(carried, top_line, beat))))
          continue;
        members.push_back(site);
      }
      if (members.empty())
        continue;
      const auto count = static_cast<std::uint32_t>(members.size());
      const std::uint32_t taken =
          (rng::seedChoice(seed, rng::SeedDecision::kChoraleDelayedResolution, count) +
           static_cast<std::uint32_t>(bar)) %
          count;
      holdOverStrongBeat(members[taken]);
      declared.push_back(members[taken].pattern);
    }
  }
}

HarnessFixture buildChorale(const ResolvedRequest& req, ClosingReadings* closing_readings) {
  HarnessFixture out;
  const int bars = static_cast<int>(req.bars);
  const Mode mode = req.mode;
  const int offset = static_cast<int>(req.seed % 4u);
  const detail::CharacterProfile& profile = detail::characterProfile(req.character);

  // Cantus firmus skeleton (immutable, one tone per bar, sized to `bars`).
  const std::vector<MaterialNote> skeleton = buildCfSkeleton(bars, req.seed, mode);

  // Per-bar harmony harmonizing the CF tone (CF tone is a chord tone of its bar
  // chord). Drives both the figuration downbeat anchor and the CF consonance.
  out.harmony.tonic_pc = 0;
  out.harmony.is_minor = (mode == Mode::Minor);
  std::vector<BarChord> bar_chords;
  bar_chords.reserve(static_cast<std::size_t>(bars));
  const bool picardy = electsPicardy(mode, req.seed);
  for (int bar = 0; bar < bars; ++bar) {
    BarChord chord = chordForCfTone(skeleton[static_cast<std::size_t>(bar)].pitch, mode);
    if (bar == bars - 1) {
      // The structural cantus and bass both resolve to C.  Make the cadence
      // an actual tonic triad by declaring its quality explicitly; minor
      // pieces use the deterministic Picardy policy shared by other forms.
      chord = {0, mode == Mode::Minor && !picardy};
    }
    bar_chords.push_back(chord);
    ChordEvent ce;
    ce.start_tick = barTick(bar);
    ce.root_pc = chord.root_pc;
    ce.quality = chord.minor ? ChordQuality::Minor : ChordQuality::Major;
    out.harmony.chords.push_back(ce);
  }
  stampPicardyClose(out.harmony, mode, req.seed);

  // Immutable skeleton material (one whole note per bar). cantus_firmus_immutable
  // reads this vector for the per-bar downbeat lookup.
  out.material.cantus_firmus = skeleton;

  // Embellished CF: each bar opens on the skeleton tone (downbeat == skeleton,
  // per the rule), held as a half note over beats 0-1. Beats 2 and 3 land on
  // CHORD TONES of the bar's triad -- so the two sampled second-half beats stay
  // consonant against the figuration above (which is itself a chord-tone wave) --
  // and any stepwise decoration is confined to the off-beat eighths, which the
  // per-beat scorer never samples. Embellishment density rises with the bar's arc
  // density tier plus the character ornament density: a low-activity bar walks two
  // plain quarter chord tones; a high-activity bar fills the off-beats with
  // stepwise passing eighths between those chord-tone beats.
  //
  // Pick the chord tone nearest a target pitch (a neighbour of the skeleton tone),
  // keeping the embellishment melodically close to the structural tone.
  auto nearestChordTone = [&](int target, const BarChord& chord) -> int {
    int up = target;
    while (!isChordTone(up, chord.root_pc, chord.minor))
      ++up;
    int down = target;
    while (!isChordTone(down, chord.root_pc, chord.minor))
      --down;
    return (up - target) <= (target - down) ? up : down;
  };
  // One diatonic step from `from` toward `to` (stepwise off-beat passing tone),
  // spelled under the chord of the bar it sounds in.
  auto stepToward = [&](int from, int to, const BarChord& chord) -> int {
    if (to == from)
      return from;
    const detail::ChordSpec harmony = spellingOf(chord);
    return detail::melodicScaleStep(from, to - from, mode, &harmony);
  };

  // V0 figuration: one FigurationSection covering all `bars` bars, a
  // predominantly-stepwise scalar wave riding ABOVE the CF. Density follows the
  // arc (eighths in calm cycles, sixteenths into the climax) and the register
  // lifts with the arc register shift; Noble figuration prefers a denser dotted
  // feel realized as the sixteenth subdivision. Each bar's downbeat snaps to a
  // chord tone, so figuration_harmonic_consistency stays clean. Built BEFORE the
  // CF embellishment so a run-breaking CF substitution can be checked consonant
  // and parallel-free against the concurrently sounding figuration.
  const int cycle_count = static_cast<int>(req.cycle_count);
  FigurationSection fig;
  fig.voice = 0;
  fig.start_tick = 0;
  fig.end_tick = barTick(bars);
  for (int bar = 0; bar < bars; ++bar) {
    const int cycle = cycle_count > 0 ? (bar * cycle_count) / bars : 0;
    const ArcPoint point = req.arc(static_cast<std::size_t>(cycle));
    int notes_per_beat = notesPerBeatFor(point, profile.density_bias);
    if (profile.prefer_dotted)
      notes_per_beat = 4;  // Noble: a busier, dotted-feel running figuration.
    // Register base stays at C4 (60) plus the arc register lift, comfortably
    // above the C3-region cantus firmus. A bar whose figure would climb past
    // the manual compass is rebuilt with its lift lowered by the overshoot.
    int register_base = 60 + static_cast<int>(point.register_shift);
    const std::size_t bar_begin = fig.notes.size();
    const BarChord& chord = bar_chords[static_cast<std::size_t>(bar)];
    const detail::ChordSpec harmony = spellingOf(chord);
    // Pattern rotation per 4-bar cycle: the anchored scalar wave alternates
    // with the figura corta cell (eighth + two sixteenths per beat -- the
    // dotted-feel chorale figuration idiom), so consecutive cycles trace
    // distinct accompaniment figures over the unchanged cantus firmus. The
    // climax cycle is a design value and keeps the densest wave; the cycle
    // holding the piece's mid-boundary bar always takes the corta figure so
    // the mid sub-cadence carries ornament-eligible long notes regardless of
    // the seed's rotation parity.
    const int mid_boundary_bar = bars >= 8 ? ((bars / 2) / 4) * 4 - 1 : -1;
    const bool mid_cycle = mid_boundary_bar >= 0 && (bar / 4) == (mid_boundary_bar / 4);
    const bool corta = !point.is_climax &&
                       ((((req.seed + static_cast<std::uint32_t>(bar / 4)) % 2) == 1) || mid_cycle);
    // The figure's floor is the embellishment ceiling of the cantus below it,
    // so the drop stops at the unlifted base.
    for (;;) {
      if (corta) {
        const int corta_figure =
            static_cast<int>((req.seed + req.seed / 4u + static_cast<std::uint32_t>(bar)) % 4u);
        appendFiguraCortaBar(
            fig.notes, bar,
            snapUpToChordTone(detail::scaleUp(register_base, offset, mode, &harmony), chord.root_pc,
                              chord.minor),
            detail::ChordSpec{chord.root_pc, chord.minor}, mode, corta_figure,
            profile.prefer_dotted);
      } else if (notes_per_beat == 1) {
        // The quarter tier has no fill between its anchors, so it walks a
        // stepwise line instead of the anchored contours. The draw is rotated
        // by the bar so neighbouring quarter bars step through the set.
        const int start = snapUpToChordTone(detail::scaleUp(register_base, offset, mode, &harmony),
                                            chord.root_pc, chord.minor);
        const std::vector<std::array<int, 4>> members =
            quarterLineMembers(start, kV1EmbellishCeiling, chord, mode);
        // Never empty: start, step up, back, third up always qualifies.
        const auto count = static_cast<std::uint32_t>(members.size());
        const std::uint32_t pick =
            (rng::seedChoice(req.seed, rng::SeedDecision::kChoraleQuarterContour, count) +
             static_cast<std::uint32_t>(bar)) %
            count;
        const std::array<int, 4>& line = members[pick];
        for (int beat = 0; beat < 4; ++beat) {
          fig.notes.push_back(materialNote(barTick(bar) + static_cast<Tick>(beat) * kTicksPerBeat,
                                           kQuarterDur, line[static_cast<std::size_t>(beat)]));
        }
      } else {
        // Anchor-contour rotation, phased by the seed so the same section plan
        // lays the contours over different bars across seeds. The phase folds in
        // seed/4 as well: every other seed input here is mod-4 (register offset,
        // corta parity), so without it seeds congruent mod 4 produced identical
        // chorale preludes.
        const int figure =
            static_cast<int>((req.seed + req.seed / 4u + static_cast<std::uint32_t>(bar)) % 4u);
        // Sixteenth-tier bars open with the leap-and-fill cell (ascending-sixth
        // leap, stepwise descent): the contour windows' stepwise fills alone
        // leave the ascending-sixth interval bins -- a fixture of the chorale
        // figuration idiom -- almost empty.
        appendFigurationBar(fig, bar, chord, mode, notes_per_beat, register_base, offset, figure,
                            /*leap_fill=*/notes_per_beat == 4);
      }
      int bar_top = 0;
      for (std::size_t idx = bar_begin; idx < fig.notes.size(); ++idx)
        bar_top = std::max(bar_top, static_cast<int>(fig.notes[idx].pitch));
      const int overshoot = bar_top - static_cast<int>(organ_range::kManualHigh);
      if (overshoot <= 0 || register_base <= kV1EmbellishCeiling)
        break;
      register_base = std::max(register_base - overshoot, kV1EmbellishCeiling);
      fig.notes.resize(bar_begin);
    }
  }

  // Cadential landing on the figuration: the running line stops with an
  // eighth-note approach into a held pre-final tone (the cadential trill
  // site), then a whole-note third over the CF's closing tonic. The CF's
  // penultimate-bar chord harmonizes whatever degree the tune walks there, so
  // the pre-final tone is chosen for consonance: the step above the tonic (the
  // 2nd-degree trill) when the penultimate chord supports it, else the leading
  // tone, else the tonic itself (an anticipation). The approach downbeat snaps
  // to a chord tone (the figuration downbeat rule reads the bar head).
  {
    constexpr int kFigTonic = 72;  // C5: the figuration's closing register.
    const int closing_third = kFigTonic + ((mode == Mode::Minor && !picardy) ? 3 : 4);
    const BarChord& penult = bar_chords[static_cast<std::size_t>(bars - 2)];
    const detail::ChordSpec penult_spec{penult.root_pc, penult.minor};
    const int third = penult.minor ? 3 : 4;
    const int triad_pc[3] = {penult.root_pc % 12, (penult.root_pc + third) % 12,
                             (penult.root_pc + 7) % 12};
    auto consonant_with_penult = [&](int pitch) {
      for (int tone : triad_pc) {
        if (!isConsonantIc(pitch - tone))
          return false;
      }
      return true;
    };
    int prefinal = kFigTonic;  // anticipation fallback.
    const int step_above = detail::scaleUp(kFigTonic, 1, mode, &penult_spec);
    if (consonant_with_penult(step_above)) {
      prefinal = step_above;
    } else if (consonant_with_penult(kFigTonic - 1)) {
      prefinal = kFigTonic - 1;  // raised leading tone (B natural in minor too).
    }
    appendCadentialLanding(fig.notes, barTick(bars - 2), kTicksPerBar, prefinal, closing_third,
                           mode,
                           /*band_lo=*/62, &penult_spec, /*prefer_descending=*/false,
                           /*lift_ceiling=*/organ_range::kManualHigh);
    // The last beat sounds the declared dominant seventh. A held tonic
    // anticipation steps up to the 2nd there, on its way to the closing third.
    if (prefinal % 12 == 0) {
      const Tick approach_tick = barTick(bars - 1) - kQuarterDur;
      for (std::size_t idx = 0; idx < fig.notes.size(); ++idx) {
        MaterialNote& note = fig.notes[idx];
        if (note.start_tick < approach_tick && note.start_tick + note.duration > approach_tick &&
            static_cast<int>(note.pitch) % 12 == 0) {
          const int second = static_cast<int>(note.pitch) + 2;
          note.duration = approach_tick - note.start_tick;
          fig.notes.insert(fig.notes.begin() + static_cast<std::ptrdiff_t>(idx + 1),
                           materialNote(approach_tick, kQuarterDur, second));
          break;
        }
      }
    }
  }

  // V0 figuration registry for the embellishment loop's run-break consonance
  // check. (V2 is selected AFTER this loop against a registry pre-loaded with
  // V0+V1, so the bass adapts to whatever the CF substitutes settle on.)
  ThemeToneRegistry fig_registry;
  for (const MaterialNote& note : fig.notes)
    fig_registry.record(note.start_tick, /*voice=*/0, static_cast<int>(note.pitch), note.duration);

  // The maximum allowed run of identical V1 pitches. The texture gate caps
  // repeated runs at four, so a fourth consecutive identical pitch is displaced
  // to a consonant diatonic neighbour. Tracked across the whole V1 line (the
  // half-note skeleton tone plus the beat-2/beat-3 chord tones), so same-degree
  // adjacent bars no longer chain a plain `tone,tone,tone` figure into a long run.
  constexpr int kMaxV1Run = 4;
  int v1_prev = -1;  // previous sounding V1 pitch.
  int v1_run = 0;    // length of the current identical-pitch run (1-based).

  // Track a V1 pitch as it is emitted, returning a (possibly substituted) pitch
  // whose addition does not extend an identical-pitch run past kMaxV1Run. When
  // the candidate would be the kMaxV1Run-th identical pitch, it is displaced to
  // the nearest consonant, parallel-free diatonic NEIGHBOUR (upper preferred,
  // then lower) of the candidate. The substitute is a step away from the
  // structural tone and resolves back on the following beat, the standard chorale
  // embellishment vocabulary. The downbeat skeleton tone is never passed here, so
  // the immutable bar-head pitch is preserved.
  auto breakRun = [&](int cand, const BarChord& chord, Tick onset) -> int {
    const bool repeats = (cand == v1_prev);
    int chosen = cand;
    if (repeats && v1_run + 1 >= kMaxV1Run) {
      // Concurrent V0 figuration pitch at this onset (for consonance / parallels).
      const int fig_now = fig_registry.soundingPitchInVoice(/*voice=*/0, onset);
      const int fig_prev = fig_registry.soundingPitchInVoice(/*voice=*/0, onset - kQuarterDur);
      // Candidate neighbours: a whole/half step up, then down, staying diatonic.
      const detail::ChordSpec harmony = spellingOf(chord);
      const int up = detail::melodicScaleStep(cand, 1, mode, &harmony);
      const int down = detail::melodicScaleStep(cand, -1, mode, &harmony);
      for (int neighbour : {up, down}) {
        // Stay inside the V1 register window (see the departure picks).
        if (neighbour == cand || neighbour <= kBassBandHi || neighbour > kV1EmbellishCeiling)
          continue;
        if (fig_now >= 0 && !isConsonantPair(neighbour, fig_now))
          continue;
        if (fig_now >= 0 && formsPerfectParallel(v1_prev, neighbour, fig_prev, fig_now))
          continue;
        chosen = neighbour;
        break;
      }
      // Keep the substitute a real chord-bracketed neighbour: if neither neighbour
      // is admissible, fall back to a chord tone above so the beat stays consonant
      // (unless that would breach the embellishment ceiling -- then the repeat
      // stands rather than crossing into the V0 register).
      if (chosen == cand) {
        const int chord_tone = chordToneAbove(cand, chord.root_pc, chord.minor);
        if (chord_tone <= kV1EmbellishCeiling)
          chosen = chord_tone;
      }
    }
    v1_run = (chosen == v1_prev) ? v1_run + 1 : 1;
    v1_prev = chosen;
    return chosen;
  };

  // Parallel guard for the embellishment's chord-tone beats. The beat-2 /
  // beat-3 tones are chosen from the bar chord alone, but the V0 figuration
  // is already final, so a chord tone that moves with V0 into a perfect
  // class is knowable at emission time. Re-judge the candidate against V0 at
  // both grains the union-onset sampler can pair this beat with (the eighth
  // before it when the figuration is dense, the quarter otherwise) and
  // displace to the nearest tone of the bar chord that clears the parallel
  // and stays consonant; the candidate stands when no alternative exists.
  auto guardV1Parallel = [&](int cand, Tick onset, const BarChord& chord) -> int {
    if (v1_prev < 0)
      return cand;
    const int fig_now = fig_registry.soundingPitchInVoice(/*voice=*/0, onset);
    if (fig_now < 0)
      return cand;
    auto parallel_with_fig = [&](int p) {
      for (const Tick grain : {kSixteenth, kEighth, kQuarterDur}) {
        const int fig_prev = fig_registry.soundingPitchInVoice(/*voice=*/0, onset - grain);
        if (fig_prev >= 0 && formsPerfectParallel(v1_prev, p, fig_prev, fig_now))
          return true;
      }
      return false;
    };
    if (!parallel_with_fig(cand))
      return cand;
    const int third_pc = (chord.root_pc + (chord.minor ? 3 : 4)) % 12;
    const int fifth_pc = (chord.root_pc + 7) % 12;
    auto is_chord_pc = [&](int p) {
      const int pc = ((p % 12) + 12) % 12;
      return pc == chord.root_pc || pc == third_pc || pc == fifth_pc;
    };
    for (int dist = 1; dist <= 7; ++dist) {
      for (const int sgn : {1, -1}) {
        const int alt = cand + sgn * dist;
        // Stay clear of the walking-bass band below (the bass needs room to
        // sit strictly under the CF line) and of the V0 figuration floor
        // above (an alternative past the embellishment ceiling sits over
        // V0's low fill tones).
        if (alt <= kBassBandHi || alt > kV1EmbellishCeiling || alt == v1_prev || !is_chord_pc(alt))
          continue;
        if (!isConsonantPair(alt, fig_now) || parallel_with_fig(alt))
          continue;
        return alt;
      }
    }
    return cand;
  };

  // The passing eighths between the chord-tone beats carry no guard of their
  // own: guardV1Parallel substitutes chord tones only, which a passing tone is
  // by definition not obliged to be, so it has nothing admissible to offer here.
  // Left unguarded these eighths step in parallel with the figuration above
  // whenever the two lines happen to move the same way, which is often. The
  // escape ranks the same way every displacement in this tree does, over a
  // diatonic candidate set, and keeps the oblique repeat in reserve as the last
  // resort -- a repeated tone cannot form a parallel with anything, which is
  // exactly why it is worth holding back for the case where nothing else is
  // clean.
  auto guardV1Passing = [&](int cand, Tick onset, int from) -> int {
    if (from < 0)
      return cand;
    const int fig_now = fig_registry.soundingPitchInVoice(/*voice=*/0, onset);
    if (fig_now < 0)
      return cand;
    auto rank = [&](int pitch) {
      int worst = 0;
      for (const Tick grain : {kSixteenth, kEighth, kQuarterDur}) {
        const int fig_prev = fig_registry.soundingPitchInVoice(/*voice=*/0, onset - grain);
        if (fig_prev < 0)
          continue;
        if (formsPerfectParallel(from, pitch, fig_prev, fig_now))
          return 3;
        if (formsAntiParallelPerfect(from, pitch, fig_prev, fig_now))
          worst = std::max(worst, 2);
        else if (formsBattuta(from, pitch, fig_prev, fig_now))
          worst = std::max(worst, 1);
      }
      return worst;
    };
    const int cand_rank = rank(cand);
    if (cand_rank == 0)
      return cand;
    const int cand_consonant = isConsonantPair(cand, fig_now);
    const detail::ChordSpec harmony = spellingOf(bar_chords[std::min(
        static_cast<std::size_t>(onset / kTicksPerBar), bar_chords.size() - 1)]);
    const int alternatives[] = {
        detail::scaleUp(from, 1, mode, &harmony), detail::scaleDown(from, 1, mode, &harmony),
        detail::scaleUp(from, 2, mode, &harmony), detail::scaleDown(from, 2, mode, &harmony), from};
    for (int accept = 0; accept < cand_rank; ++accept) {
      for (const int alt : alternatives) {
        if (alt == cand || alt <= kBassBandHi || alt > kV1EmbellishCeiling)
          continue;
        if (cand_consonant && !isConsonantPair(alt, fig_now))
          continue;
        if (rank(alt) <= accept)
          return alt;
      }
    }
    return cand;
  };

  // A passing tone or neighbour on the bar's last quarter, stepping from `from` into the next
  // skeleton tone `head`; -1 when none stays in the V1 window, avoids a falling leading tone
  // and clears the passing-tone guard. The seed draws the side when both neighbours are clean.
  // Plain bars whose last quarter can step into the next head: the index of that quarter in
  // the cantus line and the step tone. Applied once the bass is final.
  std::vector<std::pair<std::size_t, int>> last_quarter_steps;
  auto stepIntoHead = [&](int from, int head, Tick onset, int bar_index) -> int {
    const BarChord& chord = bar_chords[static_cast<std::size_t>(bar_index)];
    auto clean = [&](int mid) {
      const bool falling_leading_tone = ((mid % 12) + 12) % 12 == 11 && head < mid;
      return mid != from && mid != head && std::abs(mid - from) <= 2 && std::abs(head - mid) <= 2 &&
             mid > kBassBandHi && mid <= kV1EmbellishCeiling && !falling_leading_tone &&
             guardV1Passing(mid, onset, from) == mid;
    };
    const int gap = std::abs(head - from);
    if (gap >= 3 && gap <= 4) {
      const int mid = stepToward(from, head, chord);
      return clean(mid) ? mid : -1;
    }
    if (gap != 0)
      return -1;
    const int upper = stepToward(from, from + 2, chord);
    const int lower = stepToward(from, from - 2, chord);
    const bool upper_clean = clean(upper);
    const bool lower_clean = clean(lower);
    if (upper_clean && lower_clean)
      return rng::seedChoice(req.seed, rng::SeedDecision::kChoraleNeighbourSide, 2,
                             static_cast<std::uint32_t>(bar_index)) == 0
                 ? upper
                 : lower;
    return upper_clean ? upper : (lower_clean ? lower : -1);
  };

  for (int bar = 0; bar < bars; ++bar) {
    const int tone = skeleton[static_cast<std::size_t>(bar)].pitch;
    const BarChord& chord = bar_chords[static_cast<std::size_t>(bar)];
    const detail::ChordSpec bar_spelling = spellingOf(chord);
    const Tick base = barTick(bar);
    // Arc density for the cycle this bar belongs to, biased by the character's
    // ornament density. A denser bar fills the off-beats with passing eighths.
    const int cycle = cycle_count > 0 ? (bar * cycle_count) / bars : 0;
    const ArcPoint point = req.arc(static_cast<std::size_t>(cycle));
    const int activity =
        static_cast<int>(point.density_tier) + static_cast<int>(profile.ornament_density);

    // Beat 2 / beat 3 chord-tone targets, rotating the departure figure per
    // bar: the third-up-and-return (the chord tone strictly above the skeleton
    // tone, resolving back), a fifth departure falling to the third, or a
    // fifth departure returning home. All picks are chord tones, so the
    // sampled beats stay consonant, and every variant ends the bar low (a bar
    // ending high forces a wide descent into the next skeleton tone that
    // lines up with the other voices' downbeat descents into same-direction
    // perfect arrivals); a single figure repeated every bar stamped the
    // third-pendulum interval bigram into a tenth of the line. (A
    // nearest-tone pick for beat 2 ties back to the skeleton tone itself,
    // which flattens the bar into a tone,tone,tone repeated-note figure.)
    // Every pick is lifted clear of the walking-bass band: the embellishment
    // orbits the CF in the C3 region, and a tone at or below B2 leaves the
    // bass (whose own band tops out there) no room to sit strictly below.
    auto liftAboveBassBand = [&](int t) {
      while (t <= kBassBandHi)
        t = chordToneAbove(t, chord.root_pc, chord.minor);
      return t;
    };
    const int above1 = liftAboveBassBand(chordToneAbove(tone, chord.root_pc, chord.minor));
    const int above2 = chordToneAbove(above1, chord.root_pc, chord.minor);
    // The fifth departure must also respect the V1 embellishment ceiling
    // (the V0 figuration's register floor): a climb past it would sit above
    // V0's low fill tones -- a voice crossing. When the fifth has no room,
    // the bar falls back to the third-up-and-return.
    const bool fifth_fits = above2 <= kV1EmbellishCeiling;
    const int departure =
        fifth_fits
            ? static_cast<int>((req.seed + req.seed / 4u + static_cast<std::uint32_t>(bar)) % 3u)
            : 0;
    const int beat2 = (departure == 0) ? above1 : above2;
    const int beat3 = (departure == 1) ? above1 : liftAboveBassBand(nearestChordTone(tone, chord));

    // The final bar holds the closing tonic as one whole note: the CF joins
    // the held final chord instead of walking chord-tone quarters through the
    // close (the bar-head skeleton tone is unchanged).
    if (bar == bars - 1) {
      out.material.cf_embellished.push_back(materialNote(base, kTicksPerBar, tone));
      v1_run = (tone == v1_prev) ? v1_run + 1 : 1;
      v1_prev = tone;
      continue;
    }

    // Downbeat skeleton tone, held as a half note (beats 0-1). The skeleton tone
    // is immutable, so it is never substituted; it still advances the run tracker
    // so a chain that continues through the bar head is counted.
    out.material.cf_embellished.push_back(materialNote(base, kHalf, tone));
    v1_run = (tone == v1_prev) ? v1_run + 1 : 1;
    v1_prev = tone;
    if (activity >= 3) {
      // Dense: chord-tone beats with a stepwise passing eighth on each off-beat.
      // The stepwise off-beats already break repetition; the run-break guard on
      // the two chord-tone beats keeps a long static figure from chaining.
      const int b2 = breakRun(guardV1Parallel(beat2, base + kHalf, chord), chord, base + kHalf);
      const int off2 = guardV1Passing(stepToward(b2, beat3, chord), base + kHalf + kEighth, b2);
      out.material.cf_embellished.push_back(materialNote(base + kHalf, kEighth, b2));
      out.material.cf_embellished.push_back(materialNote(base + kHalf + kEighth, kEighth, off2));
      // The passing eighth advances the run tracker so the next beat sees it.
      v1_run = (off2 == v1_prev) ? v1_run + 1 : 1;
      v1_prev = off2;
      const int b3 = breakRun(guardV1Parallel(beat3, base + kHalf + 2 * kEighth, chord), chord,
                              base + kHalf + 2 * kEighth);
      // The final passing eighth leads into the NEXT bar's skeleton tone; when
      // the next bar repeats this bar's degree it becomes an upper-neighbour
      // return instead (stepping "toward" the tone we already sit on would
      // just repeat the pitch).
      const int next_tone =
          (bar + 1 < bars) ? static_cast<int>(skeleton[static_cast<std::size_t>(bar + 1)].pitch)
                           : tone;
      int off3 = stepToward(b3, next_tone, chord);
      if (off3 == b3)
        off3 = detail::scaleUp(b3, 1, mode, &bar_spelling);
      off3 = guardV1Passing(off3, base + kHalf + 3 * kEighth, b3);
      out.material.cf_embellished.push_back(materialNote(base + kHalf + 2 * kEighth, kEighth, b3));
      out.material.cf_embellished.push_back(
          materialNote(base + kHalf + 3 * kEighth, kEighth, off3));
      v1_run = (off3 == v1_prev) ? v1_run + 1 : 1;
      v1_prev = off3;
    } else {
      // Plain: a quarter chord tone on beat 2, run-break guarded so a same-degree run never
      // exceeds four identical pitches, and a guarded chord tone on beat 3. Where a clean passing
      // tone or neighbour leads into the next skeleton tone it is held for beat 3 until the bass
      // is final; the dominant approach owns the penultimate bar's beat 3.
      const int b2 = breakRun(guardV1Parallel(beat2, base + kHalf, chord), chord, base + kHalf);
      out.material.cf_embellished.push_back(materialNote(base + kHalf, kQuarterDur, b2));
      const Tick beat3_tick = base + kHalf + kQuarterDur;
      const int b3 = breakRun(guardV1Parallel(beat3, beat3_tick, chord), chord, beat3_tick);
      if (bar + 2 < bars) {
        const int next_head = static_cast<int>(skeleton[static_cast<std::size_t>(bar + 1)].pitch);
        const int step = stepIntoHead(b2, next_head, beat3_tick, bar);
        if (step >= 0)
          last_quarter_steps.emplace_back(out.material.cf_embellished.size(), step);
      }
      out.material.cf_embellished.push_back(materialNote(beat3_tick, kQuarterDur, b3));
    }
  }
  out.material.cf_is_embellished = true;
  out.material.cf_placement = 1;  // Tenor (documentary).

  // Publish the figuration section built above (before the embellishment loop).
  out.material.figuration_sections.push_back(fig);

  // V2 walking bass (Schubler BWV645 third layer): a quarter-note bass line
  // connecting the chord roots stepwise, sitting in the C2 band well below the
  // cantus firmus. Built AFTER V0 (figuration) and V1 (embellished cantus
  // firmus) are recorded in the registry, so each anchor is selected consonant
  // and parallel-free against both upper voices. The bass carries the
  // TrioVoiceCarrier intent (verbatim replay, stamping TrioVoiceIndependent),
  // matching the Goldberg / passacaglia middle-voice precedent in this tree:
  // because it is the ONLY voice carrying that bit, voice_independence_threshold
  // (which needs >= 2 such voices) stays inert -- no soft-fail is introduced.
  ThemeToneRegistry bass_registry;
  for (const MaterialNote& note : fig.notes)
    bass_registry.record(note.start_tick, /*voice=*/0, static_cast<int>(note.pitch), note.duration);
  for (const MaterialNote& note : out.material.cf_embellished)
    bass_registry.record(note.start_tick, /*voice=*/1, static_cast<int>(note.pitch), note.duration);
  std::vector<MaterialNote> bass_notes;
  bass_notes.reserve(static_cast<std::size_t>(bars) * 4);
  appendWalkingBass(bass_notes, bass_registry, bar_chords, mode);
  const Tick final_bar_tick = barTick(bars - 1);
  const Tick final_approach_tick = final_bar_tick - kQuarterDur;
  int final_root = -1;
  for (const MaterialNote& note : bass_notes) {
    if (note.start_tick == final_bar_tick)
      final_root = static_cast<int>(note.pitch);
  }
  // Dominant approach into the tonic coda. This pitch is not a preference and
  // is not negotiable against the counterpoint: the imperfect authentic cadence
  // registered below requires the bass to sound the dominant pitch class on the
  // approach beat, and the bass band admits exactly one octave of it. Any
  // perfect-interval fault this beat forms has to be resolved by moving the
  // voice above it, never by re-aiming the bass.
  for (MaterialNote& note : bass_notes) {
    if (note.start_tick == final_approach_tick) {
      note.pitch = 43;  // G2.
      break;
    }
  }
  // The bass joins the held final chord: its final bar collapses to one
  // whole-note tonic root instead of walking quarters through the close.
  if (final_root >= 0) {
    bass_notes.erase(
        std::remove_if(bass_notes.begin(), bass_notes.end(),
                       [&](const MaterialNote& note) { return note.start_tick >= final_bar_tick; }),
        bass_notes.end());
    bass_notes.push_back(materialNote(final_bar_tick, kTicksPerBar, final_root));
  }

  // The held step tones go in where they form no perfect approach with the finished bass and
  // figuration at either end and no fourth over the bass, so the bass was chosen under the
  // chord tone and relief has no arrival of theirs to re-aim.
  {
    ThemeToneRegistry placed;
    for (const MaterialNote& note : fig.notes)
      placed.record(note.start_tick, /*voice=*/0, static_cast<int>(note.pitch), note.duration);
    for (const MaterialNote& note : bass_notes)
      placed.record(note.start_tick, /*voice=*/2, static_cast<int>(note.pitch), note.duration);
    std::vector<ConcurrentMotion> motions;
    std::vector<MaterialNote>& cantus = out.material.cf_embellished;
    for (const std::pair<std::size_t, int>& held : last_quarter_steps) {
      const std::size_t index = held.first;
      const int step = held.second;
      const MaterialNote& before = cantus[index - 1];
      const MaterialNote& after = cantus[index + 1];
      MaterialNote& quarter = cantus[index];
      placed.arrivalMotions(quarter.start_tick, /*voice=*/1, /*num_voices=*/3, motions);
      if (perfectFaultRank(static_cast<int>(before.pitch), step, motions) != 0)
        continue;
      // Nor a fourth over the bass, which a passing tone on the way out leaves unresolved.
      const bool over_fourth = std::any_of(motions.begin(), motions.end(), [&](const auto& motion) {
        return motion.voice == 2 && motion.curr >= 0 && (step - motion.curr) % 12 == 5;
      });
      if (over_fourth)
        continue;
      placed.arrivalMotions(after.start_tick, /*voice=*/1, /*num_voices=*/3, motions);
      if (perfectFaultRank(step, static_cast<int>(after.pitch), motions) != 0)
        continue;
      quarter.pitch = static_cast<std::uint8_t>(step);
      out.material.cf_last_quarter_steps.push_back(quarter.start_tick);
    }
  }

  // Re-recorded from the finished lines: the two rewrites above (the pinned
  // dominant approach and the coda collapse) landed after the walking bass was
  // emitted, so the registry it built no longer describes the bass that ships.
  // Relieved in build order, each line against the other two as they now stand,
  // so the second pass sees the first pass's result rather than the tones it
  // replaced.
  std::vector<MaterialNote>& fig_notes = out.material.figuration_sections.back().notes;
  for (VoiceId voice : {VoiceId{1}, VoiceId{0}}) {
    ThemeToneRegistry relief_registry;
    if (voice != 0) {
      for (const MaterialNote& note : fig_notes)
        relief_registry.record(note.start_tick, /*voice=*/0, static_cast<int>(note.pitch),
                               note.duration);
    }
    if (voice != 1) {
      for (const MaterialNote& note : out.material.cf_embellished)
        relief_registry.record(note.start_tick, /*voice=*/1, static_cast<int>(note.pitch),
                               note.duration);
    }
    for (const MaterialNote& note : bass_notes)
      relief_registry.record(note.start_tick, /*voice=*/2, static_cast<int>(note.pitch),
                             note.duration);
    // V1 keeps the cantus band (above the walking bass, under the figuration)
    // and its stepwise passing eighths.
    ReliefLineBounds line_bounds;
    if (voice == 1)
      line_bounds = {kBassBandHi + 1, kV1EmbellishCeiling, kV1ReliefMaxLeap};
    relieveArrivals(lineInTickOrder({voice == 0 ? &fig_notes : &out.material.cf_embellished}),
                    relief_registry, voice, /*num_voices=*/3, bars, out.harmony, line_bounds);
  }

  // A register-shift change can put the next cycle's chord-tone downbeat an
  // octave below the uninterrupted line that leads into it. When the octave
  // equivalent connects both adjacent attacks, revoice only that bar head;
  // the rest of the figure keeps its arc-designed register and contour.
  constexpr int kMaxFigurationLeap = 14;
  constexpr int kV0FigurationFloor = 60;
  for (std::size_t idx = 1; idx + 1 < fig_notes.size(); ++idx) {
    MaterialNote& previous = fig_notes[idx - 1];
    MaterialNote& downbeat = fig_notes[idx];
    MaterialNote& following = fig_notes[idx + 1];
    if (downbeat.start_tick % kTicksPerBar != 0 ||
        previous.start_tick + previous.duration != downbeat.start_tick) {
      continue;
    }
    const int bar = static_cast<int>(downbeat.start_tick / kTicksPerBar);
    if (bar == 0 || bar >= bars - 2 || following.start_tick >= barTick(bar + 1))
      continue;
    const int cycle = (bar * cycle_count) / bars;
    const int previous_cycle = ((bar - 1) * cycle_count) / bars;
    if (cycle == previous_cycle ||
        req.arc(static_cast<std::size_t>(cycle)).register_shift ==
            req.arc(static_cast<std::size_t>(previous_cycle)).register_shift) {
      continue;
    }

    const int previous_pitch = static_cast<int>(previous.pitch);
    const int downbeat_pitch = static_cast<int>(downbeat.pitch);
    const int following_pitch = static_cast<int>(following.pitch);
    const int previous_leap = std::abs(previous_pitch - downbeat_pitch);
    const int following_leap = std::abs(downbeat_pitch - following_pitch);
    if (previous_leap <= kMaxFigurationLeap && following_leap <= kMaxFigurationLeap)
      continue;

    const BarChord& chord = bar_chords[static_cast<std::size_t>(bar)];
    int best_pitch = -1;
    std::tuple<int, int, int, int> best_score{kMaxFigurationLeap + 1, 1 << 20, 1 << 20, 1 << 20};
    for (const int candidate : {downbeat_pitch, downbeat_pitch + 12, downbeat_pitch - 12}) {
      if (candidate < kV0FigurationFloor || candidate > 127 ||
          candidate > std::max({previous_pitch, downbeat_pitch, following_pitch}) ||
          !isChordTone(candidate, chord.root_pc, chord.minor)) {
        continue;
      }
      const int into_leap = std::abs(previous_pitch - candidate);
      const int out_leap = std::abs(candidate - following_pitch);
      if (into_leap > kMaxFigurationLeap || out_leap > kMaxFigurationLeap)
        continue;
      const auto score = std::make_tuple(std::max(into_leap, out_leap), into_leap + out_leap,
                                         std::abs(candidate - downbeat_pitch), candidate);
      if (score < best_score) {
        best_score = score;
        best_pitch = candidate;
      }
    }
    if (best_pitch >= 0)
      downbeat.pitch = static_cast<std::uint8_t>(best_pitch);
  }

  // The cantus sounds the leading tone under the dominant approach, so the
  // declared V7 has its third and every tone over the pinned G2 belongs to it.
  // B2 sits under the cantus band but over the pinned bass, and steps into the
  // cantus's closing C3.
  {
    constexpr int kLeadingTone = 47;  // B2.
    std::vector<MaterialNote>& cantus = out.material.cf_embellished;
    cantus.erase(std::remove_if(cantus.begin(), cantus.end(),
                                [&](const MaterialNote& note) {
                                  return note.start_tick > final_approach_tick &&
                                         note.start_tick < final_bar_tick;
                                }),
                 cantus.end());
    bool placed = false;
    for (MaterialNote& note : cantus) {
      if (note.start_tick == final_approach_tick) {
        note.pitch = static_cast<std::uint8_t>(kLeadingTone);
        note.duration = final_bar_tick - final_approach_tick;
        placed = true;
      } else if (note.start_tick < final_approach_tick &&
                 note.start_tick + note.duration > final_approach_tick) {
        note.duration = final_approach_tick - note.start_tick;
      }
    }
    if (!placed) {
      const auto at = std::find_if(cantus.begin(), cantus.end(), [&](const MaterialNote& note) {
        return note.start_tick > final_approach_tick;
      });
      cantus.insert(at, materialNote(final_approach_tick, final_bar_tick - final_approach_tick,
                                     kLeadingTone));
    }
  }

  ChordEvent approach;
  approach.start_tick = final_approach_tick;
  approach.root_pc = 7;
  approach.quality = ChordQuality::Dominant7;
  approach.degree = RomanNumeral::V;
  approach.function = HarmonicFunction::D;
  approach.has_degree = true;
  out.harmony.chords.insert(out.harmony.chords.end() - 1, approach);
  out.harmony.cadences.push_back({final_bar_tick, CadenceType::ImperfectAuthentic});
  TrioVoiceLine bass_line;
  bass_line.voice = 2;
  bass_line.manual = 3;  // documentary (Pedal): V2 = lowest line.
  bass_line.notes = std::move(bass_notes);
  out.material.trio_voices.push_back(std::move(bass_line));

  // VoicePlan: V0 one FigurationCarrier span over all bars; V1 one
  // CantusFirmusCarrier span over all bars; V2 one TrioVoiceCarrier span (the
  // walking bass) over all bars. Register order V0 (figuration, C4+) >
  // V1 (cantus firmus, C3-region) > V2 (walking bass, C2) holds at every tick,
  // so no voice crossing occurs.
  out.voice_plan.num_voices = 3;
  Span fig_span;
  fig_span.id = 0;
  fig_span.start_tick = 0;
  fig_span.end_tick = barTick(bars);
  fig_span.voice = 0;
  fig_span.intent = VoiceIntent::FigurationCarrier;
  fig_span.subdivision = Subdivision::Quarter;
  out.voice_plan.spans.push_back(fig_span);

  Span cf_span;
  cf_span.id = 1;
  cf_span.start_tick = 0;
  cf_span.end_tick = barTick(bars);
  cf_span.voice = 1;
  cf_span.intent = VoiceIntent::CantusFirmusCarrier;
  cf_span.subdivision = Subdivision::Quarter;
  out.voice_plan.spans.push_back(cf_span);

  Span bass_span;
  bass_span.id = 2;
  bass_span.start_tick = 0;
  bass_span.end_tick = barTick(bars);
  bass_span.voice = 2;
  bass_span.intent = VoiceIntent::TrioVoiceCarrier;
  bass_span.subdivision = Subdivision::Quarter;
  out.voice_plan.spans.push_back(bass_span);

  // Cadential suspensions in the ornamenting top voice, each in the bar before a drawn phrase
  // end. The preceding final beat prepares the held pitch, which resolves on beat two. The
  // cantus remains immutable while its actual pitches constrain the inserted top line above V1
  // and keep every non-bass vertical pair consonant.
  const CadenceDraw cadences = drawCadences(bars, req.seed);
  {
    auto& bass = out.material.trio_voices.front().notes;
    const auto& cantus = out.material.cf_embellished;
    const auto& top = out.material.figuration_sections.front().notes;
    // The span of the piece, which decides the octave the output is placed in.
    const auto lower = [](const MaterialNote& lhs, const MaterialNote& rhs) {
      return lhs.pitch < rhs.pitch;
    };
    const int top_highest = std::max_element(top.begin(), top.end(), lower)->pitch;
    // No figure arrives by a perfect-motion fault or takes the bass below its lowest tone
    // elsewhere: a bar without such a figure keeps its figuration. Refusing rough lines too
    // rules out a bass leap the walk did not have, a tone above the top line's own, and a figure
    // that does not read as a delayed resolution would.
    enum class Refusals { kFaults, kFaultsAndRoughLines };
    const auto install_at_bar = [&](int suspension_bar, Refusals refusals, RestOffer rest) {
      // A figure next to this bar sounds in place of the figuration it covers.
      std::vector<MaterialNote> carried = carriedTones(out.material.suspension_patterns);
      const auto top_at = [&](Tick tick) { return soundingTopPitch(carried, top, tick); };
      const Tick suspension_tick = barTick(suspension_bar);
      const Tick preparation_tick = suspension_tick - kTicksPerBeat;
      const Tick resolution_tick = suspension_tick + kTicksPerBeat;
      const BarChord& resolution_chord = bar_chords[static_cast<std::size_t>(suspension_bar)];
      const detail::ChordSpec resolution_spec = spellingOf(resolution_chord);
      const detail::ChordSpec preparation_spec =
          spellingOf(bar_chords[static_cast<std::size_t>(suspension_bar - 1)]);
      const int original_bass_prep = soundingMaterialPitch(bass, preparation_tick);
      const int held_bass = soundingMaterialPitch(bass, suspension_tick);
      const int cantus_prep = soundingMaterialPitch(cantus, preparation_tick);
      const int cantus_sus = soundingMaterialPitch(cantus, suspension_tick);
      const int cantus_res = soundingMaterialPitch(cantus, resolution_tick);
      const int top_prep = top_at(preparation_tick);
      const int top_sus = top_at(suspension_tick);
      const int top_res = top_at(resolution_tick);
      const int band_hi = std::min(static_cast<int>(organ_range::kManualHigh),
                                   std::max({top_prep, top_sus, top_res}) + 5);
      // The tone the three lines were last read against, one sixteenth before
      // each arrival -- the grain a union-onset reading pairs the voices at.
      const int bass_before = soundingMaterialPitch(bass, preparation_tick - kSixteenth);
      const int cantus_before = soundingMaterialPitch(cantus, preparation_tick - kSixteenth);
      const int top_before = top_at(preparation_tick - kSixteenth);
      // The cantus may move again inside the preparation beat; the union-onset
      // reading pairs that tone, not the beat's, with the bass arriving under
      // the suspension -- and the bass there is the displaced preparation if its
      // note still sounds.
      const int cantus_late = soundingMaterialPitch(cantus, suspension_tick - kSixteenth);
      const auto bass_late = [&](int displaced) {
        for (const MaterialNote& note : bass) {
          if (note.start_tick <= preparation_tick &&
              preparation_tick < note.start_tick + note.duration &&
              suspension_tick - kSixteenth < note.start_tick + note.duration)
            return displaced;
        }
        return soundingMaterialPitch(bass, suspension_tick - kSixteenth);
      };
      // The figure also pins the bass under its resolution, which changes what
      // the bass LEAVES that beat with. The top line's own way on is planned
      // with the figure, so the pair read here is the cantus over the bass -- and it
      // does not depend on which preparation tone is picked below, so a bar
      // whose exit cannot be answered is abandoned for the next candidate bar
      // rather than searched.
      const Tick departure_tick = resolution_tick + kTicksPerBeat;
      const int departure_rank =
          perfectMotionRank(held_bass, soundingMaterialPitch(bass, departure_tick),
                            soundingMaterialPitch(cantus, departure_tick - kSixteenth),
                            soundingMaterialPitch(cantus, departure_tick));
      if (departure_rank != kMotionRankClean)
        return false;
      // A fourth standing over the bass before the figure is resolved by the bass moving on, so a
      // displaced preparation may not keep that tone.
      const bool fourth_before = standsFourthAbove(bass_before, cantus_before) ||
                                 standsFourthAbove(bass_before, top_before);
      const auto roughensBassStep = [&](int from_before, int to_before, int from, int to,
                                        Tick onset) {
        const int leap = std::abs(to - from);
        return (leap > 2 && leap > std::abs(to_before - from_before)) ||
               isAugmentedStep(from, to, out.harmony, onset);
      };
      struct Design {
        SuspensionPattern pattern;
        std::vector<MaterialNote> bass;
      };
      int bass_lowest = std::numeric_limits<int>::max();
      for (const MaterialNote& note : bass) {
        if (note.start_tick + note.duration <= preparation_tick ||
            note.start_tick >= resolution_tick)
          bass_lowest = std::min(bass_lowest, static_cast<int>(note.pitch));
      }
      // The first design every line of which arrives without a perfect-motion fault is taken. One
      // that follows a design refused for a hidden interval or a battuta must also have a singable
      // bass and stay inside the span the piece already has.
      std::optional<Design> chosen;
      bool refused_earlier = false;
      const auto singable_bass = [&](int bass_prep) {
        const auto step = [&](int from, int to, Tick onset) {
          return from < 0 || (std::abs(to - from) <= interval::kOctave &&
                              !rule_helpers::isForbiddenMelodicLeap(static_cast<std::uint8_t>(from),
                                                                    static_cast<std::uint8_t>(to),
                                                                    out.harmony, onset, onset));
        };
        return step(bass_before, bass_prep, preparation_tick) &&
               step(bass_prep, held_bass, suspension_tick);
      };
      for (int distance = 0; distance <= 7 && !chosen; ++distance) {
        for (int direction : {1, -1}) {
          if (distance == 0 && direction < 0)
            continue;
          const int bass_prep = original_bass_prep + direction * distance;
          if (bass_prep < bass_lowest || bass_prep >= cantus_prep ||
              !detail::inScale(bass_prep, mode, &preparation_spec) ||
              !rule_helpers::isConsonantAboveBass(static_cast<std::uint8_t>(cantus_prep),
                                                  static_cast<std::uint8_t>(bass_prep)) ||
              (refused_earlier && !singable_bass(bass_prep)) ||
              (fourth_before && bass_prep == bass_before && bass_prep != original_bass_prep))
            continue;
          if (refusals == Refusals::kFaultsAndRoughLines &&
              (roughensBassStep(bass_before, original_bass_prep, bass_before, bass_prep,
                                preparation_tick) ||
               roughensBassStep(original_bass_prep, held_bass, bass_prep, held_bass,
                                suspension_tick)))
            continue;
          for (SuspensionType type :
               {SuspensionType::Sus7_6, SuspensionType::Sus4_3, SuspensionType::Sus9_8}) {
            SuspensionPattern suspension;
            if (!designUpperSuspension(
                    type, preparation_tick, suspension_tick, resolution_tick,
                    /*voice=*/0, static_cast<std::uint8_t>(bass_prep),
                    static_cast<std::uint8_t>(held_bass), static_cast<std::uint8_t>(held_bass),
                    static_cast<std::uint8_t>(cantus_prep), static_cast<std::uint8_t>(cantus_sus),
                    static_cast<std::uint8_t>(cantus_res),
                    /*band_lo=*/
                    std::max({bass_prep, held_bass, cantus_prep, cantus_sus, cantus_res}) + 1,
                    band_hi, mode, &suspension, &resolution_spec, &preparation_spec))
              continue;
            if (overlapsDeclaredSuspension(out.material.suspension_patterns, suspension))
              continue;
            // Displacing the bass and installing the carrier are one choice: the
            // carrier overwrites the top line across the whole figure, so what
            // ships here is the designed suspension over the displaced bass, not
            // the figuration either of them was read against. Nothing later moves a
            // tone of the figure or the bass under it, so every arrival it creates is
            // read against every other line sounding into it, once, before either end
            // is committed.
            const int prep_pitch = static_cast<int>(suspension.preparation_pitch);
            const int sus_pitch = static_cast<int>(suspension.suspension_pitch);
            const int res_pitch = static_cast<int>(suspension.resolution_pitch);
            if ((refused_earlier || refusals == Refusals::kFaultsAndRoughLines) &&
                sus_pitch > top_highest)
              continue;
            // Bach reaches a preparation by a tritone once in some six hundred suspensions.
            if (top_before >= 0 &&
                std::abs(prep_pitch - top_before) % interval::kOctave == interval::kTritone)
              continue;
            const int worst_arrival = std::max(
                {perfectMotionRank(top_before, prep_pitch, cantus_before, cantus_prep),
                 perfectMotionRank(top_before, prep_pitch, bass_before, bass_prep),
                 perfectMotionRank(cantus_before, cantus_prep, bass_before, bass_prep),
                 perfectMotionRank(cantus_prep, cantus_sus, bass_prep, held_bass),
                 perfectMotionRank(cantus_late, cantus_sus, bass_late(bass_prep), held_bass),
                 perfectMotionRank(sus_pitch, res_pitch, cantus_sus, cantus_res)});
            if (worst_arrival >= kMotionRankAntiParallel ||
                (refusals == Refusals::kFaultsAndRoughLines && worst_arrival != kMotionRankClean))
              continue;
            std::vector<MaterialNote> pinned_bass = bass;
            for (MaterialNote& note : pinned_bass) {
              if (note.start_tick <= preparation_tick &&
                  preparation_tick < note.start_tick + note.duration)
                note.pitch = static_cast<std::uint8_t>(bass_prep);
              if (note.start_tick == resolution_tick)
                note.pitch = static_cast<std::uint8_t>(held_bass);
            }
            if (refusals == Refusals::kFaultsAndRoughLines &&
                !readsAsSuspension(out, pinned_bass, suspension))
              continue;
            const std::vector<TextureVoice> texture = {
                {0, {&carried, &out.material.figuration_sections.front().notes}},
                {1, {&out.material.cf_embellished}},
                {2, {&pinned_bass}}};
            if (!planResumption(out.harmony, texture, 0, rest, &suspension))
              continue;
            if (worst_arrival != kMotionRankClean) {
              refused_earlier = true;
              continue;
            }
            chosen = Design{suspension, std::move(pinned_bass)};
            break;
          }
          if (chosen)
            break;
        }
      }
      if (!chosen || !installSuspensionCarrier(out.material, out.voice_plan, chosen->pattern))
        return false;
      bass = std::move(chosen->bass);
      return true;
    };
    // Only the close, which has no other end to go to, may rest after its resolution.
    const auto install_at_close = [&]() {
      for (const RestOffer rest : {RestOffer::kNone, RestOffer::kClean, RestOffer::kBattuta}) {
        if (install_at_bar(bars - 2, Refusals::kFaults, rest))
          return true;
      }
      return false;
    };
    bool close_carried = cadences.final_end && bars > 2 && install_at_close();
    int remaining = cadences.inner_count;
    for (const int bar : cadences.inner_bars) {
      if (remaining == 0)
        break;
      if (install_at_bar(bar, Refusals::kFaultsAndRoughLines, RestOffer::kNone))
        --remaining;
    }
    // Where the figuration still strikes a dissonance on the beat before a last end the draw passed
    // over, that end takes its figure after all, over the lines as they were written.
    std::vector<MaterialNote>& figuration = out.material.figuration_sections.front().notes;
    std::vector<MaterialNote> written_top = figuration;
    std::vector<MaterialNote> written_bass = bass;
    if (!clearClosingArrivals(out, bars, closing_readings) && !close_carried && bars > 2) {
      figuration.swap(written_top);
      bass.swap(written_bass);
      close_carried = install_at_close();
      if (!close_carried) {
        figuration.swap(written_top);
        bass.swap(written_bass);
      }
    }
    // A fourth still standing over the bass into another bar of the close is covered by a figure
    // on that bar.
    for (int bar = std::max(2, bars - kClosingBars); !close_carried && bar < bars - 2; ++bar) {
      const Tick beat = barTick(bar) - kTicksPerBeat;
      const std::vector<MaterialNote> carried = carriedTones(out.material.suspension_patterns);
      const auto stands = [&](int upper, int upper_next) {
        return leavesFourthStanding(soundingMaterialPitch(bass, beat),
                                    soundingMaterialPitch(bass, barTick(bar)), upper, upper_next);
      };
      if (stands(soundingMaterialPitch(cantus, beat),
                 soundingMaterialPitch(cantus, barTick(bar))) ||
          stands(soundingTopPitch(carried, figuration, beat),
                 soundingTopPitch(carried, figuration, barTick(bar))))
        install_at_bar(bar, Refusals::kFaults, RestOffer::kNone);
    }
  }
  declareChoraleDelays(out, bars, req.seed);

  return out;
}

}  // namespace

HarnessFixture buildChoralePreludeForm(const ResolvedRequest& req) {
  return buildChorale(req, nullptr);
}

ClosingReadings choraleClosingReadings(const ResolvedRequest& req) {
  ClosingReadings closing_readings;
  buildChorale(req, &closing_readings);
  return closing_readings;
}

}  // namespace bach::composer
