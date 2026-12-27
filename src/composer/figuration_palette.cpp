#include "composer/figuration_palette.h"

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <tuple>

#include "composer/material_pair_guard.h"
#include "composer/texture_helpers.h"

namespace bach::composer {

namespace {

// Diatonic-degree index base: C0 = MIDI 12 is degree 0 (well below the
// figuration registers, so indices stay non-negative).
constexpr int kDegreeBase = 12;

// Subdivision tick lengths on the 4/4 beat grid.
constexpr Tick kQuarter = kTicksPerBeat;
constexpr Tick kEighth = kTicksPerBeat / 2;
constexpr Tick kSixteenth = kTicksPerBeat / 4;

/// @brief Append a single clamped note to a material vector.
void addNote(std::vector<MaterialNote>& dst, Tick tick, Tick dur, int pitch) {
  MaterialNote note;
  note.start_tick = tick;
  note.duration = dur;
  note.pitch = static_cast<std::uint8_t>(std::clamp(pitch, 0, 127));
  dst.push_back(note);
}

/// @brief Convert a 4/4 bar index to its starting tick.
Tick barTick(int bar) {
  return static_cast<Tick>(bar) * kTicksPerBar;
}

/// @brief Direction of the ground's motion from one cycle bar to the next.
///
/// The cycle plan carries the ground as a pitch class, so its motion is read as
/// the shortest signed interval between the two classes; ground lines step or
/// leap by less than a fifth, never by a compound interval, so the shortest
/// reading is the sounding one.
/// @return -1 when the ground falls, +1 when it rises, 0 when it repeats.
int groundStepDirection(int prev_ground_pc, int curr_ground_pc) {
  int delta = ((curr_ground_pc - prev_ground_pc) % 12 + 12) % 12;
  if (delta > 6)
    delta -= 12;
  if (delta > 0)
    return 1;
  return delta < 0 ? -1 : 0;
}

/// @brief True when an anchor lands on a perfect interval over the ground while
///        moving in the ground's own direction.
///
/// A consonance filter that admits interval classes 0 and 7 without a companion
/// motion test is a device for selecting parallel material: over a moving ground
/// every bar then offers the octave and the fifth as "consonant" landing points,
/// and a line that keeps taking them while travelling with the bass writes a
/// chain of parallel perfects. Consonance decides what may sound together; only
/// the motion into it decides whether the two voices are still independent.
///
/// @param previous_pitch Realized pitch the line arrives from, or < 0 if none.
/// @param arrival_pitch Realized pitch of the anchor under test.
/// @param ground_pc Pitch class of the ground tone held under the arrival.
/// @param ground_dir Direction of the ground's motion into this bar.
bool arrivesOnPerfectWithGround(int previous_pitch, int arrival_pitch, int ground_pc,
                                int ground_dir) {
  if (previous_pitch < 0 || ground_dir == 0)
    return false;
  const int line_dir = (arrival_pitch > previous_pitch) - (arrival_pitch < previous_pitch);
  if (line_dir != ground_dir)
    return false;
  const int interval_class = ((arrival_pitch - ground_pc) % 12 + 12) % 12;
  return interval_class == 0 || interval_class == 7;
}

/// @brief The chord a ground-cycle bar declares, as the scale walkers read it.
detail::ChordSpec cycleBarChord(const CycleBar& bar) {
  return detail::ChordSpec{bar.root_pc, bar.minor, bar.seventh};
}

/// @brief Keep the last fill tone before a cycle anchor off an augmented second.
///
/// The fill is spelled under its own bar's chord and the anchor under the next
/// bar's, so a fill reaching the minor dominant's leading tone from the lowered
/// 6th (or leaving it for that 6th) forms an augmented second at the bar line.
/// Such a fill approaches the anchor from its other side instead.
/// @return The fill's degree, possibly moved to the anchor's other neighbour.
int fillClearOfAugmentedSecond(int fill_deg, int anchor_deg, const detail::ChordSpec& fill_chord,
                               const detail::ChordSpec& anchor_chord, detail::Mode mode) {
  const int anchor = degreeToMidi(anchor_deg, mode, &anchor_chord);
  if (fill_deg == anchor_deg ||
      !detail::isAugmentedSecondClass(degreeToMidi(fill_deg, mode, &fill_chord), anchor, 0, mode))
    return fill_deg;
  const int other_side = anchor_deg + (fill_deg < anchor_deg ? 1 : -1);
  return detail::isAugmentedSecondClass(degreeToMidi(other_side, mode, &fill_chord), anchor, 0,
                                        mode)
             ? fill_deg
             : other_side;
}

/// @brief Resolve a ground cycle's per-beat chord-tone anchor-degree chain.
///
/// Each anchor takes the octave of its chord tone NEAREST the previous anchor,
/// so consecutive beat onsets never leap more than a tritone (the minimal
/// octave distance between two pitch classes is <= 6 semitones). At each bar's
/// FIRST beat the fit reference is re-centered toward `center` -- but only when
/// that does not move the anchor by more than a tritone from the running pitch
/// -- so the line cannot drift an octave away over the cycle's descending chord
/// roots, yet a re-center never itself introduces a leap.
///
/// The rotation offers the bar's anchor classes in a fixed order that does not
/// change from bar to bar, so one metrical position carries the chord root in
/// every bar of the cycle. Since the chord root tracks the ground, that position
/// would trace the ground an octave (or a fifth) higher for the whole cycle. The
/// chain a beat traces across bars is therefore judged against the previous
/// bar's REALIZED anchor at the same beat and the ground's own motion, and an
/// anchor arriving on a perfect interval in the ground's direction yields to the
/// next class in the rotation.
std::vector<int> resolveAnchorDegrees(const std::vector<CycleBar>& cycle_bar_plan, int center,
                                      int anchor_rotation, detail::Mode mode) {
  const int cycle_bars = static_cast<int>(cycle_bar_plan.size());
  std::vector<int> anchor_deg;
  anchor_deg.reserve(static_cast<std::size_t>(cycle_bars) * 3);
  int running = center;
  // Realized anchor pitch per beat: the previous bar's (the chain reference) and
  // this bar's. The ground is held inside a bar and moves only at the bar line,
  // so the bar-to-bar step at one beat is the only motion it can parallel.
  int prior_beat_pitch[3] = {-1, -1, -1};
  int beat_pitch[3] = {-1, -1, -1};
  // The previous anchor's parallel-free alternatives and the pitch it was
  // reached from, so a bar head forced onto a tone the previous anchor reaches
  // by an augmented second can re-pick that anchor instead.
  std::vector<int> previous_choices;
  int previous_from = -1;
  for (int bar = 0; bar < cycle_bars; ++bar) {
    const CycleBar& plan = cycle_bar_plan[static_cast<std::size_t>(bar)];
    const std::vector<int> pcs = barAnchorPitchClasses(plan, mode);
    const int ground_dir =
        bar > 0 ? groundStepDirection(cycle_bar_plan[static_cast<std::size_t>(bar - 1)].ground_pc,
                                      plan.ground_pc)
                : 0;
    const int choices = static_cast<int>(pcs.size());
    // A bar the plan spells as a dominant states its seventh, on the bar's last
    // beat: the chord this dominant falls to opens the next bar, and its nearest
    // tone to the seventh is its own third a step below, so the placement is the
    // one that resolves. Leaving it to the rotation instead reaches the seventh
    // on one beat in four, which for a bar that recurs once per ground cycle
    // means most statements of the dominant never sound it at all.
    //
    // Only that one beat is pinned. Pinning the beat before it to the root, so
    // the seventh were also prepared by step from above, is what the figure
    // wants melodically and is wrong here for a reason particular to a ground
    // form: the chord root tracks the ground, so the root IS the bass pitch
    // class, and writing it into the upper voice puts an octave with the bass on
    // a beat -- the interval this form spends the rest of its machinery avoiding.
    const int seventh_beat = plan.seventh ? 2 : -1;
    for (int beat = 0; beat < 3; ++beat) {
      // Realize one anchor class against the running pitch. All candidates for a
      // beat are fitted from the SAME running pitch, so the choice below cannot
      // depend on the order they are tried in.
      const auto realizeAnchor = [&](int anchor_pc) {
        int fit = fitPitchClass(anchor_pc, running);
        if (beat == 0) {
          // Bar downbeat: prefer the octave nearer `center` when it is within a
          // tritone of the running pitch (gentle re-centering, never a leap).
          const int recentered = fitPitchClass(anchor_pc, center);
          if (std::abs(recentered - running) <= 7)
            fit = recentered;
        }
        // Hard register band: nearest-octave fitting can ratchet monotonically
        // when consecutive chord tones keep resolving upward (or downward), and
        // once the line drifts more than a tritone from `center` the gentle
        // re-centering above can never engage again. Folding the anchor back by
        // whole octaves keeps it a chord tone (consonance preserved) while
        // pinning the tessitura to the variation band -- and keeps the realized
        // pitch inside the MIDI range.
        while (fit > center + 12)
          fit -= 12;
        while (fit < center - 12)
          fit += 12;
        return fit;
      };
      // An anchor the line reaches across an augmented second: from the anchor
      // before it directly, or from the fill tone a step short of it, which is
      // spelled under the chord it sounds in (the previous bar's at a bar head).
      // Keeping the minor dominant's leading tone makes this reachable from a
      // lowered 6th in the bar before.
      const detail::ChordSpec arriving_from = cycleBarChord(
          beat == 0 && bar > 0 ? cycle_bar_plan[static_cast<std::size_t>(bar - 1)] : plan);
      const auto reachedFrom = [&](int from, int candidate) {
        if (candidate == from)
          return false;
        const int approach =
            detail::melodicScaleStep(candidate, from - candidate, mode, &arriving_from);
        return detail::isAugmentedSecondClass(from, candidate, 0, mode) ||
               detail::isAugmentedSecond(approach, candidate, 0, mode);
      };
      const auto reachedByAugmentedSecond = [&](int candidate) {
        return reachedFrom(running, candidate);
      };
      // The seventh is offered last by barAnchorPitchClasses.
      const int base = (beat == seventh_beat) ? choices - 1 : (anchor_rotation + beat) % choices;
      int fit = 0;
      bool placed = false;
      std::vector<int> choices_here;
      for (int pass = 0; pass < 2 && !placed; ++pass) {
        for (int offset = 0; offset < choices; ++offset) {
          const int anchor_pc = pcs[static_cast<std::size_t>((base + offset) % choices)];
          const int candidate = realizeAnchor(anchor_pc);
          if (pass == 0 && offset == 0)
            fit = candidate;  // the rotation's own class, kept when no alternative is clean.
          if (arrivesOnPerfectWithGround(prior_beat_pitch[beat], candidate, plan.ground_pc,
                                         ground_dir))
            continue;
          if (pass == 0)
            choices_here.push_back(candidate);
          if (pass == 0 && reachedByAugmentedSecond(candidate))
            continue;
          if (!placed) {
            fit = candidate;
            placed = true;
          }
          if (pass == 1)
            break;
        }
      }
      // Forced onto a tone the previous anchor reaches by an augmented second:
      // re-pick the previous anchor from its own clean alternatives.
      if (!anchor_deg.empty() && reachedByAugmentedSecond(fit)) {
        for (int alternative : previous_choices) {
          if (alternative == running || reachedFrom(alternative, fit) ||
              (previous_from >= 0 &&
               detail::isAugmentedSecondClass(previous_from, alternative, 0, mode)))
            continue;
          anchor_deg.back() = midiToDegree(alternative, mode);
          if (beat == 0)
            prior_beat_pitch[2] = alternative;
          else
            beat_pitch[beat - 1] = alternative;
          running = alternative;
          break;
        }
      }
      previous_choices = std::move(choices_here);
      previous_from = running;
      anchor_deg.push_back(midiToDegree(fit, mode));
      beat_pitch[beat] = fit;
      running = fit;
    }
    for (int beat = 0; beat < 3; ++beat)
      prior_beat_pitch[beat] = beat_pitch[beat];
  }
  return anchor_deg;
}

/// @brief Realize a triad as three stacked chord tones inside a band.
///
/// The bass is the lowest root-class pitch at or above `band_lo`; the third
/// and fifth stack upward from it. Any tone that escapes `band_hi` folds down
/// by whole octaves (it stays a chord tone, only the voicing inverts). The
/// tones are the chord's own, so the minor dominant sounds its leading tone.
void stackTriadInBand(std::uint8_t root_pc, bool minor, int band_lo, int band_hi,
                      int out_tones[3]) {
  const int third_interval = minor ? 3 : 4;
  const int pcs[3] = {root_pc % 12, (root_pc + third_interval) % 12, (root_pc + 7) % 12};
  int cursor = band_lo;
  for (int i = 0; i < 3; ++i) {
    int tone = cursor;
    while (((tone % 12) + 12) % 12 != pcs[i])
      ++tone;
    while (tone > band_hi)
      tone -= 12;
    if (tone < band_lo)
      tone += 12;  // a band narrower than an octave cannot hold all three; keep in range.
    out_tones[i] = tone;
    cursor = std::max(cursor, tone);
  }
}

/// @brief Chord membership of a pitch, seventh included.
///
/// Every scan that displaces or holds a beat anchor has to admit the same tones
/// the anchor selector was allowed to choose. Reading a bare triad here while
/// consonantChordTone reads four tones would let a later pass push a seventh the
/// selector deliberately placed back off the chord, or judge the chord exhausted
/// while one of its tones was still free. Inert over a triad, where `seventh` is
/// unset and the set is the same three pitch classes as before.
bool isChordTonePc(const detail::ChordSpec& chord, int midi) {
  const int third = chord.minor ? 3 : 4;
  const int pcl = ((midi % 12) + 12) % 12;
  return pcl == ((chord.root_pc % 12) + 12) % 12 || pcl == (chord.root_pc + third) % 12 ||
         pcl == (chord.root_pc + 7) % 12 || (chord.seventh && pcl == detail::chordSeventhPc(chord));
}

/// @brief Return the next tone of the chord's triad strictly above `from`.
int chordToneAbove(int from, std::uint8_t root_pc, bool minor) {
  const int third = minor ? 3 : 4;
  const int triad_pc[3] = {root_pc % 12, (root_pc + third) % 12, (root_pc + 7) % 12};
  int cur = from + 1;
  while (true) {
    const int pc = ((cur % 12) + 12) % 12;
    if (pc == triad_pc[0] || pc == triad_pc[1] || pc == triad_pc[2])
      return cur;
    ++cur;
  }
}

}  // namespace

int degreeToMidi(int degree, detail::Mode mode, const detail::ChordSpec* chord) {
  return detail::scaleUp(kDegreeBase, degree, mode, chord);
}

int midiToDegree(int midi, detail::Mode mode) {
  int degree = 0;
  while (degreeToMidi(degree + 1, mode) <= midi)
    ++degree;
  return degree;
}

int fitPitchClass(int pitch_class, int center) {
  const int base = ((pitch_class % 12) + 12) % 12;
  int candidate = center - ((center - base) % 12 + 12) % 12;  // <= center, same pc.
  if (center - candidate > 6)
    candidate += 12;  // round to the nearer octave.
  return candidate;
}

std::vector<int> barAnchorPitchClasses(const CycleBar& bar, detail::Mode mode) {
  const int third = bar.minor ? 3 : 4;
  const detail::ChordSpec harmony = cycleBarChord(bar);
  std::vector<int> anchors;
  anchors.reserve(4);
  for (int interval : {0, third, 7}) {
    int pitch_class = (bar.root_pc + interval) % 12;
    // Flatten a triad tone the scale does not spell under this chord to the
    // scale tone a semitone below BEFORE the consonance filter. The anchors
    // feed degree-space chains (midiToDegree / degreeToMidi) that realize only
    // spelled tones, so an unflattened tone would degrade there silently and
    // SKIP the consonance check -- e.g. the A of a D-F-A triad realizing as Ab,
    // a tritone over a D ground. The minor dominant's own leading tone is
    // spelled under its chord and stays.
    if (!detail::inScale(pitch_class, mode, &harmony))
      pitch_class = (pitch_class + 11) % 12;
    if (!isConsonantIc(pitch_class - bar.ground_pc))
      continue;
    if (std::find(anchors.begin(), anchors.end(), pitch_class) != anchors.end())
      continue;
    anchors.push_back(pitch_class);
  }
  // The seventh is exempt from the consonance filter above, and it is the only
  // tone that ever is. Every other anchor earns its place by being consonant
  // with the held ground; the seventh earns its place by being a tone of the
  // chord the ground is the bass of, which is a different claim and the stronger
  // one. Filtering it would take the dominant's own defining interval away from
  // the only voice able to state it. It joins the rotation last so a bar still
  // opens on a triad tone at rotation zero.
  if (bar.seventh)
    anchors.push_back(detail::chordSeventhPc(harmony));
  if (anchors.empty())
    anchors.push_back(bar.root_pc % 12);  // defensive: root is always consonant.
  return anchors;
}

void appendSawtoothCycle(std::vector<MaterialNote>& notes, Tick block_start,
                         const std::vector<CycleBar>& cycle_bar_plan, int register_shift,
                         int anchor_rotation, int notes_per_beat, detail::Mode mode) {
  // Register center for the cycle, anchored on the first bar's low tone lifted
  // by the arc shift (the descending chord roots do NOT lower it, so the
  // figuration keeps a stable C4-C5 tessitura).
  const int center = cycle_bar_plan.front().low_tone + register_shift;

  // --- Phase 1: resolve the full anchor-degree sequence (shared chain). ---
  const std::vector<int> anchor_deg =
      resolveAnchorDegrees(cycle_bar_plan, center, anchor_rotation, mode);

  // --- Phase 2: emit notes, filling each beat toward the next anchor ------
  const Tick step = kTicksPerBeat / static_cast<Tick>(notes_per_beat);
  const int onset_count = static_cast<int>(anchor_deg.size());
  for (int onset = 0; onset < onset_count; ++onset) {
    const int from_deg = anchor_deg[static_cast<std::size_t>(onset)];
    // Fill toward the next onset's anchor (the last onset reuses its own anchor,
    // i.e. a held final degree, since there is no successor in the block).
    const int to_deg =
        (onset + 1 < onset_count) ? anchor_deg[static_cast<std::size_t>(onset + 1)] : from_deg;
    const int delta = to_deg - from_deg;
    const int dir = (delta >= 0) ? 1 : -1;
    const int span = std::abs(delta);

    const int bar = onset / 3;
    const int beat = onset % 3;
    const Tick beat_tick = block_start + static_cast<Tick>(bar) * kTicksPerBar34 +
                           static_cast<Tick>(beat) * kTicksPerBeat;
    for (int sub = 0; sub < notes_per_beat; ++sub) {
      MaterialNote mnote;
      mnote.start_tick = beat_tick + static_cast<Tick>(sub) * step;
      mnote.duration = step;
      // sub == 0 is the sampled beat-onset anchor; later subs walk one diatonic
      // degree per sub toward (and possibly past) the next anchor. The walk is
      // NOT clamped at the anchor: a clamped fill parks on the next onset's
      // pitch and re-attacks it, chaining repeated notes the reference corpus
      // almost never writes. A fill that would land the
      // LAST sub exactly on the next anchor bends one step beyond it instead
      // (an echappee resolving onto the anchor by step). When the next anchor
      // repeats this one (span == 0, possible across a chord change that keeps
      // the anchor pitch class), the fill oscillates to the diatonic neighbour
      // toward the register center instead of holding.
      const detail::ChordSpec harmony =
          cycleBarChord(cycle_bar_plan[static_cast<std::size_t>(bar)]);
      int degree = from_deg;
      if (sub > 0) {
        if (span == 0) {
          const int osc = (degreeToMidi(from_deg, mode, &harmony) >= center) ? -1 : 1;
          degree = from_deg + ((sub % 2 == 1) ? osc : 0);
        } else {
          degree = from_deg + dir * sub;
          if (sub == notes_per_beat - 1 && degree == to_deg)
            degree = to_deg + dir;
        }
        if (sub == notes_per_beat - 1 && onset + 1 < onset_count) {
          degree = fillClearOfAugmentedSecond(
              degree, to_deg, harmony,
              cycleBarChord(cycle_bar_plan[static_cast<std::size_t>((onset + 1) / 3)]), mode);
        }
      }
      mnote.pitch = static_cast<std::uint8_t>(degreeToMidi(degree, mode, &harmony));
      notes.push_back(mnote);
    }
  }
}

void appendScalarWaveCycle(std::vector<MaterialNote>& notes, Tick block_start,
                           const std::vector<CycleBar>& cycle_bar_plan, int band_lo, int band_hi,
                           int phase_rotation, bool descending_start, int notes_per_beat,
                           detail::Mode mode) {
  const int cycle_bars = static_cast<int>(cycle_bar_plan.size());
  const int lo_deg = midiToDegree(band_lo, mode);
  const int hi_deg = midiToDegree(band_hi, mode);

  // Start degree: the bottom of the band lifted by the cycle's phase rotation,
  // clamped into the band so a large rotation cannot escape it.
  int degree = lo_deg + (phase_rotation % std::max(1, hi_deg - lo_deg));
  if (degree > hi_deg)
    degree = hi_deg;
  int dir = descending_start ? -1 : 1;
  int last_midi = -1;  // previous emitted pitch (the snap must not re-attack it).

  const Tick step = kTicksPerBeat / static_cast<Tick>(notes_per_beat);
  for (int bar = 0; bar < cycle_bars; ++bar) {
    const CycleBar& plan = cycle_bar_plan[static_cast<std::size_t>(bar)];
    const detail::ChordSpec harmony = cycleBarChord(plan);
    for (int beat = 0; beat < 3; ++beat) {
      const Tick beat_tick = block_start + static_cast<Tick>(bar) * kTicksPerBar34 +
                             static_cast<Tick>(beat) * kTicksPerBeat;
      for (int sub = 0; sub < notes_per_beat; ++sub) {
        // EVERY beat onset (sub 0): snap the wave to the bar's nearest chord
        // tone so each sampled beat onset is consonant with the held ground.
        // The triad tones sit at most two scale degrees from any wave position,
        // so the snap is a small turn (a third at worst), never a leap -- and
        // the run between onsets keeps the conjunct scalar surface. A bar-head
        // step-toward variant proved insufficient: at the sixteenth tier the
        // free wave put non-chord tones on the beats of entire cycles.
        // A wave tone whose interval class against the ground is already
        // consonant stays put: snapping it to a triad tone would trade a
        // stepwise wave interval for a skip without improving the vertical
        // surface (thirds and sixths over the ground are as clean as chord
        // tones), and at low density tiers those forced skips dominate the
        // melodic surface.
        // The one dissonance against the ground that is not snapped away is the
        // seventh of a bar the plan spells as a dominant: there the ground is
        // the bass of the chord the tone belongs to, so the interval is the
        // harmony rather than a wave tone that wandered off it. Snapping it
        // would take the dominant's defining tone back out of the only voice
        // sounding above the ground.
        const int wave_midi = degreeToMidi(degree, mode, &harmony);
        const bool holds_declared_seventh =
            plan.seventh && ((wave_midi % 12) == detail::chordSeventhPc(harmony));
        // A bar the plan spells as a dominant snaps whatever the wave tone is
        // doing, not only when it clashes with the ground. Everywhere else the
        // wave's contract is negative -- do not contradict the bass -- and a
        // consonant free tone satisfies it; a dominant is a harmony that has to
        // be STATED, and a wave that merely avoids the ground states nothing.
        // A wave crossing into the dominant's leading tone from the lowered 6th
        // of the bar before is an augmented second, and snaps like a clash.
        const bool augmented_arrival =
            last_midi >= 0 && detail::isAugmentedSecondClass(last_midi, wave_midi, 0, mode);
        if (sub == 0 && !holds_declared_seventh &&
            (plan.seventh || augmented_arrival ||
             !isConsonantIc(wave_midi - static_cast<int>(plan.ground_pc)))) {
          const std::vector<int> pcs = barAnchorPitchClasses(plan, mode);
          const int cur_midi = degreeToMidi(degree, mode, &harmony);
          int best_midi = cur_midi;
          int best_dist = 128;
          int best_fwd_midi = cur_midi;
          int best_fwd_dist = 128;
          for (int pitch_class : pcs) {
            const int fit = fitPitchClass(pitch_class, cur_midi);
            for (int oct : {fit - 12, fit, fit + 12}) {
              if (oct < band_lo || oct > band_hi)
                continue;
              // Never snap back onto the pitch just emitted: a backward snap
              // re-attacks the previous note and reads as a stalled repeat.
              if (oct == last_midi ||
                  (last_midi >= 0 && detail::isAugmentedSecondClass(last_midi, oct, 0, mode)))
                continue;
              const int dist = std::abs(oct - cur_midi);
              if (dist < best_dist) {
                best_dist = dist;
                best_midi = oct;
              }
              if ((oct - cur_midi) * dir >= 0 && dist < best_fwd_dist) {
                best_fwd_dist = dist;
                best_fwd_midi = oct;
              }
            }
          }
          // Prefer the chord tone AHEAD of the running direction when it is
          // within a third, so the snap extends the run instead of turning it
          // back (the nearest tone behind would add a turn + repeat figure and
          // skew the melodic-interval surface away from the corpus's stepwise
          // dominance); fall back to the nearest tone either side.
          degree = midiToDegree((best_fwd_dist <= 4) ? best_fwd_midi : best_midi, mode);
        }
        MaterialNote mnote;
        mnote.start_tick = beat_tick + static_cast<Tick>(sub) * step;
        mnote.duration = step;
        mnote.pitch = static_cast<std::uint8_t>(degreeToMidi(degree, mode, &harmony));
        notes.push_back(mnote);
        last_midi = static_cast<int>(mnote.pitch);
        // Advance one diatonic step, folding direction at the band edges so the
        // line oscillates within the fixed register band.
        degree += dir;
        if (degree >= hi_deg) {
          degree = hi_deg;
          dir = -1;
        } else if (degree <= lo_deg) {
          degree = lo_deg;
          dir = 1;
        }
      }
    }
  }
}

void appendScalarWaveBar(std::vector<MaterialNote>& dst, int bar, const detail::ChordSpec& chord,
                         detail::Mode mode, int notes_per_beat, int base_midi, int ceil_midi,
                         int offset, int& prev_pitch, bool rotate_figures, bool triplet) {
  // Triplet mode subdivides every beat into six sixteenth triplets (80 ticks
  // each) instead of the `notes_per_beat` grid; the anchor + wave logic below is
  // unchanged, only the subdivision count and step duration differ.
  const int npb = triplet ? 6 : notes_per_beat;
  const int third = chord.minor ? 3 : 4;
  const int triad_pc[3] = {chord.root_pc % 12, (chord.root_pc + third) % 12,
                           (chord.root_pc + 7) % 12};
  auto is_triad = [&](int midi) {
    const int pcl = ((midi % 12) + 12) % 12;
    return pcl == triad_pc[0] || pcl == triad_pc[1] || pcl == triad_pc[2];
  };
  const int anchor_hi = ceil_midi - 6;  // leave headroom for the ascending wave.
  int anchor;
  if (prev_pitch < 0) {
    // Section's first bar: snap from the band floor shifted by the seed offset.
    anchor = base_midi;
    while (!is_triad(anchor)) {
      ++anchor;
    }
    anchor = detail::scaleUp(anchor, offset, mode, &chord);
    while (!is_triad(anchor)) {
      anchor = detail::scaleUp(anchor, 1, mode, &chord);
    }
    if (anchor > anchor_hi) {
      anchor = base_midi;
      while (!is_triad(anchor)) {
        ++anchor;
      }
    }
  } else {
    // Chain conjunctly: pick the chord tone nearest the previous bar's last
    // pitch (clamped into the wave's start window) so the bar boundary is a
    // small step rather than a leap to the band floor. In figure-rotation
    // mode the exact previous pitch is excluded: when a bar ends on a chord
    // tone the nearest candidate IS that pitch, and the resulting repeated
    // pair at nearly every bar seam piles up interval-0 mass the corpus does
    // not have (the non-rotating callers keep the legacy choice).
    const int target = std::clamp(prev_pitch, base_midi, anchor_hi);
    int best = -1;
    int best_dist = 1 << 30;
    for (int cand = base_midi; cand <= anchor_hi; ++cand) {
      if (!is_triad(cand)) {
        continue;
      }
      if (rotate_figures && cand == prev_pitch) {
        continue;
      }
      const int dist = std::abs(cand - target);
      if (dist < best_dist) {
        best_dist = dist;
        best = cand;
      }
    }
    anchor = (best >= 0) ? best : base_midi;
    while (!is_triad(anchor)) {
      ++anchor;
    }
  }
  const int notes = 4 * npb;
  std::vector<int> wave;
  wave.reserve(static_cast<std::size_t>(notes) + 2);
  // Walk up by scale steps; when the next step would cross the ceiling, fold the
  // contour back down by scale steps instead of pinning to ceil_midi. Clamping
  // to the ceiling stacked several identical peak pitches into a flat plateau
  // (an interval-0 run the texture gate caps at 4 and the melodic-interval cost
  // penalises); reflecting at the ceiling keeps the line conjunct and in-band.
  int cursor = anchor;
  int dir = 1;
  wave.push_back(cursor);
  for (int idx = 1; idx <= notes / 2; ++idx) {
    int next = (dir > 0) ? detail::scaleUp(cursor, 1, mode, &chord)
                         : detail::scaleDown(cursor, 1, mode, &chord);
    if (next > ceil_midi) {
      dir = -1;
      next = detail::scaleDown(cursor, 1, mode, &chord);
    } else if (next < base_midi) {
      dir = 1;
      next = detail::scaleUp(cursor, 1, mode, &chord);
    }
    cursor = std::clamp(next, base_midi, ceil_midi);
    wave.push_back(cursor);
  }
  for (int idx = static_cast<int>(wave.size()) - 2; idx >= 0; --idx) {
    wave.push_back(wave[static_cast<std::size_t>(idx)]);
  }
  if (rotate_figures) {
    // Bar-figure rotation over the precomputed wave (see the header note).
    // Rotation is the point: any single figure applied to every bar
    // over-concentrates the interval-bigram surface instead. The seed offset
    // phases the rotation so different seeds lay the figures over different
    // bars of the same section plan.
    const int figure_mode = (((bar + offset) % 4) + 4) % 4;
    if (figure_mode == 0) {
      // Broken-third chain: displace odd wave indices one scale step along
      // the local direction (c-d-e-f -> c-e-d-f), turning half the steps
      // into thirds while the contour endpoints stay put.
      for (std::size_t idx = 1; idx + 1 < wave.size(); idx += 2) {
        const int local_dir = (wave[idx + 1] >= wave[idx - 1]) ? 1 : -1;
        const int cand = (local_dir > 0) ? detail::scaleUp(wave[idx], 1, mode, &chord)
                                         : detail::scaleDown(wave[idx], 1, mode, &chord);
        if (cand >= base_midi && cand <= ceil_midi) {
          wave[idx] = cand;
        }
      }
    } else if (figure_mode == 1 && wave.size() > 4) {
      // One dive: from the bar's midpoint the rest of the wave shifts a
      // fourth or fifth (alternating across dive bars) toward the side with
      // register room -- an entry leap here, recovered by the next bar's
      // nearest-chord-tone anchor chain.
      const std::size_t dive_start = wave.size() / 2;
      const int degrees = (((bar + offset) / 4) % 2 == 0) ? 3 : 4;
      const bool down_ok = detail::scaleDown(wave[dive_start], degrees, mode, &chord) >= base_midi;
      for (std::size_t idx = dive_start; idx < wave.size(); ++idx) {
        const int cand = down_ok ? detail::scaleDown(wave[idx], degrees, mode, &chord)
                                 : detail::scaleUp(wave[idx], degrees, mode, &chord);
        if (cand >= base_midi && cand <= ceil_midi) {
          wave[idx] = cand;
        }
      }
    } else if (figure_mode == 2) {
      // Leap-and-cascade: leap from the band floor up to the triad tone a
      // sixth above, then fill back down by scale steps; re-leap when the
      // cascade returns to the floor. The ascending-sixth bins are the
      // corpus intervals no step wave or chord-tone sweep reaches, and the
      // classical leap-then-contrary-fill shape keeps every leap resolved.
      // The leap target is a chord tone, so the landing is consonant with a
      // sustained pedal root by construction.
      int floor_tone = base_midi;
      while (floor_tone <= ceil_midi && !is_triad(floor_tone)) {
        ++floor_tone;
      }
      int leap_to = floor_tone + 8;  // minor sixth; nudged up to the chord tone
      while (leap_to <= ceil_midi && !is_triad(leap_to)) {
        ++leap_to;
      }
      if (floor_tone <= ceil_midi && leap_to <= ceil_midi) {
        std::vector<int> cascade;
        cascade.reserve(wave.size());
        int cur = std::clamp(anchor, floor_tone, leap_to);
        cascade.push_back(cur);
        while (cascade.size() < wave.size()) {
          cur = (cur <= floor_tone) ? leap_to
                                    : std::max(detail::scaleDown(cur, 1, mode, &chord), floor_tone);
          cascade.push_back(cur);
        }
        wave = std::move(cascade);
      }
    } else if (figure_mode == 3) {
      // Arpeggio sweep: rebuild the wave stepping by triad tones instead of
      // scale steps (reflecting at the band edges like the step wave). The
      // chord-tone zigzag supplies the third/fourth interval bins no step
      // figure reaches, and every tone is consonant with the chord by
      // construction, so the sweep sits safely over a sustained pedal root.
      auto triadStep = [&](int from, int direction) {
        int cand = from + direction;
        while (cand >= base_midi - 12 && cand <= ceil_midi + 12 && !is_triad(cand)) {
          cand += direction;
        }
        return cand;
      };
      std::vector<int> arp;
      arp.reserve(wave.size());
      int arp_cursor = anchor;
      int arp_dir = 1;
      arp.push_back(arp_cursor);
      while (arp.size() < wave.size()) {
        int next = triadStep(arp_cursor, arp_dir);
        if (next > ceil_midi || next < base_midi) {
          arp_dir = -arp_dir;
          next = triadStep(arp_cursor, arp_dir);
        }
        if (next > ceil_midi || next < base_midi) {
          next = arp_cursor;  // band narrower than two triad tones (degenerate)
        }
        arp_cursor = next;
        arp.push_back(arp_cursor);
      }
      wave = std::move(arp);
    }
  }
  // Sixteenth triplets are exactly 80 ticks (kTicksPerBeat / 6, no rounding).
  const Tick step =
      triplet ? (kTicksPerBeat / 6)
              : ((notes_per_beat == 4) ? kSixteenth : ((notes_per_beat == 2) ? kEighth : kQuarter));
  int last_pitch = anchor;
  for (int beat = 0; beat < 4; ++beat) {
    for (int sub = 0; sub < npb; ++sub) {
      const int slot = beat * npb + sub;
      const Tick tick =
          barTick(bar) + static_cast<Tick>(beat) * kTicksPerBeat + static_cast<Tick>(sub) * step;
      last_pitch = wave[static_cast<std::size_t>(slot) % wave.size()];
      addNote(dst, tick, step, last_pitch);
    }
  }
  prev_pitch = last_pitch;
}

namespace {

/// @brief One beat onset of the wave line, as its anchor is chosen.
struct WaveOnset {
  const detail::ChordSpec& chord;
  detail::Mode mode;
  int voice;
  int band_lo;
  int band_hi;
  int target;     // the line's running pitch the anchor stays near.
  int line_prev;  // the line's last sounding tone (-1 = none).
  Tick tick;
  const std::vector<int>& theme_pitches;
  const std::vector<ConcurrentMotion>& motions;
  const std::vector<int>& window_pitches;
  const HarmonicPlan* plan;
  const ThemeToneRegistry& registry;
  VoiceId num_voices;
  Tick line_prev_tick;  // where `line_prev` starts.
};

/// @brief `pitch` as the local key respells a free tone at `tick`, read before the line is whole:
///        the respelling also declines a worse perfect motion or a repeated tone, which only the
///        finished line shows.
int spelledInLocalKey(const HarmonicPlan* plan, int pitch, Tick tick) {
  if (plan == nullptr || pitch < 0)
    return pitch;
  const KeyContext key = localKeyAt(*plan, tick);
  if (key.tonic_pc == plan->tonic_pc % 12 && key.is_minor == plan->is_minor)
    return pitch;
  const int bent = bendIntoKey(pitch, key, rule_helpers::chordPcsAt(*plan, tick));
  return bent == pitch || chordKeepsSpelling(*plan, tick, pitch, bent, key) ? pitch : bent;
}

/// @brief A candidate as it will sound: respelled, unless that turns a tone consonant with every
///        other voice into a dissonant one.
int soundsInLocalKey(const WaveOnset& onset, int pitch) {
  const int bent = spelledInLocalKey(onset.plan, pitch, onset.tick);
  const auto consonant = [&](int tone) {
    return std::all_of(onset.motions.begin(), onset.motions.end(),
                       [&](const ConcurrentMotion& motion) {
                         return motion.curr < 0 || isConsonantPair(tone, motion.curr);
                       });
  };
  return consonant(pitch) && !consonant(bent) ? pitch : bent;
}

Tick tickBefore(Tick tick) {
  return tick > 0 ? tick - 1 : Tick{0};
}

/// @brief The line's last tone as it will sound: respelled, unless that turns a tone consonant with
///        every voice at its own onset into a dissonant one.
int lineTailInLocalKey(const WaveOnset& onset) {
  const int bent = spelledInLocalKey(onset.plan, onset.line_prev, onset.line_prev_tick);
  bool consonant = true;
  bool bent_consonant = true;
  for (VoiceId other = 0; other < onset.num_voices; ++other) {
    const int sounding = other == static_cast<VoiceId>(onset.voice)
                             ? -1
                             : onset.registry.soundingPitchInVoice(other, onset.line_prev_tick);
    if (sounding < 0)
      continue;
    consonant = consonant && isConsonantPair(onset.line_prev, sounding);
    bent_consonant = bent_consonant && isConsonantPair(bent, sounding);
  }
  return consonant && !bent_consonant ? onset.line_prev : bent;
}

/// @brief Whether the line enters `pitch` by a melodic tritone, both tones as they will sound.
bool enteredByTritone(const WaveOnset& onset, int pitch) {
  if (onset.line_prev < 0)
    return false;
  return std::abs(soundsInLocalKey(onset, pitch) - lineTailInLocalKey(onset)) % 12 ==
         interval::kTritone;
}

/// @brief Whether `pitch` inflects a degree another voice spells otherwise at the onset or just
///        before it.
///
/// The other tone may be a theme's, which keeps its spelling, or a free one, which may not, so it
/// counts only where both readings of it cross.
bool crossesAnotherVoice(const WaveOnset& onset, int pitch) {
  if (onset.plan == nullptr)
    return false;
  const KeyContext key = localKeyAt(*onset.plan, onset.tick);
  const int own = soundsInLocalKey(onset, pitch);
  const auto crosses = [&](int other) {
    return other >= 0 && rule_helpers::isCrossRelationPc(static_cast<std::uint8_t>(own % 12),
                                                         static_cast<std::uint8_t>(other % 12),
                                                         key.tonic_pc, key.is_minor);
  };
  const auto crosses_either_way = [&](int other, Tick tick) {
    return crosses(other) && crosses(spelledInLocalKey(onset.plan, other, tick));
  };
  return std::any_of(onset.motions.begin(), onset.motions.end(),
                     [&](const ConcurrentMotion& motion) {
                       return crosses_either_way(motion.curr, onset.tick) ||
                              crosses_either_way(motion.prev, tickBefore(onset.tick));
                     });
}

/// @brief Best tone of the band that `admits` takes, consonant with every sounding voice, with no
///        fourth over it as the bass and free of every perfect-motion class; -1 when none is.
///
/// Ordered as consonantChordTone orders its clean tier: within a fifth of the running pitch, then
/// by clashes inside the sustain window, then by distance.
template <typename Admits>
int bestCleanTone(const WaveOnset& onset, const Admits& admits) {
  int ceiling = onset.band_hi;
  int floor = onset.band_lo;
  for (const ConcurrentMotion& motion : onset.motions) {
    if (motion.curr >= 0 && motion.voice < onset.voice)
      ceiling = std::min(ceiling, motion.curr);
    else if (motion.curr >= 0 && motion.voice > onset.voice)
      floor = std::max(floor, motion.curr);
  }
  if (floor > ceiling) {
    ceiling = onset.band_hi;
    floor = onset.band_lo;
  }
  int lowest = 128;
  for (const int theme : onset.theme_pitches)
    lowest = std::min(lowest, theme);
  for (const ConcurrentMotion& motion : onset.motions) {
    if (motion.curr >= 0)
      lowest = std::min(lowest, motion.curr);
  }
  const auto clean_against = [&](int pitch, int other) {
    const bool fourth_over_bass = pitch < lowest && (other - pitch) % 12 == interval::kPerfect4th;
    return isConsonantPair(pitch, other) && !fourth_over_bass;
  };
  int best = -1;
  int best_key = 0;
  for (int pitch = floor; pitch <= ceiling; ++pitch) {
    const bool clean =
        std::all_of(onset.theme_pitches.begin(), onset.theme_pitches.end(),
                    [&](int theme) { return clean_against(pitch, theme); }) &&
        std::all_of(onset.motions.begin(), onset.motions.end(),
                    [&](const ConcurrentMotion& motion) {
                      return motion.curr < 0 || clean_against(pitch, motion.curr);
                    }) &&
        worstPerfectMotionRank(onset.line_prev, pitch, onset.motions) == kMotionRankClean;
    if (!clean || !admits(pitch, lowest))
      continue;
    const int window_clashes = static_cast<int>(
        std::count_if(onset.window_pitches.begin(), onset.window_pitches.end(), [&](int sounding) {
          return !isConsonantPair(pitch, sounding) &&
                 !(isChordTonePc(onset.chord, pitch) && isChordTonePc(onset.chord, sounding));
        }));
    const int dist = std::abs(pitch - onset.target);
    const int key = (dist > 7 ? 1 << 13 : 0) + window_clashes * 128 + dist;
    if (best < 0 || key < best_key) {
      best = pitch;
      best_key = key;
    }
  }
  return best;
}

/// @brief The scale tone off the chord a bar head takes when `anchor` would strike a sound no
///        seventh chord holds; -1 when `anchor` stands.
///
/// The tone is not entered by a melodic tritone and crosses no other voice's spelling where the
/// chord tone does not.
int headOffTheChord(const WaveOnset& onset, int anchor) {
  const ConcurrentMotion* first = onset.motions.data();
  if (!strikesOutsideChord(anchor, onset.line_prev, first, first + onset.motions.size()))
    return -1;
  const bool anchor_crosses = crossesAnotherVoice(onset, anchor);
  return bestCleanTone(onset, [&](int pitch, int /*lowest*/) {
    return !isChordTonePc(onset.chord, pitch) && detail::inScale(pitch, onset.mode, &onset.chord) &&
           !enteredByTritone(onset, pitch) &&
           (anchor_crosses || !crossesAnotherVoice(onset, pitch));
  });
}

/// @brief The clean tone a beat takes in place of an `anchor` entered by a melodic tritone, clear
///        of a fourth against the lowest voice; `anchor` when it is not so entered or none exists.
int beatClearOfTritone(const WaveOnset& onset, int anchor) {
  if (!enteredByTritone(onset, anchor))
    return anchor;
  const auto doubles_seventh = [&](int pitch) {
    const auto is_seventh = [&](int tone) {
      return onset.chord.seventh && tone % 12 == detail::chordSeventhPc(onset.chord);
    };
    return is_seventh(pitch) && std::any_of(onset.motions.begin(), onset.motions.end(),
                                            [&](const ConcurrentMotion& motion) {
                                              return motion.curr >= 0 && is_seventh(motion.curr);
                                            });
  };
  const int cleaner = bestCleanTone(onset, [&](int pitch, int lowest) {
    return (isChordTonePc(onset.chord, pitch) ||
            detail::inScale(pitch, onset.mode, &onset.chord)) &&
           !doubles_seventh(pitch) && !enteredByTritone(onset, pitch) &&
           (pitch < lowest || (pitch - lowest) % 12 != interval::kPerfect4th);
  });
  return cleaner < 0 ? anchor : cleaner;
}

}  // namespace

WaveVetoStats& waveVetoStats() {
  // Per-thread so concurrent compositions on distinct handles share no storage.
  thread_local WaveVetoStats stats;
  return stats;
}

void appendFigurationWaveBar(ThemeToneRegistry& registry, FigurationSection& section, int bar,
                             int voice, const detail::ChordSpec& chord, detail::Mode mode,
                             int notes_per_beat, int offset, int& prev_anchor, int band_lo,
                             int band_hi, VoiceId num_voices, bool cadential_close,
                             const HarmonicPlan* plan, bool head_on_chord) {
  // Register centre for the wave: a few scale degrees above the band floor,
  // shifted by the seed offset, kept clear of the band ceiling so a stepwise
  // fill never runs out of band. The per-beat anchor chain is gently pulled
  // back toward this centre so the conjunct walk cannot drift out of band.
  int center = detail::scaleUp(band_lo, offset + 2, mode, &chord);
  if (center > band_hi - 4) {
    center = detail::scaleUp(band_lo, offset, mode, &chord);
  }
  if (prev_anchor <= 0) {
    // Section seam: a fresh figuration span has no threaded anchor, but this
    // voice may have sounded right up to this bar in a previous span (a theme
    // entry or earlier figuration). The audible "previous pitch" for the
    // parallel judgment is that note, not the synthetic register centre --
    // with the centre a seam arrival can land an undetectable parallel
    // against another voice moving across the same seam.
    const int sounding =
        registry.soundingPitchInVoice(static_cast<VoiceId>(voice), barTick(bar) - kSixteenth);
    prev_anchor = (sounding >= 0) ? sounding : center;
  }
  const Tick step =
      (notes_per_beat == 4) ? kSixteenth : ((notes_per_beat == 2) ? kTicksPerBeat / 2 : kQuarter);
  std::vector<int> theme_pitches;
  // The line is a triangular scalar wave: it walks one scale step per note in a
  // single direction, reverses when it reaches the top or bottom of a working
  // band centred on `center`, and snaps each beat onset to the nearest consonant
  // chord tone (so the on-beat verticals stay consonant and the bar downbeat is a
  // genuine chord tone). Because the motion is one scale step per note, every
  // consecutive interval is a step except the small (third-sized) snap to a chord
  // tone at the beat onset -- the corpus melodic-interval mass is on steps.
  // Mutable: the window stretches to contain a beat anchor snapped outside it
  // (see the anchor commit below).
  int wave_lo = std::max(band_lo, center - 5);
  int wave_hi = std::min(band_hi, center + 5);
  // Walking cursor and direction, threaded across bars via prev_anchor's sign
  // (positive magnitude is the pitch; an even/odd parity is not stored, so the
  // direction restarts upward each bar -- the wave still reverses within a bar at
  // the band edges, which is what keeps consecutive bars from a sawtooth jump).
  int cursor = std::clamp(prev_anchor, wave_lo, wave_hi);
  int dir = (cursor <= center) ? 1 : -1;
  // Per-bar figure rotation. A purely stepwise wave over-concentrates the
  // melodic-interval surface on seconds (the corpus writes more skips and
  // leaps than steps), so the bar figure rotates:
  // a broken-third chain (c-e-d-f-e-g), one fourth/fifth dive per bar, and
  // the plain wave. Rotation matters as much as the figures themselves --
  // applying any single figure to every bar over-concentrates the interval
  // BIGRAM surface instead.
  const int figure_mode = ((bar % 3) + 3) % 3;
  // Prevailing direction of the broken-third arc. Tracked separately from
  // `dir` (which commits to whatever the vetted step actually did) so the
  // chain keeps its net slope until it reflects at the working band edge.
  int arc_dir = dir;
  auto stepScale = [&](int from, int direction) {
    return direction > 0 ? detail::scaleUp(from, 1, mode, &chord)
                         : detail::scaleDown(from, 1, mode, &chord);
  };
  // Fold a clamped candidate back into the diatonic set, stepping toward the
  // roomier side of [lo, hi]. The voice-band edges themselves are chromatic
  // pitches (V1 spans Eb3..F#4), so a bare clamp to an edge would emit a
  // chromatic figuration tone; when the window has no diatonic member the
  // original candidate is kept (a window that tight pins against another
  // voice, where the unison-class tone is at least order-safe).
  auto foldIntoScale = [&](int candidate, int lo, int hi) {
    int folded = candidate;
    while (!detail::inScale(folded, mode, &chord)) {
      folded += (hi - folded >= folded - lo) ? 1 : -1;
      if (folded < lo || folded > hi) {
        return candidate;
      }
    }
    return folded;
  };
  // Walk `degrees` scale steps from `from_pitch` along `direction`, mirroring
  // at the working band edges (like the single-step wave) and clamping to the
  // voice band.
  auto leapScale = [&](int from_pitch, int degrees, int direction) {
    int candidate = direction > 0 ? detail::scaleUp(from_pitch, degrees, mode, &chord)
                                  : detail::scaleDown(from_pitch, degrees, mode, &chord);
    if (candidate > wave_hi || candidate < wave_lo) {
      candidate = direction > 0 ? detail::scaleDown(from_pitch, degrees, mode, &chord)
                                : detail::scaleUp(from_pitch, degrees, mode, &chord);
    }
    return foldIntoScale(std::clamp(candidate, band_lo, band_hi), band_lo, band_hi);
  };
  int last_pitch = cursor;
  // Last pitch this call actually emitted (-1 until the first note), used to
  // re-judge the beat anchor at the audible sub-beat grain below.
  int prev_emitted = -1;
  // Rolling window of the last four pitches emitted this bar. The wobble
  // breaker below uses it to detect a line that degenerated into a two-pitch
  // oscillation; a trailing window (rather than the whole bar) keeps the
  // detection blind to a bar-initial tone carried over from the previous bar.
  int recent_pitches[4] = {-1, -1, -1, -1};
  int emitted_count = 0;
  // The last three DISTINCT pitches, oldest first, used to see the shake at the
  // grain the ear hears it: a tone restated on the next subdivision is one
  // sound, not two, since the span coalesces consecutive same pitches before
  // anything hears them. Kept apart from the window above, which counts
  // emissions because the beat-grain breaker is calibrated on them.
  int heard[3] = {-1, -1, -1};
  // Whether taking `cand` would put a fourth note on a two-pitch alternation:
  // a-b-a and back to b. The plain neighbour return a-b-a is not one -- it is
  // an ordinary figure -- so three notes are never enough to say.
  auto completes_shake = [&heard](int cand) {
    return heard[0] >= 0 && heard[0] == heard[2] && heard[1] != heard[2] && cand == heard[1];
  };
  // This line's previous beat anchor, used to judge whether the next anchor
  // moves in parallel with an earlier voice. Seeded from prev_anchor (the prior
  // bar's last anchor) so the bar-boundary beat is also parallel-checked.
  int line_prev_anchor = (prev_anchor > 0) ? prev_anchor : -1;
  std::vector<ConcurrentMotion> motions;
  std::vector<int> window_pitches;
  bool head_left_chord = false;
  for (int beat = 0; beat < 4; ++beat) {
    const Tick beat_tick = barTick(bar) + static_cast<Tick>(beat) * kTicksPerBeat;
    registry.concurrentThemePitches(beat_tick, static_cast<VoiceId>(voice), theme_pitches);
    // Sample the earlier voices one sixteenth (the finest stride any line uses)
    // before the onset. A beat-wide window reads a sixteenth-note voice four
    // notes back and can miss (or invent) the audible motion into this onset.
    // The line's own "from" is likewise the last emitted sub-beat note when one
    // exists, not the previous beat anchor.
    //
    // A sixteenth is the finest stride, not the finest onset grid: material laid
    // on the subject's own rhythm attacks between sixteenths, and the vertical
    // rules read the union of every voice's onsets. At those few places this
    // names a motion nothing downstream looks at, while the pair that does ship
    // goes unjudged. The union onset is the faithful reading and it is not free:
    // taking it moves every anchor in the fugue family, and by the reference
    // corpus's own per-class rates the hidden perfects and anti-parallels that
    // costs outweigh the second inversions it removes.
    registry.concurrentMotions(beat_tick - kSixteenth, beat_tick, static_cast<VoiceId>(voice),
                               num_voices, motions);
    const int audible_from = (prev_emitted >= 0) ? prev_emitted : line_prev_anchor;
    // Pitches already-placed voices attack INSIDE this anchor's sustain window
    // (after the onset). A quarter-note anchor under an earlier eighth-note
    // line can be onset-consonant yet sustained against a dissonant mid-beat
    // attack above it; consonantChordTone uses these as a tie-breaker.
    window_pitches.clear();
    for (Tick slot = beat_tick + kSixteenth; slot < beat_tick + step; slot += kSixteenth) {
      for (VoiceId other = 0; other < num_voices; ++other) {
        if (other == static_cast<VoiceId>(voice)) {
          continue;
        }
        const int sounding = registry.soundingPitchInVoice(other, slot);
        if (sounding >= 0) {
          window_pitches.push_back(sounding);
        }
      }
    }
    // Snap the beat onset to the nearest consonant, parallel-free anchor tone
    // (a chord tone on the downbeat, any diatonic tone off the downbeat).
    int anchor = consonantChordTone(chord, voice, band_lo, band_hi, cursor, theme_pitches,
                                    audible_from, motions, mode, beat == 0, window_pitches,
                                    /*parallel_free_over_consonant=*/true);
    const Tick line_prev_tick =
        section.notes.empty() ? tickBefore(beat_tick) : section.notes.back().start_tick;
    const WaveOnset onset{chord,          mode,         voice,     band_lo,       band_hi,
                          cursor,         audible_from, beat_tick, theme_pitches, motions,
                          window_pitches, plan,         registry,  num_voices,    line_prev_tick};
    if (beat == 0) {
      const int off_chord = head_on_chord ? -1 : headOffTheChord(onset, anchor);
      if (off_chord >= 0) {
        anchor = off_chord;
        head_left_chord = true;
        section.off_chord_anchor_ticks.push_back(beat_tick);
      }
    } else if (head_left_chord) {
      anchor = beatClearOfTritone(onset, anchor);
    }
    int snapped = std::clamp(anchor, band_lo, band_hi);
    // consonantChordTone relaxes parallel avoidance when every admissible
    // chord tone is parallel-tied (its second/third preference tiers), so the
    // snap can still land a parallel. Displace it to the nearest chord tone
    // that is consonant with the sounding theme tones and parallel-free; the
    // snap stands when no such tone exists within a fifth.
    if (audible_from >= 0) {
      // Voice-ordering window, shared by both displacements below. Either one
      // may move the anchor several semitones off the tone consonantChordTone
      // vetted, and that selector is the only thing holding the per-tick order
      // V0 >= V1 >= V2 -- so a displacement that ignores the window trades a
      // parallel for a crossed voice, which is the worse fault and a harder one
      // to see, since it surfaces only once the bands are tight enough.
      int order_ceiling = band_hi;
      int order_floor = band_lo;
      for (const ConcurrentMotion& motion : motions) {
        if (motion.curr < 0) {
          continue;
        }
        if (motion.voice < voice) {
          order_ceiling = std::min(order_ceiling, motion.curr);
        } else if (motion.voice > voice) {
          order_floor = std::max(order_floor, motion.curr);
        }
      }
      // A degenerate window (a concurrent voice already outside this band's
      // order) would reject every candidate, so it falls back to the band and
      // lets the displacement work as it did before the window existed.
      const bool order_window_usable = order_floor <= order_ceiling;
      auto within_order = [&](int cand) {
        return !order_window_usable || (cand >= order_floor && cand <= order_ceiling);
      };
      // The true parallel and the hidden perfect are ranked, not pooled. A
      // candidate here has to be a triad tone, inside the band, inside the voice
      // order window, and consonant with every sounding theme tone all at once,
      // and against two or three concurrent lines that leaves a set small enough
      // that every member is often at least a hidden perfect. Pooling the two
      // made the displacement find nothing admissible at exactly those onsets
      // and keep the true parallel it was called to remove -- the worse of the
      // two faults, held in order to avoid the milder one.
      //
      // The contrary classes are on the scale for the same reason. This
      // displacement is called to remove a same-direction perfect and it reaches
      // its replacement by moving the tone, which regularly turns the motion
      // round rather than removing it -- so a scale that stopped at the
      // same-direction classes would let the repair answer a rising line by
      // leaping down onto the perfect it had just left, and count that clean.
      // The beat-anchor selector one call above refuses exactly that, and this
      // pass would then undo the refusal. The contrary repeat sits worst of the
      // three payable classes and the battuta cheapest, which is the order the
      // reference corpus gives them once each overshoot is scaled by the spread
      // its class occupies there.
      auto anchor_fault_rank = [&](int cand) {
        return worstPerfectMotionRank(audible_from, cand, motions);
      };
      const int snapped_rank = anchor_fault_rank(snapped);
      if (snapped_rank != kMotionRankClean) {
        auto admissible = [&](int cand, int accept) {
          if (cand < band_lo || cand > band_hi || cand == snapped || !within_order(cand)) {
            return false;
          }
          // A chord tone at every beat, not only the downbeat. The selector one
          // call above takes any diatonic tone off the downbeat, and matching
          // that latitude here looks like the obvious symmetry -- but the
          // selector reaches its off-beat tones through a consonance test
          // against what is sounding, while a bare diatonic tone off the chord
          // is still judged against the harmonic plan downstream. Widening this
          // set to in-scale tones bought one class of perfect approach with
          // another plus a strong-beat dissonance at every onset it moved.
          if (!isChordTonePc(chord, cand)) {
            return false;
          }
          for (const int sounding : theme_pitches) {
            if (!isConsonantPair(cand, sounding)) {
              return false;
            }
          }
          return anchor_fault_rank(cand) <= accept;
        };
        // Accept levels ascend, so a fully clean tone anywhere in reach beats a
        // hidden one that happens to sit closer.
        for (int accept = kMotionRankClean; accept < snapped_rank; ++accept) {
          bool placed = false;
          for (int dist = 1; dist <= 7 && !placed; ++dist) {
            for (const int sgn : {-1, 1}) {
              const int cand = snapped + sgn * dist;
              if (admissible(cand, accept)) {
                snapped = cand;
                placed = true;
                ++waveVetoStats().anchor_parallel_displaced;
                break;
              }
            }
          }
          if (placed) {
            break;
          }
        }
        // Bar-head escape. The displacement above may only offer triad tones,
        // because the bar downbeat is the one onset the Validator holds to a
        // chord tone. Against a theme entry walking through non-chord tones --
        // the normal condition of the style, not a defect in the entry -- those
        // three pitch classes can all be blocked at once, and then the line
        // ships the true parallel it was called to remove. Take the nearest free
        // diatonic tone instead, but only after a full-band scan proves no triad
        // tone would do: the exemption this records is a proof of exhaustion,
        // not a general licence to leave the chord.
        if (beat == 0 && anchor_fault_rank(snapped) == kMotionRankParallel) {
          auto anchor_free = [&](int cand) {
            if (cand < band_lo || cand > band_hi || !within_order(cand)) {
              return false;
            }
            for (const int sounding : theme_pitches) {
              if (!isConsonantPair(cand, sounding)) {
                return false;
              }
            }
            return anchor_fault_rank(cand) == kMotionRankClean;
          };
          bool chord_tone_available = false;
          for (int cand = band_lo; cand <= band_hi && !chord_tone_available; ++cand) {
            if (!isChordTonePc(chord, cand)) {
              continue;
            }
            chord_tone_available = anchor_free(cand);
          }
          if (!chord_tone_available) {
            // A tone the sustain window grinds against is worse than a quiet
            // one, so a clash-free escape is taken first; it is not worse than
            // the parallel it replaces, so a clashing one is still taken over
            // shipping that. The two are ranked rather than pooled. Against a
            // theme walking in seconds this vocabulary is regularly clash-free
            // nowhere, and a veto then hands the onset back to the parallel --
            // paying the cardinal prohibition to avoid a passing second, which
            // the reference corpus writes constantly and in the same texture.
            auto grinds = [&](int cand) {
              for (const int sounding : window_pitches) {
                const int ivc = std::abs(cand - sounding) % 12;
                if (ivc == 1 || ivc == 6 || ivc == 11) {
                  return true;
                }
              }
              return false;
            };
            const int span = std::max(band_hi - snapped, snapped - band_lo);
            bool relaxed = false;
            for (const bool allow_grind : {false, true}) {
              if (relaxed) {
                break;
              }
              for (int dist = 1; dist <= span && !relaxed; ++dist) {
                for (const int sgn : {-1, 1}) {
                  const int cand = snapped + sgn * dist;
                  if (!detail::inScale(cand, mode, &chord) || !anchor_free(cand)) {
                    continue;
                  }
                  if (!allow_grind && grinds(cand)) {
                    continue;
                  }
                  snapped = cand;
                  section.relaxed_anchor_ticks.push_back(beat_tick);
                  ++waveVetoStats().anchor_parallel_displaced;
                  relaxed = true;
                  break;
                }
              }
            }
          }
        }
        // Both displacements are allowed to come back empty, and when they do the
        // onset ships the fault they were called to remove. That is the one
        // outcome the intervention counters cannot show, so it is counted here.
        if (anchor_fault_rank(snapped) != kMotionRankClean) {
          ++waveVetoStats().anchor_fault_held;
        }
      }
      // Wobble breaker: the theme-consonance, harshness, and parallel vetoes
      // can shrink the working window's admissible set to two tones (typical
      // against a sounding theme entry, where the scale degree above strikes a
      // seventh and the neighbour below a second), locking the line into an
      // a-b-a-b oscillation. When the last four emitted pitches sit on at
      // most two values and the snapped anchor would stay on them, displace
      // the anchor to a farther chord tone -- order-safe against concurrent
      // voices, consonant with the sounding theme tones, clash-free in the
      // sustain window, parallel-free, and no worse on the fault ranking than
      // staying, clean tones first -- so the bar states the chord in a new
      // register instead of wobbling.
      int bar_pitch_a = -1;
      int bar_pitch_b = -1;
      bool trailing_locked = emitted_count >= 4;
      for (int i = 0; trailing_locked && i < 4; ++i) {
        const int p = recent_pitches[i];
        if (p == bar_pitch_a || p == bar_pitch_b) {
          continue;
        }
        if (bar_pitch_a < 0) {
          bar_pitch_a = p;
        } else if (bar_pitch_b < 0) {
          bar_pitch_b = p;
        } else {
          trailing_locked = false;
        }
      }
      if (beat >= 2 && trailing_locked && (snapped == bar_pitch_a || snapped == bar_pitch_b)) {
        auto escape_ok = [&](int cand, int accept) {
          if (cand < band_lo || cand > band_hi || cand < order_floor || cand > order_ceiling) {
            return false;
          }
          if (cand == bar_pitch_a || cand == bar_pitch_b) {
            return false;
          }
          if (!isChordTonePc(chord, cand)) {
            return false;
          }
          for (const int sounding : theme_pitches) {
            if (!isConsonantPair(cand, sounding)) {
              return false;
            }
          }
          for (const int sounding : window_pitches) {
            const int ic = std::abs(cand - sounding) % 12;
            if (ic == 1 || ic == 6 || ic == 11) {
              return false;
            }
          }
          if (audible_from >= 0) {
            for (const ConcurrentMotion& motion : motions) {
              if (formsPerfectParallel(audible_from, cand, motion.prev, motion.curr)) {
                return false;
              }
            }
          }
          return anchor_fault_rank(cand) <= accept;
        };
        // The escape may not carry a fault the anchor it replaces does not; a
        // contrary arrival at a perfect interval is no cure for a shake.
        const int stay_rank = anchor_fault_rank(snapped);
        bool placed = false;
        for (int accept = kMotionRankClean; accept <= stay_rank && !placed; ++accept) {
          for (int dist = 3; dist <= 12 && !placed; ++dist) {
            for (const int sgn : {1, -1}) {
              const int cand = snapped + sgn * dist;
              if (escape_ok(cand, accept)) {
                snapped = cand;
                placed = true;
                break;
              }
            }
          }
        }
        if (placed) {
          ++waveVetoStats().wobble_breaker_fired;
        }
      }
    }
    cursor = snapped;
    // The consonance / parallel constraints can snap the anchor outside the
    // working wave window. Stretch the window to contain it: with the cursor
    // outside, every wave step would reflect onto the single pitch one step
    // back toward the window -- no alternative candidates -- so the parallel
    // veto would have nothing to displace to.
    if (cursor < wave_lo || cursor > wave_hi) {
      ++waveVetoStats().window_expanded;
    }
    wave_lo = std::min(wave_lo, cursor);
    wave_hi = std::max(wave_hi, cursor);
    line_prev_anchor = cursor;
    if (cadential_close && beat == 2) {
      // Cadential close: the bar's second half sounds as ONE held anchor tone
      // (a half note on the mid-bar strong beat) instead of the running
      // subdivision, so the ornament pass has the strong-beat quarter-or-longer
      // top note the mandatory section-cadence trill needs. The tone is the
      // wave's own vetted beat anchor, additionally checked for consonance
      // against every theme tone sounding ANYWHERE inside the held half-bar
      // window: a sustained anchor can be onset-consonant yet clash with a theme
      // note that attacks mid-window.
      const Tick held_dur = kTicksPerBar / 2;
      const Tick held_end = barTick(bar) + kTicksPerBar;
      // Theme tones sounding anywhere in the held window, sampled on the eighth
      // grid (the finest stride a concurrent theme entry uses here).
      std::vector<int> held_theme;
      std::vector<int> slot_theme;
      for (Tick slot = beat_tick; slot < held_end; slot += kEighth) {
        registry.concurrentThemePitches(slot, static_cast<VoiceId>(voice), slot_theme);
        for (const int tone : slot_theme) {
          held_theme.push_back(tone);
        }
      }
      // Harshness against the held window uses the wave's sustain-vet
      // definition: a minor 2nd / tritone / major 7th (interval class 1 / 6 /
      // 11) is rejected.
      auto held_is_harsh = [&](int cand) {
        for (const int tone : held_theme) {
          const int ic = std::abs(cand - tone) % 12;
          if (ic == 1 || ic == 6 || ic == 11) {
            return true;
          }
        }
        return false;
      };
      int held_pitch = -1;
      if (!held_is_harsh(snapped)) {
        held_pitch = snapped;
      } else {
        // The vetted onset anchor clashes with a mid-window theme attack:
        // displace it to the nearest chord tone that is band-confined,
        // order-safe against the concurrent voices, theme-consonant at the
        // onset, parallel-free, and clean across the whole held window.
        int order_ceiling = band_hi;
        int order_floor = band_lo;
        for (const ConcurrentMotion& motion : motions) {
          if (motion.curr < 0) {
            continue;
          }
          if (motion.voice < voice) {
            order_ceiling = std::min(order_ceiling, motion.curr);
          } else if (motion.voice > voice) {
            order_floor = std::max(order_floor, motion.curr);
          }
        }
        auto held_ok = [&](int cand) {
          if (cand < band_lo || cand > band_hi || cand < order_floor || cand > order_ceiling) {
            return false;
          }
          if (!isChordTonePc(chord, cand)) {
            return false;
          }
          for (const int sounding : theme_pitches) {
            if (!isConsonantPair(cand, sounding)) {
              return false;
            }
          }
          if (audible_from >= 0) {
            for (const ConcurrentMotion& motion : motions) {
              if (formsPerfectParallel(audible_from, cand, motion.prev, motion.curr)) {
                return false;
              }
            }
          }
          return !held_is_harsh(cand);
        };
        for (int dist = 1; dist <= 7 && held_pitch < 0; ++dist) {
          for (const int sgn : {-1, 1}) {
            const int cand = snapped + sgn * dist;
            if (held_ok(cand)) {
              held_pitch = cand;
              break;
            }
          }
        }
      }
      if (held_pitch >= 0) {
        addNote(section.notes, beat_tick, held_dur, held_pitch);
        registry.record(beat_tick, static_cast<VoiceId>(voice), held_pitch, held_dur);
        prev_anchor = held_pitch;
        return;
      }
      // No clean held tone exists: fall through to the normal running wave for
      // the second half (the trill site is simply absent for this seed;
      // validation stays green).
    }
    for (int sub = 0; sub < notes_per_beat; ++sub) {
      const Tick tick =
          barTick(bar) + static_cast<Tick>(beat) * kTicksPerBeat + static_cast<Tick>(sub) * step;
      const Tick prev_tick = tick - step;
      int pitch;
      if (sub == 0) {
        pitch = cursor;
      } else {
        const int from = cursor;
        // Default the next wave note one scale step in the running direction,
        // reversing at the working band edges so the line stays conjunct.
        auto step_from = [&](int direction) {
          int candidate = stepScale(from, direction);
          if (candidate > wave_hi) {
            candidate = stepScale(from, -1);
          } else if (candidate < wave_lo) {
            candidate = stepScale(from, 1);
          }
          return foldIntoScale(std::clamp(candidate, band_lo, band_hi), band_lo, band_hi);
        };
        int next;
        bool dived = false;
        if (figure_mode == 0) {
          // Broken-third chain: a scale-third along the arc on odd subs, a
          // single step back on even subs -- net one step per pair, so the bar
          // keeps the wave's slope while gaining third vocabulary.
          if (sub % 2 == 1) {
            next = leapScale(from, 2, arc_dir);
            if ((next - from) * arc_dir < 0) {
              arc_dir = -arc_dir;  // the third reflected at the band edge
            }
          } else {
            next = leapScale(from, 1, -arc_dir);
          }
          if (next == from) {
            next = step_from(dir);
          }
        } else if (figure_mode == 1 && beat == 2 && sub == 1) {
          // One dive per bar: a fourth or fifth along the running direction
          // (alternating across successive dive bars), filling the corpus's
          // leap bins; the following steps and the next beat's consonant
          // anchor snap recover the register.
          const int dive_degrees = ((bar / 3) % 2 == 0) ? 3 : 4;
          next = leapScale(from, dive_degrees, dir);
          dived = true;
          if (next == from) {
            next = step_from(dir);
          }
        } else {
          next = step_from(dir);
        }
        // Parallel-aware wave: if this step lands a same-direction perfect 5th/8th
        // against an earlier voice's concurrent motion, reverse direction (still a
        // single scale step, so the line stays conjunct). The previous pitch is
        // sampled one sixteenth back -- the finest stride any line uses -- so an
        // eighth/quarter-stride wave hears an already-placed sixteenth line's
        // actual motion into this onset, not a pitch from its own stride back.
        registry.concurrentMotions(tick - kSixteenth, tick, static_cast<VoiceId>(voice), num_voices,
                                   motions);
        // How badly a candidate meets the concurrently moving voices, ranked by
        // how much the ear and the reference corpus mind. Ranking rather than
        // pooling matters here: escaping a parallel by reversing direction turns
        // same-direction motion into contrary motion, which is exactly how an
        // anti-parallel is made -- so a guard blind to that class does not
        // remove the fault, it relabels it.
        // The true parallel and the hidden perfect sit on SEPARATE rungs. The
        // escape vocabulary here is three tones wide and clamped to the wave
        // band, so two lines in rhythmic lockstep regularly leave every one of
        // them at least a hidden perfect; pooling the two rungs then rejects the
        // whole vocabulary and the wave emits what it was already holding --
        // including a true parallel it could have traded for a hidden one.
        // The contrary arrival is the dearest of the three payable classes, not
        // the middle one. The reference corpus writes it far more sparingly than
        // it writes either the hidden perfect or the battuta, so scaled by the
        // spread each class occupies there it costs several times what they do,
        // and a wave that steps off a hidden perfect onto a contrary arrival has
        // paid more than it saved.
        auto step_rank = [&](int cand) { return worstPerfectMotionRank(from, cand, motions); };
        // Whether a tone clashes sharply, or chains a second or seventh, with another voice while
        // it sounds.
        auto wave_is_harsh = [&](int cand) {
          for (VoiceId other = 0; other < num_voices; ++other) {
            if (other == static_cast<VoiceId>(voice)) {
              continue;
            }
            for (Tick slot = tick; slot < tick + step; slot += kSixteenth) {
              const int sounding = registry.soundingPitchInVoice(other, slot);
              if (sounding < 0) {
                continue;
              }
              const int ic = std::abs(cand - sounding) % 12;
              if (ic == 1 || ic == 6 || ic == 11) {
                return true;
              }
              // Parallel-dissonance chain: a 2nd/7th arrival is acceptable as an
              // isolated passing tone, but not when the previous sub-beat against
              // the same voice was already dissonant (consecutive 2nds/7ths/9ths
              // read as a broken duet rather than passing motion).
              if (ic == 2 || ic == 10) {
                const int prev_sounding = registry.soundingPitchInVoice(other, prev_tick);
                if (prev_sounding >= 0) {
                  const int prev_ic = std::abs(from - prev_sounding) % 12;
                  if (prev_ic == 1 || prev_ic == 2 || prev_ic == 6 || prev_ic == 10 ||
                      prev_ic == 11) {
                    return true;
                  }
                }
              }
            }
          }
          return false;
        };
        // The bass's dive is a fourth or a fifth by turns. In major a tritone gives way to the
        // other of the two where that one meets the voices alike and leaves no tone of the chord.
        // In minor the bass's tritones are already at the low end of Bach's rate, so they stay.
        if (dived && mode == detail::Mode::Major && voice + 1 == num_voices &&
            std::abs(next - from) % interval::kOctave == interval::kTritone) {
          const int fourth_or_fifth = ((bar / 3) % 2 == 0) ? 4 : 3;
          const int other = leapScale(from, fourth_or_fifth, next > from ? 1 : -1);
          if (wave_is_harsh(other) == wave_is_harsh(next) &&
              (isChordTonePc(chord, other) || !isChordTonePc(chord, next)))
            next = other;
        }
        const int next_rank = step_rank(next);
        if (next_rank != kMotionRankClean) {
          ++waveVetoStats().step_parallel_adjusted;
          // The reversed step first, then a third-skip in either direction --
          // two diatonic stepwise lines in rhythmic lockstep fault on both
          // single steps systematically. Candidates are tried in ascending
          // acceptance, so a clean tone later in the list still beats a merely
          // better one earlier in it, and nothing is taken that does not improve
          // on what the wave was about to emit.
          //
          // The reversed step gives up its place when it would complete a
          // two-pitch alternation. Escaping a fault by turning round is how the
          // wave arrives at a shake in the first place: turn round on every
          // other note and the line states two pitches and nothing else. The
          // skip is tried at the SAME acceptance level, so this reorders two
          // candidates the escape already holds equal and never buys the change
          // with a worse approach.
          const int reversed = step_from(-dir);
          const int skip_up = detail::scaleUp(from, 2, mode, &chord);
          const int skip_down = detail::scaleDown(from, 2, mode, &chord);
          bool escaped = false;
          for (int accept = kMotionRankClean; accept < next_rank && !escaped; ++accept) {
            if (step_rank(reversed) <= accept && !completes_shake(reversed)) {
              dir = -dir;
              next = reversed;
              escaped = true;
              break;
            }
            for (const int skip :
                 {(dir > 0) ? skip_up : skip_down, (dir > 0) ? skip_down : skip_up}) {
              // Judged against the voice band, not the working wave window. The
              // window is a conjunctness device -- it keeps the ordinary walk
              // from wandering -- and this branch is not the ordinary walk: it
              // only runs once the default step has already faulted. Holding the
              // escape to the window rejects a perfectly clean skip for sitting
              // a tone outside it and ships the parallel instead, which is the
              // window enforcing a smaller preference at the cost of the larger
              // rule. The window then stretches to contain what was taken, the
              // same way the beat anchor's does, so the following steps do not
              // reflect straight back off an edge the line is already past.
              if (skip < band_lo || skip > band_hi) {
                continue;
              }
              if (step_rank(skip) <= accept) {
                next = skip;
                wave_lo = std::min(wave_lo, next);
                wave_hi = std::max(wave_hi, next);
                escaped = true;
                break;
              }
            }
          }
          // The shake is a preference and the perfect-motion prohibition is not:
          // where holding the reversed step back left the escape with nothing,
          // it is taken anyway rather than ship the fault it was called to
          // remove.
          if (!escaped && step_rank(reversed) < next_rank) {
            dir = -dir;
            next = reversed;
          }
        }
        // Harshness-aware wave: a passing tone that lands a minor 2nd, tritone,
        // or major 7th against a concurrently sounding earlier voice is the
        // sharpest off-beat clash two independent wave lines can produce. Every
        // sixteenth slot the candidate sounds through is scanned, so a slower
        // line cannot sustain into a clash an already-placed faster line lands
        // mid-duration. Reverse direction (still a single scale step) when the
        // reversed step is both parallel-free and clash-free; milder seconds /
        // sevenths are left alone so ordinary passing motion over a sustained
        // tone survives.
        // A replacement may not be worse on the fault ranking than the tone it
        // replaces. The escape above has usually just settled that tone, and
        // buying relief from a passing second with a perfect-motion fault
        // inverts the order the whole selector is built on -- the same argument
        // this file makes when it lets a clash stand rather than ship a
        // parallel, applied to the milder classes. When the tone being replaced
        // already carries a fault, a replacement carrying no more than the same
        // one is still available, so the constrained onsets keep their escape.
        const int harsh_rank = step_rank(next);
        if (harsh_rank < kMotionRankHidden && wave_is_harsh(next)) {
          ++waveVetoStats().step_harsh_adjusted;
          const int reversed = step_from(-dir);
          const bool reversed_ok = step_rank(reversed) <= harsh_rank && !wave_is_harsh(reversed);
          // As in the parallel escape above, the reversed step yields to the
          // skip where it would complete a two-pitch alternation -- both are
          // equally admissible there, and turning round on every other note is
          // how the wave writes a shake.
          bool skipped = false;
          if (!reversed_ok || completes_shake(reversed)) {
            // Both single steps clash (or the reversed step lands a parallel):
            // try a third-skip in either direction before accepting the clash.
            // A scale-third skip is the smallest non-step move and reads as an
            // ordinary chord-tone skip inside figuration.
            for (const int skip_dir : {dir, -dir}) {
              const int skip = (skip_dir > 0) ? detail::scaleUp(from, 2, mode, &chord)
                                              : detail::scaleDown(from, 2, mode, &chord);
              if (skip < wave_lo || skip > wave_hi) {
                continue;
              }
              if (step_rank(skip) <= harsh_rank && !wave_is_harsh(skip)) {
                next = skip;
                skipped = true;
                break;
              }
            }
          }
          if (!skipped && reversed_ok) {
            dir = -dir;
            next = reversed;
          }
        }
        // Keep the per-tick voice order V0 >= V1 >= V2: clamp the wave note below
        // every concurrent lower-index voice and above every concurrent
        // higher-index voice so a wide verbatim entry cannot be crossed.
        int order_ceiling = band_hi;
        int order_floor = band_lo;
        for (const ConcurrentMotion& motion : motions) {
          if (motion.curr < 0) {
            continue;
          }
          if (motion.voice < voice) {
            order_ceiling = std::min(order_ceiling, motion.curr);
          } else if (motion.voice > voice) {
            order_floor = std::max(order_floor, motion.curr);
          }
        }
        if (order_floor <= order_ceiling) {
          // The window edges are other voices' actual pitches (possibly
          // chromatic theme tones), so a pinned note is folded back to a
          // diatonic tone inside the window when one exists.
          const int unclamped = next;
          next = foldIntoScale(std::clamp(next, order_floor, order_ceiling),
                               std::max(order_floor, band_lo), std::min(order_ceiling, band_hi));
          if (next != unclamped) {
            ++waveVetoStats().order_clamp_changed;
          }
          // Clamping can pin the note to a window edge and repeat the previous
          // pitch; if the window still has room, step to the nearest distinct
          // diatonic tone inside it so the line never stalls into a long run.
          if (next == from && order_floor < order_ceiling) {
            int up = stepScale(from, 1);
            int down = detail::scaleDown(from, 1, mode, &chord);
            if (up <= order_ceiling && up != from) {
              next = up;
            } else if (down >= order_floor && down != from) {
              next = down;
            }
          }
        }
        // Last resort for a true parallel the escape, the clash relief and the
        // order clamp left standing, judged at the union onset the validator
        // pairs: any in-window tone, a passing clash or holding the previous
        // tone included, is the smaller fault.
        {
          std::vector<ConcurrentMotion> union_motions;
          unionOnsetMotions(registry, tick, static_cast<VoiceId>(voice), num_voices, union_motions);
          if (worstPairFault(from, next, union_motions) == PairFault::kStrict) {
            const int window_lo = std::max(order_floor, band_lo);
            const int window_hi = std::min(order_ceiling, band_hi);
            MaterialPairChooser chooser(from, union_motions);
            for (int cand = next - 7; cand <= next + 7; ++cand) {
              if (cand >= window_lo && cand <= window_hi && cand != from &&
                  detail::inScale(cand, mode, &chord)) {
                chooser.offer(cand, std::abs(cand - next) + (wave_is_harsh(cand) ? 16 : 0));
              }
            }
            if (from >= window_lo && from <= window_hi)
              chooser.offer(from, 8 + (wave_is_harsh(from) ? 16 : 0));
            if (chooser.best() >= 0 && chooser.bestFault() != PairFault::kStrict)
              next = chooser.best();
          }
        }
        // A step that inflects a letter another voice is sounding, as written or as the local key
        // respells it, gives way to the nearest scale tone within the dive's fourth that does not,
        // is no worse in perfect motion, and is clash-free or a tone of the chord.
        const auto inflects_sounding_letter = [&](int cand) {
          const KeyContext key = localKeyAt(*plan, tick);
          for (const int own : {cand, spelledInLocalKey(plan, cand, tick)}) {
            for (Tick slot = tick; slot < tick + step; slot += kSixteenth) {
              for (VoiceId other = 0; other < num_voices; ++other) {
                const int sounding = other == static_cast<VoiceId>(voice)
                                         ? -1
                                         : registry.soundingPitchInVoice(other, slot);
                if (sounding >= 0 &&
                    rule_helpers::isCrossRelationPc(static_cast<std::uint8_t>(own % 12),
                                                    static_cast<std::uint8_t>(sounding % 12),
                                                    key.tonic_pc, key.is_minor))
                  return true;
              }
            }
          }
          return false;
        };
        if (plan != nullptr && inflects_sounding_letter(next)) {
          const int lowest = std::max(from - interval::kPerfect4th, order_floor);
          const int highest = std::min(from + interval::kPerfect4th, order_ceiling);
          std::tuple<bool, int, bool> best_key{};
          int best = -1;
          for (int cand = lowest; cand <= highest; ++cand) {
            if (cand == from || !detail::inScale(cand, mode, &chord) ||
                inflects_sounding_letter(cand) || step_rank(cand) > step_rank(next) ||
                completes_shake(cand))
              continue;
            const bool harsh = wave_is_harsh(cand);
            if (harsh && !isChordTonePc(chord, cand))
              continue;
            const std::tuple key{harsh, std::abs(cand - from), (cand > from) != (next > from)};
            if (best < 0 || key < best_key) {
              best = cand;
              best_key = key;
            }
          }
          if (best >= 0)
            next = best;
        }
        // Commit the running direction the chosen step actually moved.
        if (next > from) {
          dir = 1;
        } else if (next < from) {
          dir = -1;
        }
        cursor = next;
        pitch = cursor;
      }
      last_pitch = pitch;
      prev_emitted = pitch;
      recent_pitches[emitted_count % 4] = pitch;
      ++emitted_count;
      if (heard[2] != pitch) {
        heard[0] = heard[1];
        heard[1] = heard[2];
        heard[2] = pitch;
      }
      addNote(section.notes, tick, step, pitch);
      // Register this figuration note so a voice placed later in the same window
      // can read what this line sounds and avoid a parallel against it.
      registry.record(tick, static_cast<VoiceId>(voice), pitch, step);
    }
  }
  prev_anchor = last_pitch;
}

// The four arpeggio figure contours, as indices over the bar's stacked triad
// tones {0 = bass, 1 = mid, 2 = top}. Mid-anchored contours open and close on
// the middle tone so consecutive beats chain smoothly; the outer two contours
// sweep the full triad in one direction.
constexpr int kArpeggioFigures[4][4] = {
    {1, 0, 1, 2},  // mid-bass-mid-top
    {1, 2, 1, 0},  // mid-top-mid-bass
    {0, 1, 2, 1},  // bass-mid-top-mid
    {2, 1, 0, 1},  // top-mid-bass-mid
};

void appendArpeggioCycle(std::vector<MaterialNote>& notes, Tick block_start,
                         const std::vector<CycleBar>& cycle_bar_plan, int band_lo, int band_hi,
                         int figure_index, int notes_per_beat, detail::Mode mode) {
  const int base_figure = ((figure_index % 4) + 4) % 4;
  const Tick step = kTicksPerBeat / static_cast<Tick>(notes_per_beat);

  const int cycle_bars = static_cast<int>(cycle_bar_plan.size());
  int previous = -1;
  for (int bar = 0; bar < cycle_bars; ++bar) {
    const CycleBar& plan_bar = cycle_bar_plan[static_cast<std::size_t>(bar)];
    int tones[3];
    stackTriadInBand(plan_bar.root_pc, plan_bar.minor, band_lo, band_hi, tones);
    // Each bar is stacked on its own chord, so the bar line joins two chords'
    // tones; a contour opening an augmented second (or its diminished seventh)
    // from the last tone yields to the next contour that does not.
    const int* figure = kArpeggioFigures[base_figure];
    for (int shift = 0; shift < 4 && previous >= 0; ++shift) {
      const int* trial = kArpeggioFigures[(base_figure + shift) % 4];
      if (!detail::isAugmentedSecondClass(previous, tones[trial[0]], 0, mode)) {
        figure = trial;
        break;
      }
    }
    for (int beat = 0; beat < 3; ++beat) {
      const Tick beat_tick = block_start + static_cast<Tick>(bar) * kTicksPerBar34 +
                             static_cast<Tick>(beat) * kTicksPerBeat;
      for (int sub = 0; sub < notes_per_beat; ++sub) {
        MaterialNote mnote;
        mnote.start_tick = beat_tick + static_cast<Tick>(sub) * step;
        mnote.duration = step;
        // Subdivided beats take the contour's PREFIX (its opening tones
        // alternate, so consecutive notes never repeat one pitch); the quarter
        // tier walks the contour one element per BEAT for the same reason.
        mnote.pitch = static_cast<std::uint8_t>(tones[figure[notes_per_beat == 1 ? beat : sub]]);
        notes.push_back(mnote);
        previous = mnote.pitch;
      }
    }
  }
}

void appendArpeggioBar(std::vector<MaterialNote>& notes, int bar, const detail::ChordSpec& chord,
                       detail::Mode mode, int band_lo, int band_hi, int figure_index,
                       int notes_per_beat) {
  (void)mode;  // chord tones only; the triad spells itself.
  const int* figure = kArpeggioFigures[((figure_index % 4) + 4) % 4];
  const Tick step = kTicksPerBeat / static_cast<Tick>(notes_per_beat);
  int tones[3];
  stackTriadInBand(chord.root_pc, chord.minor, band_lo, band_hi, tones);
  for (int beat = 0; beat < 4; ++beat) {
    const Tick beat_tick = barTick(bar) + static_cast<Tick>(beat) * kTicksPerBeat;
    for (int sub = 0; sub < notes_per_beat; ++sub) {
      // Subdivided beats take the contour's PREFIX (its opening tones
      // alternate, so consecutive notes never repeat one pitch); the quarter
      // tier walks the contour one element per BEAT for the same reason.
      addNote(notes, beat_tick + static_cast<Tick>(sub) * step, step,
              tones[figure[notes_per_beat == 1 ? beat : sub]]);
    }
  }
}

void appendFiguraCortaCells(std::vector<MaterialNote>& notes, int bar,
                            const std::array<int, 4>& anchor, const detail::ChordSpec& chord,
                            detail::Mode mode, bool dotted) {
  // Long-short-short cell per beat: eighth + two sixteenths (one full beat).
  constexpr Tick kCellDur[3] = {kEighth, kSixteenth, kSixteenth};
  constexpr Tick kCellOffset[3] = {0, kEighth, kEighth + kSixteenth};

  for (int beat = 0; beat < 4; ++beat) {
    const int from = anchor[static_cast<std::size_t>(beat)];
    const int to = anchor[static_cast<std::size_t>((beat + 1) % 4)];
    const int dir = (to >= from) ? 1 : -1;
    // The two shorts walk diatonically toward the next beat's anchor. A walk
    // that would stall (repeat a pitch) or land ON the next anchor (an off-beat
    // double of the following attack) is bent instead of held: the reference
    // corpus almost never repeats a pitch, so a held short reads as a stalled
    // line, not an idiom.
    int w1 = (dir > 0) ? detail::scaleUp(from, 1, mode, &chord)
                       : detail::scaleDown(from, 1, mode, &chord);
    int w2 =
        (dir > 0) ? detail::scaleUp(w1, 1, mode, &chord) : detail::scaleDown(w1, 1, mode, &chord);
    if (to == from) {
      // Held anchor: a turn figure (upper then lower neighbour) keeps all four
      // boundary transitions stepwise and repeat-free.
      w1 = detail::scaleUp(from, 1, mode, &chord);
      w2 = detail::scaleDown(from, 1, mode, &chord);
    } else if ((dir > 0 && w1 >= to) || (dir < 0 && w1 <= to)) {
      // Adjacent anchors: a returning neighbour on the far side, so the cell
      // closes on `from` and the next attack is a fresh step.
      w1 = (dir > 0) ? detail::scaleDown(from, 1, mode, &chord)
                     : detail::scaleUp(from, 1, mode, &chord);
      w2 = from;
    } else if ((dir > 0 && w2 >= to) || (dir < 0 && w2 <= to)) {
      // Anchors a third apart: passing tone, then an echappee one step beyond
      // the next anchor, resolving onto it by step at the next attack.
      w2 =
          (dir > 0) ? detail::scaleUp(to, 1, mode, &chord) : detail::scaleDown(to, 1, mode, &chord);
    }
    if (dotted) {
      // A written dotted cell, not merely a "dotted feel": the held anchor
      // occupies three sixteenths and the approach tone completes the beat.
      addNote(notes, barTick(bar) + static_cast<Tick>(beat) * kTicksPerBeat, 3 * kSixteenth, from);
      addNote(notes, barTick(bar) + static_cast<Tick>(beat) * kTicksPerBeat + 3 * kSixteenth,
              kSixteenth, w2);
      continue;
    }
    const int cell[3] = {from, w1, w2};
    for (int sub = 0; sub < 3; ++sub) {
      addNote(notes, barTick(bar) + static_cast<Tick>(beat) * kTicksPerBeat + kCellOffset[sub],
              kCellDur[sub], cell[sub]);
    }
  }
}

void appendFiguraCortaBar(std::vector<MaterialNote>& notes, int bar, int start,
                          const detail::ChordSpec& chord, detail::Mode mode, int figure,
                          bool dotted) {
  // Chord-tone ladder above the start; the four per-beat anchors are
  // contour-indexed picks from it (see the header note). Contour 0 is the
  // legacy low-amplitude wave (rise two chord tones, fall back one), so the
  // bar boundary voice-leads smoothly.
  int ladder[4];
  ladder[0] = start;
  for (int idx = 1; idx < 4; ++idx) {
    ladder[idx] = chordToneAbove(ladder[idx - 1], chord.root_pc, chord.minor);
  }
  // Every contour ends on ladder index 0 or 1: a bar ending high forces a
  // wide descent into the next bar's downbeat, which lines up with the other
  // voices' downbeat descents into same-direction perfect arrivals. And no
  // contour revisits index 0 mid-bar: a held anchor turns into a neighbour
  // figure that dips BELOW it, breaking the register floor the chorale's V1
  // embellishment ceiling relies on.
  static constexpr int kCortaContours[4][4] = {
      {0, 1, 2, 1},  // low-amplitude wave (legacy default)
      {0, 2, 2, 1},  // fifth swing with a held high turn, falling back
      {0, 3, 2, 1},  // run up a wide first window, then fall by chord tones
      {0, 2, 3, 1},  // peak arch
  };
  const int contour = ((figure % 4) + 4) % 4;
  std::array<int, 4> anchor{};
  for (int beat = 0; beat < 4; ++beat) {
    anchor[static_cast<std::size_t>(beat)] = ladder[kCortaContours[contour][beat]];
  }
  appendFiguraCortaCells(notes, bar, anchor, chord, mode, dotted);
}

void appendFiguraCortaCycle(std::vector<MaterialNote>& notes, Tick block_start,
                            const std::vector<CycleBar>& cycle_bar_plan, int register_shift,
                            int anchor_rotation, detail::Mode mode) {
  const int center = cycle_bar_plan.front().low_tone + register_shift;
  const std::vector<int> anchor_deg =
      resolveAnchorDegrees(cycle_bar_plan, center, anchor_rotation, mode);

  // Long-short-short cell per beat: eighth + two sixteenths (one full beat).
  constexpr Tick kCellDur[3] = {kEighth, kSixteenth, kSixteenth};
  constexpr Tick kCellOffset[3] = {0, kEighth, kEighth + kSixteenth};

  const int onset_count = static_cast<int>(anchor_deg.size());
  for (int onset = 0; onset < onset_count; ++onset) {
    const int from_deg = anchor_deg[static_cast<std::size_t>(onset)];
    // The two shorts step toward the next onset's anchor. A short that would
    // repeat a pitch (stalled walk) or land ON the next anchor (an off-beat
    // double of the following attack) is bent into a neighbour or echappee
    // instead: the reference corpus almost never repeats a pitch.
    const int to_deg =
        (onset + 1 < onset_count) ? anchor_deg[static_cast<std::size_t>(onset + 1)] : from_deg;
    const int delta = to_deg - from_deg;
    const int dir = (delta >= 0) ? 1 : -1;
    const int span = std::abs(delta);

    const detail::ChordSpec harmony =
        cycleBarChord(cycle_bar_plan[static_cast<std::size_t>(onset / 3)]);
    int w1_deg;
    int w2_deg;
    if (span == 0) {
      // Held anchor: a turn figure toward the register center keeps every
      // boundary transition stepwise and repeat-free.
      const int osc = (degreeToMidi(from_deg, mode, &harmony) >= center) ? -1 : 1;
      w1_deg = from_deg + osc;
      w2_deg = from_deg - osc;
    } else if (span == 1) {
      // Adjacent anchors: a returning neighbour on the far side, closing on
      // `from` so the next attack is a fresh step.
      w1_deg = from_deg - dir;
      w2_deg = from_deg;
    } else if (span == 2) {
      // Anchors a third apart: passing tone, then an echappee one step beyond
      // the next anchor, resolving onto it by step at the next attack.
      w1_deg = from_deg + dir;
      w2_deg = to_deg + dir;
    } else {
      // Wider gaps: plain stepwise walk; it never reaches the next anchor.
      w1_deg = from_deg + dir;
      w2_deg = from_deg + 2 * dir;
    }

    if (onset + 1 < onset_count) {
      w2_deg = fillClearOfAugmentedSecond(
          w2_deg, to_deg, harmony,
          cycleBarChord(cycle_bar_plan[static_cast<std::size_t>((onset + 1) / 3)]), mode);
    }
    const int bar = onset / 3;
    const int beat = onset % 3;
    const Tick beat_tick = block_start + static_cast<Tick>(bar) * kTicksPerBar34 +
                           static_cast<Tick>(beat) * kTicksPerBeat;
    const int cell_deg[3] = {from_deg, w1_deg, w2_deg};
    for (int sub = 0; sub < 3; ++sub) {
      MaterialNote mnote;
      mnote.start_tick = beat_tick + kCellOffset[sub];
      mnote.duration = kCellDur[sub];
      mnote.pitch = static_cast<std::uint8_t>(degreeToMidi(cell_deg[sub], mode, &harmony));
      notes.push_back(mnote);
    }
  }
}

void appendGestureBar(std::vector<MaterialNote>& dst, int bar, const detail::ChordSpec& chord,
                      detail::Mode mode, int band_lo, int band_hi, int octave_drop) {
  const int third = chord.minor ? 3 : 4;
  const int triad_pc[3] = {chord.root_pc % 12, (chord.root_pc + third) % 12,
                           (chord.root_pc + 7) % 12};
  auto is_triad = [&](int midi) {
    const int pcl = ((midi % 12) + 12) % 12;
    return pcl == triad_pc[0] || pcl == triad_pc[1] || pcl == triad_pc[2];
  };
  // Main tone: the highest triad tone whose upper diatonic neighbour still
  // fits the band (the mordent must not poke above the ceiling).
  int main_tone = band_hi;
  while (main_tone > band_lo &&
         (!is_triad(main_tone) || detail::scaleUp(main_tone, 1, mode, &chord) > band_hi))
    --main_tone;
  const int upper = detail::scaleUp(main_tone, 1, mode, &chord);

  // Resolve the octave drop: each octave lowers the whole gesture by 12, but the
  // drop is pulled back toward 0 in whole octaves until the main-tone anchor
  // still sits at or above band_lo (the descending run tail may dip below).
  int shift = std::max(0, octave_drop) * 12;
  while (shift > 0 && main_tone - shift < band_lo)
    shift -= 12;

  // Mordent onset: upper neighbour, then the main tone (two sixteenths).
  const Tick start = barTick(bar);
  addNote(dst, start, kSixteenth, upper - shift);
  addNote(dst, start + kSixteenth, kSixteenth, main_tone - shift);

  // Descending diatonic run from the main tone, stopping at the band floor
  // instead of repeating it; the rest of the bar stays silent. The floor test
  // uses the un-shifted band so a dropped gesture keeps the same run length
  // (its pitches are the base gesture transposed down by `shift`).
  int cursor = main_tone;
  for (int idx = 2; idx < 8; ++idx) {
    const int next = detail::scaleDown(cursor, 1, mode, &chord);
    if (next < band_lo)
      break;
    cursor = next;
    addNote(dst, start + static_cast<Tick>(idx) * kSixteenth, kSixteenth, cursor - shift);
  }
}

void appendChordBlockBar(std::vector<std::vector<MaterialNote>>& voice_notes, int bar,
                         const detail::ChordSpec& chord, detail::Mode mode, int top_hi,
                         Tick block_dur) {
  (void)mode;  // triad-only voicing; no scale walk is needed.
  const int third = chord.minor ? 3 : 4;
  const int triad_pc[3] = {chord.root_pc % 12, (chord.root_pc + third) % 12,
                           (chord.root_pc + 7) % 12};
  auto is_triad = [&](int midi) {
    const int pcl = ((midi % 12) + 12) % 12;
    return pcl == triad_pc[0] || pcl == triad_pc[1] || pcl == triad_pc[2];
  };
  // Stack downward from the ceiling: V0 = highest triad tone <= top_hi, each
  // later voice the next triad tone below, so V0 >= V1 >= V2 by construction.
  const int num_voices = static_cast<int>(voice_notes.size());
  int cursor = top_hi;
  std::vector<int> tones;
  tones.reserve(static_cast<std::size_t>(num_voices));
  for (int voice = 0; voice < num_voices; ++voice) {
    while (cursor > 0 && !is_triad(cursor))
      --cursor;
    tones.push_back(cursor);
    --cursor;  // resume the scan strictly below the tone just taken.
  }

  const int blocks = static_cast<int>(kTicksPerBar / block_dur);
  for (int voice = 0; voice < num_voices; ++voice) {
    for (int blk = 0; blk < blocks; ++blk) {
      addNote(voice_notes[static_cast<std::size_t>(voice)],
              barTick(bar) + static_cast<Tick>(blk) * block_dur, block_dur,
              tones[static_cast<std::size_t>(voice)]);
    }
  }
}

void appendPedalWalkBar(std::vector<MaterialNote>& dst, int bar, const detail::ChordSpec& chord,
                        detail::Mode mode, int band_lo, int band_hi, int& prev_pitch) {
  (void)mode;  // root / fifth only; no scale walk is needed.
  const int root_pc = chord.root_pc % 12;
  const int fifth_pc = (chord.root_pc + 7) % 12;
  if (prev_pitch < 0) {
    // First bar: open on the root nearest the band centre.
    prev_pitch = fitPitchClass(root_pc, (band_lo + band_hi) / 2);
  }
  for (int beat = 0; beat < 4; ++beat) {
    // Beats alternate root and fifth, each octave-fit nearest the previous
    // pitch and folded back into the band (a fold keeps the pitch class).
    const int pc = (beat % 2 == 0) ? root_pc : fifth_pc;
    int pitch = fitPitchClass(pc, prev_pitch);
    while (pitch > band_hi)
      pitch -= 12;
    while (pitch < band_lo)
      pitch += 12;
    addNote(dst, barTick(bar) + static_cast<Tick>(beat) * kTicksPerBeat, kQuarter, pitch);
    prev_pitch = pitch;
  }
}

}  // namespace bach::composer
