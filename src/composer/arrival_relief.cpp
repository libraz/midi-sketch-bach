#include "composer/arrival_relief.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>

#include "composer/bar_material.h"
#include "composer/material_pair_guard.h"
#include "composer/rule_helpers.h"

namespace bach::composer {

namespace {

using detail::Mode;

// Bounds a replacement shares with every other: a degree of the local key as
// spelled under the plan's chord and the tones sounding at `tick`, inside the
// line's register band.
struct ReliefBounds {
  const HarmonicPlan* harmony = nullptr;
  ReliefLineBounds line;

  bool admits(int cand, Tick tick, const std::vector<ConcurrentMotion>& sounding) const {
    if (cand < line.floor_pitch || cand > line.ceiling_pitch)
      return false;
    const rule_helpers::KeyContext key = rule_helpers::keyAt(*harmony, tick);
    const Mode mode = key.is_minor ? Mode::Minor : Mode::Major;
    detail::PcMask pcs = rule_helpers::chordPcsAt(*harmony, tick);
    for (const ConcurrentMotion& motion : sounding)
      pcs = detail::withSoundingTone(pcs, motion.curr, key.tonic_pc, mode);
    return detail::inSpelledScale(cand, key.tonic_pc, mode, pcs);
  }
};

// Displace an arrival that the way in cannot answer for.
//
// Reached only when the tone before it is a bar head, which is structural and
// may not move, and the arrival itself is not -- so the arrival is a tone of the
// figure and the one free end left.
//
// How far it may travel is read off the figure rather than fixed: no further
// than the wider of the two intervals it already spans, and at least a step. A
// tone embedded in a run may then only step, which is what keeps the run's
// conjunct surface, while one the design already leaps to and from may be
// re-aimed as freely as the design itself moves. A repair that trades a
// contrapuntal blemish for a hole in the figure is not a repair.
//
// Non-regressive at both ends, like the way-in re-aim: the replacement lowers
// the fault formed arriving here and may not raise the one formed leaving.
void relieveRunningArrival(const std::vector<MaterialNote*>& line, std::size_t arrival_idx,
                           const ThemeToneRegistry& registry, VoiceId voice, VoiceId num_voices,
                           const ReliefBounds& bounds, const ReliefBounds& loose,
                           const std::vector<ConcurrentMotion>& into_arrival, int approach,
                           int original_rank) {
  MaterialNote& note = *line[arrival_idx];
  const int original = static_cast<int>(note.pitch);

  std::vector<ConcurrentMotion> at_arrival;
  registry.concurrentMotions(note.start_tick - 1, note.start_tick, voice, num_voices, at_arrival);
  bool original_consonant = true;
  for (const ConcurrentMotion& motion : at_arrival) {
    if (!isConsonantPair(original, motion.curr)) {
      original_consonant = false;
      break;
    }
  }

  std::vector<ConcurrentMotion> out_of_arrival;
  int next_pitch = -1;
  if (arrival_idx + 1 < line.size()) {
    const MaterialNote& next = *line[arrival_idx + 1];
    next_pitch = static_cast<int>(next.pitch);
    registry.arrivalMotions(next.start_tick, voice, num_voices, out_of_arrival);
  }
  const int exit_ceiling =
      next_pitch < 0 ? 0 : perfectFaultRank(original, next_pitch, out_of_arrival);
  int displacement = std::max(2, std::abs(original - approach));
  if (next_pitch >= 0)
    displacement = std::max(displacement, std::abs(original - next_pitch));
  // How far the replacement may sit from the tone that approaches it. The
  // window above is measured from the tone being displaced, which says nothing
  // about the interval the line then has to leap to reach it: where the design
  // already arrives here by a wide interval, a candidate a third the other side
  // of it spans further still, and the registral cliff that opens is a worse
  // fault than the perfect interval being repaired. The bound is the same one
  // the way-in re-aim uses -- an octave, or whatever the design already spanned
  // if that is wider, so a line is never asked to close a gap it wrote itself.
  const auto entry_ceiling = [&](const ReliefBounds& pass) {
    return std::max(pass.line.max_leap, std::abs(original - approach));
  };
  const auto exit_ceiling_leap = [&](const ReliefBounds& pass) {
    return next_pitch < 0 ? 0 : std::max(pass.line.max_leap, std::abs(original - next_pitch));
  };
  const bool original_strict =
      worstPairFault(approach, original, into_arrival) == PairFault::kStrict;

  // A replacement that takes a neighbour's pitch the displaced tone did not
  // already share lengthens a static run, so it is tried only after the window
  // has been swept without one.
  const auto flattens = [&](int cand) {
    return (cand == approach && original != approach) ||
           (next_pitch >= 0 && cand == next_pitch && original != next_pitch);
  };
  // The same pass order as the way-in re-aim: the consonance the replacement
  // inherits, and then the line's band, give way only for a true parallel, which
  // a passing dissonance or a tone outside the band costs less than.
  struct Pass {
    const ReliefBounds* bounds;
    bool allow_dissonance;
  };
  const Pass passes[] = {{&bounds, false}, {&bounds, true}, {&loose, false}, {&loose, true}};
  for (const Pass& pass : passes) {
    if (pass.bounds == &loose && !original_strict)
      continue;
    if (pass.allow_dissonance && (!original_strict || !original_consonant))
      continue;
    for (int accept = 0; accept < original_rank; ++accept) {
      for (const bool allow_flatten : {false, true}) {
        for (int dist = 1; dist <= displacement; ++dist) {
          for (const int sgn : {-1, 1}) {
            const int cand = original + sgn * dist;
            if (!pass.bounds->admits(cand, note.start_tick, at_arrival) ||
                (!allow_flatten && flattens(cand)) ||
                std::abs(cand - approach) > entry_ceiling(*pass.bounds) ||
                (next_pitch >= 0 &&
                 std::abs(cand - next_pitch) > exit_ceiling_leap(*pass.bounds))) {
              continue;
            }
            bool admissible = true;
            for (const ConcurrentMotion& motion : at_arrival) {
              // A lower voice index sounds higher.
              if (motion.voice < voice ? cand >= motion.curr : cand <= motion.curr) {
                admissible = false;
                break;
              }
              if (original_consonant && !pass.allow_dissonance &&
                  !isConsonantPair(cand, motion.curr)) {
                admissible = false;
                break;
              }
            }
            if (!admissible || perfectFaultRank(approach, cand, into_arrival) > accept)
              continue;
            if (next_pitch >= 0 &&
                perfectFaultRank(cand, next_pitch, out_of_arrival) > exit_ceiling)
              continue;
            note.pitch = static_cast<std::uint8_t>(cand);
            return;
          }
        }
      }
    }
  }
}

}  // namespace

int perfectFaultRank(int prev, int curr, const std::vector<ConcurrentMotion>& motions) {
  int worst = 0;
  for (const ConcurrentMotion& motion : motions) {
    if (formsPerfectParallel(prev, curr, motion.prev, motion.curr))
      return 3;
    if (formsAntiParallelPerfect(prev, curr, motion.prev, motion.curr))
      worst = std::max(worst, 2);
    else if (formsBattuta(prev, curr, motion.prev, motion.curr))
      worst = std::max(worst, 1);
  }
  return worst;
}

std::vector<MaterialNote*> lineInTickOrder(const std::vector<std::vector<MaterialNote>*>& parts) {
  std::vector<MaterialNote*> line;
  for (std::vector<MaterialNote>* part : parts) {
    for (MaterialNote& note : *part)
      line.push_back(&note);
  }
  std::stable_sort(line.begin(), line.end(), [](const MaterialNote* lhs, const MaterialNote* rhs) {
    return lhs->start_tick < rhs->start_tick;
  });
  return line;
}

void relieveArrivals(const std::vector<MaterialNote*>& line, const ThemeToneRegistry& registry,
                     VoiceId voice, VoiceId num_voices, int bars, const HarmonicPlan& harmony,
                     const ReliefLineBounds& line_bounds, Tick arrival_grain,
                     const std::vector<ReliefFixedWindow>& fixed) {
  const auto is_fixed = [&fixed](Tick tick) {
    return std::any_of(fixed.begin(), fixed.end(), [tick](const ReliefFixedWindow& window) {
      return window.start <= tick && tick < window.end;
    });
  };
  const ReliefBounds bounds{&harmony, line_bounds};
  const ReliefBounds loose{&harmony, ReliefLineBounds{}};
  const int arrival_count =
      arrival_grain > 0 ? static_cast<int>(static_cast<Tick>(bars) * kTicksPerBar / arrival_grain)
                        : 0;
  std::vector<ConcurrentMotion> into_head;
  std::vector<ConcurrentMotion> into_onset;
  std::vector<ConcurrentMotion> at_onset;
  for (int arrival_index = 1; arrival_index < arrival_count; ++arrival_index) {
    const Tick head = static_cast<Tick>(arrival_index) * arrival_grain;
    std::size_t approach_idx = line.size();
    std::size_t arrival_idx = line.size();
    for (std::size_t idx = 0; idx < line.size(); ++idx) {
      const Tick start = line[idx]->start_tick;
      if (start < head)
        approach_idx = idx;
      else if (start == head)
        arrival_idx = idx;
      else
        break;
    }
    if (arrival_idx == line.size() || approach_idx == line.size())
      continue;
    MaterialNote& approach = *line[approach_idx];
    // This line is paired as arrivalMotions pairs the others: a tone that no longer sounds
    // a sixteenth before the arrival does not run into it.
    if (approach.start_tick + approach.duration <= head - kSixteenth)
      continue;
    const int arrival = static_cast<int>(line[arrival_idx]->pitch);
    const int original = static_cast<int>(approach.pitch);
    const int own_prev = approach_idx > 0 ? static_cast<int>(line[approach_idx - 1]->pitch) : -1;

    registry.arrivalMotions(head, voice, num_voices, into_head);
    const int original_rank = perfectFaultRank(original, arrival, into_head);
    if (original_rank == 0)
      continue;

    if (approach.start_tick % kTicksPerBar == 0 || is_fixed(approach.start_tick)) {
      // Nothing on the way in is free: the tone before this arrival is a bar
      // head, pinned at both ends. Where the arrival is a bar head too there is
      // no free tone at all and the fault stands. Off the downbeat the arrival
      // is instead a running tone, so it is the one that moves -- by a step, so
      // the figure keeps its conjunct surface, and only where it neither
      // dissolves the register order nor worsens the motion out of the beat.
      // A tone of a fixed stretch is pinned the same way at either end.
      if (head % kTicksPerBar == 0 || is_fixed(head))
        continue;
      relieveRunningArrival(line, arrival_idx, registry, voice, num_voices, bounds, loose,
                            into_head, original, original_rank);
      continue;
    }

    registry.arrivalMotions(approach.start_tick, voice, num_voices, into_onset);
    const int onset_ceiling = perfectFaultRank(own_prev, original, into_onset);
    at_onset.clear();
    registry.concurrentMotions(approach.start_tick - 1, approach.start_tick, voice, num_voices,
                               at_onset);
    bool original_consonant = true;
    for (const ConcurrentMotion& motion : at_onset) {
      if (!isConsonantPair(original, motion.curr)) {
        original_consonant = false;
        break;
      }
    }
    // Whether the fault being repaired is a true parallel rather than one of the
    // weaker perfect approaches. Only that one is worth a vertical price.
    bool original_strict = false;
    for (const ConcurrentMotion& motion : into_head) {
      if (formsStrictPerfectParallel(original, arrival, motion.prev, motion.curr)) {
        original_strict = true;
        break;
      }
    }
    // The replacement sits between two fixed tones, and both intervals need a
    // ceiling: bounding only the leap into the head leaves the approach free to
    // be reached by a leap of its own, which is a registral break whether or not
    // it resolves the perfect interval. The two ceilings are not the same size.
    // Leaving the head is the constrained end, so it holds to what the designed
    // tone already spanned; entering is the free end, and is asked only not to
    // exceed an octave, because tightening it there costs more perfect intervals
    // elsewhere than the wider choice ever buys.
    const auto leap_ceiling = [&](const ReliefBounds& pass) {
      return std::max(std::min(7, pass.line.max_leap), std::abs(arrival - original));
    };
    const auto entry_ceiling = [&](const ReliefBounds& pass) {
      return own_prev < 0 ? 0 : std::max(pass.line.max_leap, std::abs(original - own_prev));
    };
    // Whether the replacement takes a neighbour's pitch that the displaced tone
    // did not already share. Such a tone lengthens a static run, so it is tried
    // only once the window has been swept without one -- ranked, not vetoed,
    // because a rule this pass has closed leaves no room to decline a repair.
    auto flattens = [&](int cand) {
      return (cand == own_prev && original != own_prev) || (cand == arrival && original != arrival);
    };
    auto admissible = [&](int cand, const ReliefBounds& pass, bool allow_dissonance) {
      if (!pass.admits(cand, approach.start_tick, at_onset) ||
          std::abs(arrival - cand) > leap_ceiling(pass))
        return false;
      if (own_prev >= 0 && std::abs(cand - own_prev) > entry_ceiling(pass))
        return false;
      for (const ConcurrentMotion& motion : at_onset) {
        // A lower voice index sounds higher.
        if (motion.voice < voice ? cand >= motion.curr : cand <= motion.curr)
          return false;
        if (original_consonant && !allow_dissonance && !isConsonantPair(cand, motion.curr))
          return false;
      }
      return perfectFaultRank(own_prev, cand, into_onset) <= onset_ceiling;
    };

    // Clean first, then progressively less clean, but never at or below the
    // rank the displaced tone already carried.
    //
    // The sweep covers the whole admissible window and is only ORDERED by
    // distance from the tone it displaces. What constrains a replacement is the
    // two intervals it spans; staying near the designed tone is a preference.
    // Bounding the sweep at the designed tone instead conflated the two, and put
    // the stepwise neighbourhood of the arrival out of reach exactly when the
    // design leaps into the head -- and a step into a perfect interval is the one
    // approach that is legal however the other voice moves.
    //
    // The consonance the replacement inherits is a preference, not a bound. A
    // tone displacing a consonant one is asked to stay consonant, so the pass
    // cannot trade a perfect interval for a vertical clash. But where the fault
    // is a TRUE parallel and the consonant window comes back empty, the tone
    // stands and the parallel ships -- and a passing dissonance is the smaller
    // fault of the two. So the consonance clause is dropped on a second sweep,
    // reached only after the first has been walked in full: the same trade the
    // bass's own forward guard makes one voice below.
    //
    // The line's band and leap bound give way the same way, last: only a true
    // parallel the band holds no answer to, dissonant or not, leaves it.
    struct Pass {
      const ReliefBounds* bounds;
      bool allow_dissonance;
    };
    const Pass passes[] = {{&bounds, false}, {&bounds, true}, {&loose, false}, {&loose, true}};
    bool placed = false;
    for (const Pass& pass : passes) {
      if (placed)
        break;
      if (pass.bounds == &loose && !original_strict)
        continue;
      if (pass.allow_dissonance && (!original_strict || !original_consonant))
        continue;
      const int reach = 2 * leap_ceiling(*pass.bounds);
      for (int accept = 0; accept < original_rank && !placed; ++accept) {
        for (const bool allow_flatten : {false, true}) {
          for (int dist = 1; dist <= reach && !placed; ++dist) {
            for (const int sgn : {-1, 1}) {
              const int cand = original + sgn * dist;
              if ((allow_flatten || !flattens(cand)) &&
                  admissible(cand, *pass.bounds, pass.allow_dissonance) &&
                  perfectFaultRank(cand, arrival, into_head) <= accept) {
                approach.pitch = static_cast<std::uint8_t>(cand);
                placed = true;
                break;
              }
            }
          }
          if (placed)
            break;
        }
      }
    }
  }
}

}  // namespace bach::composer
