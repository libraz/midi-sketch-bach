#include "composer/compass_placement.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <tuple>
#include <utility>
#include <vector>

#include "composer/rule_helpers.h"
#include "composer/texture_helpers.h"
#include "composer/validator.h"
#include "core/instrument_program.h"
#include "core/pitch_utils.h"

namespace bach::composer {

namespace {

// One candidate placement: an octave offset per note for one output offset.
struct Plan {
  int octave_shift = 0;
  std::vector<int> delta;
  std::size_t moved = 0;
  std::size_t crossing = 0;
  std::size_t pinned = 0;
};

bool soundsAt(const NoteEvent& note, Tick tick) {
  return note.start_tick <= tick && tick < note.start_tick + note.duration;
}

// One written tone of a line with the notes that sound it: itself, or an ornament's.
struct Tone {
  Tick start = 0;
  Tick end = 0;
  int pitch = 0;
  int delta = 0;
  VoiceIntent intent = VoiceIntent::FigurationCarrier;
  bool pinned = false;
  std::vector<std::size_t> notes;  // In time order.
};

struct Line {
  VoiceId voice = 0;
  std::vector<Tone> tones;  // In time order.
};

// How a line reads where its octave changes, best first: each term only orders the seams
// that the terms before it tie on.
struct SeamRank {
  std::array<int, 7> faults{};
  // The rest decides only between seams with the same faults.
  // Major sevenths, and minor ones off a tone that owes a step: Bach leaps the minor three times as
  // often, but seldom off a dissonance (of those he reached by step he leaves one in 250 by a
  // seventh).
  int rough_sevenths = 0;
  int sixths = 0;

  SeamRank operator+(const SeamRank& other) const {
    SeamRank sum = *this;
    for (std::size_t idx = 0; idx < faults.size(); ++idx)
      sum.faults[idx] += other.faults[idx];
    sum.rough_sevenths += other.rough_sevenths;
    sum.sixths += other.sixths;
    return sum;
  }
};

enum SeamFault : std::size_t {
  kSeamParallel,
  kSeamHidden,
  kSeamContrary,  // An anti-parallel perfect or a battuta.
  kSeamInStatement,
  kSeamPastOctave,
  kSeamSeventh,
  kSeamTritone,
};

class Planner {
 public:
  Planner(const ComposeResult& result, const Material& material, const HarmonicPlan& harmony,
          InstrumentPitchRange range, Tick ticks_per_bar)
      : notes_(result.notes),
        provenance_(result.provenance),
        material_(material),
        harmony_(harmony),
        range_(range) {
    const Tick bar_ticks = ticks_per_bar > 0 ? ticks_per_bar : kTicksPerBar;
    bar_.resize(notes_.size());
    for (std::size_t idx = 0; idx < notes_.size(); ++idx) {
      // An ornament tone belongs to the bar of the note it decorates, so a
      // figure is never split across a moved and an unmoved bar.
      const bool authored =
          idx < result.provenance.size() && result.provenance[idx].has_authored_note;
      const Tick anchor =
          authored ? result.provenance[idx].authored_start_tick : notes_[idx].start_tick;
      bar_[idx] = static_cast<std::size_t>(anchor / bar_ticks);
    }
    bar_ticks_ = bar_ticks;
    markPinned();
  }

  // Moves bars until every note sounds inside the compass at `offset`.
  Plan plan(int offset) const {
    Plan out;
    out.delta.assign(notes_.size(), 0);
    // Each round moves the earliest outside note inward, so the bound is never
    // reached by a score that can be placed at all.
    for (std::size_t round = 0; round <= notes_.size(); ++round) {
      std::size_t first = notes_.size();
      for (std::size_t idx = 0; idx < notes_.size(); ++idx) {
        if (side(idx, out.delta, offset) != 0 &&
            (first == notes_.size() || bar_[idx] < bar_[first] ||
             (bar_[idx] == bar_[first] && notes_[idx].start_tick < notes_[first].start_tick)))
          first = idx;
      }
      if (first == notes_.size())
        break;
      moveBar(bar_[first], -side(first, out.delta, offset) * interval::kOctave, offset, &out);
    }
    return out;
  }

  // Lets each moved stretch of a line begin and end where it reads best, up to a bar away from
  // the bar lines the plan moved it at. The tones that stand outside the compass stay moved; of a
  // stretch moved to make room for another line, those that would cross it, once that is settled.
  void settleSeams(int offset, Plan* out) const {
    if (out->moved == 0)
      return;
    std::vector<Line> lines = readLines(out->delta);
    for (const bool for_room : {false, true})
      settleLines(offset, for_room, &lines);
    returnCrossings(offset, &lines);
    std::vector<int> settled(notes_.size(), 0);
    for (const Line& line : lines) {
      for (const Tone& tone : line.tones) {
        for (std::size_t idx : tone.notes)
          settled[idx] = tone.delta;
      }
    }
    out->delta = std::move(settled);
    out->moved = static_cast<std::size_t>(
        std::count_if(out->delta.begin(), out->delta.end(), [](int delta) { return delta != 0; }));
    out->crossing = std::min(out->crossing, out->moved);
    out->pinned = 0;
    for (std::size_t idx = 0; idx < notes_.size(); ++idx)
      out->pinned += pinned_[idx] && out->delta[idx] != 0 ? 1 : 0;
  }

  // The suspension declarations as `delta` leaves them: the pitches of one whose three tones all
  // moved alike move with them, and one moved in part keeps what it declared.
  std::vector<SuspensionPattern> movedSuspensions(const std::vector<int>& delta) const {
    std::vector<SuspensionPattern> moved = material_.suspension_patterns;
    for (SuspensionPattern& pattern : moved) {
      const auto deltaAt = [&](Tick tick) {
        for (std::size_t idx = 0; idx < notes_.size(); ++idx) {
          if (notes_[idx].voice == pattern.voice && soundsAt(notes_[idx], tick))
            return delta[idx];
        }
        return 0;
      };
      const int shift = deltaAt(pattern.preparation_tick);
      if (shift == 0 || deltaAt(pattern.suspension_tick) != shift ||
          deltaAt(pattern.resolution_tick) != shift)
        continue;
      for (std::uint8_t* pitch :
           {&pattern.preparation_pitch, &pattern.suspension_pitch, &pattern.resolution_pitch})
        *pitch = static_cast<std::uint8_t>(*pitch + shift);
    }
    return moved;
  }

 private:
  // Settles the stretches moved for the compass, or those moved `for_room`.
  void settleLines(int offset, bool for_room, std::vector<Line>* lines) const {
    for (std::size_t which = 0; which < lines->size(); ++which) {
      const std::vector<Tone>& tones = (*lines)[which].tones;
      std::size_t first = 0;
      while (first < tones.size()) {
        std::size_t end = first + 1;
        if (tones[first].delta != 0) {
          while (end < tones.size() && tones[end].delta == tones[first].delta)
            ++end;
          const auto from = tones.begin() + static_cast<std::ptrdiff_t>(first);
          const bool inside =
              std::all_of(from, from + static_cast<std::ptrdiff_t>(end - first),
                          [&](const Tone& tone) { return insideCompass(tone, 0, offset); });
          if (inside == for_room)
            end = settleStretch(which, first, end, offset, for_room, lines);
        }
        first = end;
      }
    }
  }

  std::vector<Line> readLines(const std::vector<int>& delta) const {
    std::vector<std::size_t> order(notes_.size());
    for (std::size_t idx = 0; idx < order.size(); ++idx)
      order[idx] = idx;
    std::stable_sort(order.begin(), order.end(), [this](std::size_t lhs, std::size_t rhs) {
      return std::make_tuple(notes_[lhs].voice, notes_[lhs].start_tick) <
             std::make_tuple(notes_[rhs].voice, notes_[rhs].start_tick);
    });
    std::vector<Line> lines;
    for (std::size_t idx : order) {
      const NoteEvent& note = notes_[idx];
      const NoteProvenance prov = idx < provenance_.size() ? provenance_[idx] : NoteProvenance{};
      const bool authored = prov.has_authored_note;
      Tone tone;
      tone.start = authored ? prov.authored_start_tick : note.start_tick;
      tone.end = tone.start + (authored ? prov.authored_duration : note.duration);
      tone.pitch = authored ? prov.authored_pitch : note.pitch;
      tone.delta = delta[idx];
      tone.intent = prov.voice_intent;
      if (lines.empty() || lines.back().voice != note.voice) {
        lines.emplace_back();
        lines.back().voice = note.voice;
      }
      std::vector<Tone>& tones = lines.back().tones;
      if (tones.empty() || tones.back().start != tone.start || tones.back().pitch != tone.pitch)
        tones.push_back(tone);
      tones.back().notes.push_back(idx);
      tones.back().pinned = tones.back().pinned || pinned_[idx];
    }
    return lines;
  }

  bool insideCompass(const Tone& tone, int delta, int offset) const {
    return std::all_of(tone.notes.begin(), tone.notes.end(), [&](std::size_t idx) {
      const int moved = static_cast<int>(notes_[idx].pitch) + delta;
      return moved >= 0 && moved <= 127 && moved + offset >= static_cast<int>(range_.low) &&
             moved + offset <= static_cast<int>(range_.high);
    });
  }

  // Whether `tone` at `delta` keeps its side of every overlapping tone of the other lines and
  // stands in no declared doubling, whose lines move as one.
  bool keepsPlace(const std::vector<Line>& lines, std::size_t which, const Tone& tone,
                  int delta) const {
    const VoiceId voice = lines[which].voice;
    for (const DoublingWindow& window : material_.declared_doublings) {
      if ((window.lead_voice == voice || window.doubled_voice == voice) &&
          window.start_tick < tone.end && tone.start < window.end_tick)
        return false;
    }
    return orderAt(lines, which, tone, delta) == Order::Kept;
  }

  enum class Order { Kept, Met, Crossed };

  // The worst `tone` at `delta` does to its composed side of the overlapping tones of the other
  // lines: keeps it, meets one of them in unison, or crosses it.
  Order orderAt(const std::vector<Line>& lines, std::size_t which, const Tone& tone,
                int delta) const {
    Order worst = Order::Kept;
    for (std::size_t other = 0; other < lines.size(); ++other) {
      if (other == which)
        continue;
      for (const Tone& against : lines[other].tones) {
        if (against.start >= tone.end)
          break;
        if (against.end <= tone.start)
          continue;
        const int composed = tone.pitch - against.pitch;
        const int placed = composed + delta - against.delta;
        if (placed == composed)
          continue;
        if (placed == 0 || composed == 0)
          worst = std::max(worst, Order::Met);
        else if ((placed > 0) != (composed > 0))
          worst = Order::Crossed;
      }
    }
    return worst;
  }

  // The tone of `line` that sounds at `tick` as written, or as its ornament sounds it; -1 for none.
  int pitchAt(const Line& line, Tick tick, bool as_written) const {
    int sounding = -1;
    for (const Tone& tone : line.tones) {
      if (tone.start > tick)
        break;
      if (as_written) {
        if (tick < tone.end)
          sounding = tone.pitch + tone.delta;
        continue;
      }
      for (std::size_t idx : tone.notes) {
        if (soundsAt(notes_[idx], tick))
          sounding = static_cast<int>(notes_[idx].pitch) + tone.delta;
      }
    }
    return sounding;
  }

  bool isChordTone(const Tone& tone) const {
    return (rule_helpers::chordPcsAt(harmony_, tone.start) >> (tone.pitch % 12) & 1U) != 0;
  }

  // Whether `tone` of a line at `delta` strikes a dissonance with a voice that sounds then.
  bool standsDissonant(const std::vector<Line>& lines, std::size_t which, const Tone& tone,
                       int delta) const {
    const int pitch = tone.pitch + delta;
    int lowest = pitch;
    bool clashes = false;
    for (std::size_t other = 0; other < lines.size(); ++other) {
      const int beside = other == which ? -1 : pitchAt(lines[other], tone.start, true);
      if (beside < 0)
        continue;
      lowest = std::min(lowest, beside);
      clashes = clashes || !isConsonantPair(pitch, beside);
    }
    return clashes || !rule_helpers::isConsonantAboveBass(static_cast<std::uint8_t>(pitch),
                                                          static_cast<std::uint8_t>(lowest));
  }

  // Whether the tone before `cut` clashes with a voice `before` off and is foreign to the chord or,
  // as composed, a neighbour that returns.
  bool owesAStep(const std::vector<Line>& lines, std::size_t which, std::size_t cut,
                 int before) const {
    const std::vector<Tone>& tones = lines[which].tones;
    const Tone& left = tones[cut - 1];
    const bool neighbour = cut > 1 && tones[cut - 2].pitch == tones[cut].pitch &&
                           std::abs(left.pitch - tones[cut].pitch) <= interval::kMajor2nd;
    return (neighbour || !isChordTone(left)) && standsDissonant(lines, which, left, before);
  }

  // The seam between the tones at `cut` - 1 and `cut`, the two sounding `before` and `after` off.
  SeamRank rankSeam(const std::vector<Line>& lines, std::size_t which, std::size_t cut, int before,
                    int after) const {
    SeamRank rank;
    const std::vector<Tone>& tones = lines[which].tones;
    if (cut == 0 || cut == tones.size() || tones[cut].start > tones[cut - 1].end + kTicksPerBeat)
      return rank;
    const Tone& left = tones[cut - 1];
    const Tone& right = tones[cut];
    if (right.start <= left.end) {
      for (const bool as_written : {true, false}) {
        const int from = (as_written ? left.pitch : notes_[left.notes.back()].pitch) + before;
        const int into = (as_written ? right.pitch : notes_[right.notes.front()].pitch) + after;
        for (std::size_t other = 0; other < lines.size(); ++other) {
          if (other == which || right.start == 0)
            continue;
          const int other_prev = pitchAt(lines[other], right.start - 1, as_written);
          const int other_curr = pitchAt(lines[other], right.start, as_written);
          const int motion = perfectMotionRank(from, into, other_prev, other_curr);
          rank.faults[kSeamParallel] += motion == kMotionRankParallel ? 1 : 0;
          rank.faults[kSeamHidden] += motion == kMotionRankHidden ? 1 : 0;
          rank.faults[kSeamContrary] +=
              motion == kMotionRankAntiParallel || motion == kMotionRankBattuta ? 1 : 0;
        }
      }
    }
    const int size = std::abs(right.pitch + after - left.pitch - before);
    rank.faults[kSeamInStatement] =
        left.intent == right.intent && left.intent != VoiceIntent::FigurationCarrier ? 1 : 0;
    rank.faults[kSeamPastOctave] = size > interval::kOctave ? 1 : 0;
    rank.faults[kSeamSeventh] = size < interval::kOctave && size >= interval::kMinor7th ? 1 : 0;
    rank.faults[kSeamTritone] = size == interval::kTritone ? 1 : 0;
    // Sevenths alone: a narrower leap off a dissonance is no reason to cut elsewhere for a compass.
    const bool rough = size == interval::kMajor7th ||
                       (size == interval::kMinor7th && owesAStep(lines, which, cut, before));
    rank.rough_sevenths = rough ? 1 : 0;
    rank.sixths = isSixth(size) ? 1 : 0;
    return rank;
  }

  // Whether a line cut where a tone starts at `tick` parts a suspension from its preparation or
  // its resolution.
  bool partsSuspension(VoiceId voice, Tick tick) const {
    return std::any_of(material_.suspension_patterns.begin(), material_.suspension_patterns.end(),
                       [&](const SuspensionPattern& pattern) {
                         return pattern.voice == voice && pattern.preparation_tick < tick &&
                                tick <= pattern.resolution_tick;
                       });
  }

  // [from, until] widened to whole suspensions of `voice`, and to those chained to them, where
  // the resolution of one prepares the next.
  void widenOverSuspensions(VoiceId voice, Tick* from, Tick* until) const {
    for (bool grew = true; grew;) {
      grew = false;
      for (const SuspensionPattern& pattern : material_.suspension_patterns) {
        if (pattern.voice != voice || pattern.preparation_tick > *until ||
            pattern.resolution_tick < *from ||
            (pattern.preparation_tick >= *from && pattern.resolution_tick <= *until))
          continue;
        *from = std::min(*from, pattern.preparation_tick);
        *until = std::max(*until, pattern.resolution_tick);
        grew = true;
      }
    }
  }

  static bool isSixth(int size) {
    return size == interval::kMinor6th || size == interval::kMajor6th;
  }

  // Whether the tone at `idx`, moved alone by `delta`, stands a sixth from a tone it touches.
  static bool isLoneSixth(const std::vector<Tone>& tones, std::size_t idx, int delta) {
    const auto sixthFrom = [&](const Tone& neighbour) {
      return isSixth(std::abs(tones[idx].pitch + delta - neighbour.pitch));
    };
    return (idx > 0 && tones[idx].start <= tones[idx - 1].end && sixthFrom(tones[idx - 1])) ||
           (idx + 1 < tones.size() && tones[idx + 1].start <= tones[idx].end &&
            sixthFrom(tones[idx + 1]));
  }

  // Sets the bounds of the stretch of tones [begin, end) the plan moved, for the compass or
  // `for_room`; returns the index after the last tone it now holds or `end`, whichever is later.
  std::size_t settleStretch(std::size_t which, std::size_t begin, std::size_t end, int offset,
                            bool for_room, std::vector<Line>* lines) const {
    std::vector<Tone>& tones = (*lines)[which].tones;
    const int delta = tones[begin].delta;
    const auto mayStay = [&](std::size_t idx) {
      return for_room ? keepsPlace(*lines, which, tones[idx], 0)
                      : insideCompass(tones[idx], 0, offset);
    };
    std::size_t first = begin;
    while (first < end && mayStay(first))
      ++first;
    if (first == end) {
      for (std::size_t idx = begin; idx < end; ++idx)
        tones[idx].delta = 0;
      return end;
    }
    std::size_t last = end;
    while (mayStay(last - 1))
      --last;

    // A suspension the plan split is taken whole, however far its chain reaches.
    const VoiceId voice = (*lines)[which].voice;
    Tick held_from = tones[begin].start;
    Tick held_until = tones[end - 1].start;
    widenOverSuspensions(voice, &held_from, &held_until);
    const Tick earliest =
        std::min(held_from, tones[begin].start > bar_ticks_ ? tones[begin].start - bar_ticks_
                                                            : static_cast<Tick>(0));
    const Tick latest =
        std::max(held_until + 1, (tones[end - 1].start / bar_ticks_ + 2) * bar_ticks_);
    const auto joins = [&](std::size_t idx) {
      const Tone& tone = tones[idx];
      if (idx >= begin && idx < end)
        return keepsPlace(*lines, which, tone, delta);
      const bool held = tone.end > held_from && tone.start <= held_until;
      return (tone.delta == 0 || tone.delta == delta) && (held || !tone.pinned) &&
             insideCompass(tone, delta, offset) && keepsPlace(*lines, which, tone, delta);
    };
    const auto partsAt = [&](std::size_t cut) {
      return cut < tones.size() && partsSuspension(voice, tones[cut].start);
    };
    const auto staysBack = [&](std::size_t from, std::size_t until) {
      for (std::size_t idx = from; idx < until; ++idx) {
        if (!keepsPlace(*lines, which, tones[idx], 0))
          return false;
      }
      return true;
    };
    std::vector<std::pair<std::size_t, SeamRank>> starts;
    for (std::size_t cut = first;; --cut) {
      if (cut < first && (tones[cut].start < earliest || !joins(cut)))
        break;
      if (!partsAt(cut) && staysBack(begin, cut))
        starts.emplace_back(cut, rankSeam(*lines, which, cut, 0, delta));
      if (cut == 0)
        break;
    }
    std::vector<std::pair<std::size_t, SeamRank>> stops;
    for (std::size_t cut = last;; ++cut) {
      if (cut > last && (tones[cut - 1].start >= latest || !joins(cut - 1)))
        break;
      if (!partsAt(cut) && staysBack(cut, end))
        stops.emplace_back(cut, rankSeam(*lines, which, cut, delta, 0));
      if (cut == tones.size())
        break;
    }
    if (starts.empty() || stops.empty())
      return end;

    std::tuple<std::array<int, 7>, int, bool, int, std::size_t, std::size_t> best;
    bool found = false;
    for (const auto& start : starts) {
      for (const auto& stop : stops) {
        const std::size_t size = stop.first - start.first;
        const SeamRank seams = start.second + stop.second;
        const auto candidate = std::make_tuple(seams.faults, seams.rough_sevenths,
                                               size == 1 && isLoneSixth(tones, start.first, delta),
                                               seams.sixths, size, start.first);
        if (!found || candidate < best)
          best = candidate;
        found = true;
      }
    }
    for (std::size_t idx = begin; idx < end; ++idx)
      tones[idx].delta = 0;
    const std::size_t from = std::get<5>(best);
    const std::size_t until = from + std::get<4>(best);
    for (std::size_t idx = from; idx < until; ++idx)
      tones[idx].delta = delta;
    return std::max(end, until);
  }

  // Puts back the part of a moved stretch that stands across another line, where its tones may
  // stay as composed: as much of the stretch around it as reads best at both ends. A crossing or a
  // parted doubling it made would be the validator's to refuse.
  void returnCrossings(int offset, std::vector<Line>* lines) const {
    for (std::size_t which = 0; which < lines->size(); ++which) {
      const VoiceId voice = (*lines)[which].voice;
      std::vector<Tone>& tones = (*lines)[which].tones;
      const auto mayReturn = [&](std::size_t idx) {
        return idx < tones.size() && tones[idx].delta != 0 && insideCompass(tones[idx], 0, offset);
      };
      const auto deltaAt = [&](std::size_t idx) {
        return idx < tones.size() ? tones[idx].delta : 0;
      };
      for (std::size_t crossing = 0; crossing < tones.size(); ++crossing) {
        if (!mayReturn(crossing) ||
            orderAt(*lines, which, tones[crossing], tones[crossing].delta) != Order::Crossed)
          continue;
        std::size_t first = crossing;
        while (first > 0 && mayReturn(first - 1))
          --first;
        std::tuple<std::array<int, 7>, int, int, std::size_t> best;
        std::size_t from = tones.size();
        std::size_t until = tones.size();
        for (std::size_t start = first; start <= crossing; ++start) {
          for (std::size_t stop = crossing + 1; mayReturn(stop - 1); ++stop) {
            if (partsSuspension(voice, tones[start].start) ||
                (stop < tones.size() && partsSuspension(voice, tones[stop].start)))
              continue;
            const SeamRank seams =
                rankSeam(*lines, which, start, start > 0 ? deltaAt(start - 1) : 0, 0) +
                rankSeam(*lines, which, stop, 0, deltaAt(stop));
            const auto candidate = std::make_tuple(seams.faults, seams.rough_sevenths, seams.sixths,
                                                   tones.size() - (stop - start));
            if (from == tones.size() || candidate < best) {
              best = candidate;
              from = start;
              until = stop;
            }
          }
        }
        for (std::size_t idx = from; idx < until; ++idx)
          tones[idx].delta = 0;
      }
    }
  }

  // Notes a declaration pins to an absolute pitch, which the validator reads
  // back against that declaration rather than against the authored note.
  void markPinned() {
    pinned_.assign(notes_.size(), false);
    const auto pinWindow = [&](VoiceId voice, Tick begin, Tick end) {
      for (std::size_t idx = 0; idx < notes_.size(); ++idx) {
        if (notes_[idx].voice == voice && notes_[idx].start_tick >= begin &&
            notes_[idx].start_tick < end)
          pinned_[idx] = true;
      }
    };
    const auto pinSounding = [&](Tick tick) {
      for (std::size_t idx = 0; idx < notes_.size(); ++idx) {
        if (soundsAt(notes_[idx], tick))
          pinned_[idx] = true;
      }
    };
    for (const SequenceTemplate& tmpl : material_.sequence_templates) {
      Tick step = tmpl.step_length_ticks;
      if (step == 0) {
        for (Tick duration : tmpl.seed_durations)
          step += duration;
      }
      pinWindow(tmpl.voice, tmpl.target_start_tick,
                tmpl.target_start_tick + step * static_cast<Tick>(tmpl.num_steps));
    }
    for (const SuspensionPattern& pattern : material_.suspension_patterns)
      pinWindow(pattern.voice, pattern.preparation_tick, pattern.resolution_tick + 1);
    // A cadence formula is read from the approach beat, the instant before the
    // arrival and the arrival itself.
    for (const CadenceEvent& cadence : harmony_.cadences) {
      if (cadence.tick >= kTicksPerBeat)
        pinSounding(cadence.tick - kTicksPerBeat);
      if (cadence.tick >= 1)
        pinSounding(cadence.tick - 1);
      pinSounding(cadence.tick);
    }
    for (const CadenceCell& cell : material_.cadence_cells) {
      pinSounding(cell.approach_tick);
      pinSounding(cell.cadence_tick);
    }
  }

  int pitch(std::size_t idx, const std::vector<int>& delta) const {
    return static_cast<int>(notes_[idx].pitch) + delta[idx];
  }

  // +1 above the compass, -1 below it, 0 inside.
  int side(std::size_t idx, const std::vector<int>& delta, int offset) const {
    const int sounding = pitch(idx, delta) + offset;
    if (sounding > static_cast<int>(range_.high))
      return 1;
    if (sounding < static_cast<int>(range_.low))
      return -1;
    return 0;
  }

  // Voices the group must take along: every voice doubling one of its members
  // in a window that reaches this bar.
  void closeOverDoublings(std::size_t bar_index, std::vector<VoiceId>* group) const {
    const Tick bar_start = static_cast<Tick>(bar_index) * bar_ticks_;
    const Tick bar_end = bar_start + bar_ticks_;
    for (bool grew = true; grew;) {
      grew = false;
      for (const DoublingWindow& window : material_.declared_doublings) {
        if (window.end_tick <= bar_start || window.start_tick >= bar_end)
          continue;
        const bool has_lead =
            std::find(group->begin(), group->end(), window.lead_voice) != group->end();
        const bool has_doubled =
            std::find(group->begin(), group->end(), window.doubled_voice) != group->end();
        if (has_lead != has_doubled) {
          group->push_back(has_lead ? window.doubled_voice : window.lead_voice);
          grew = true;
        }
      }
    }
  }

  // Whether moving `members` by `shift` keeps them inside the compass and, when
  // `keep_order`, on the same side of every overlapping note left in place.
  bool fits(const std::vector<std::size_t>& members, int shift, int offset,
            const std::vector<int>& delta, bool keep_order) const {
    std::vector<bool> member(notes_.size(), false);
    for (std::size_t idx : members)
      member[idx] = true;
    for (std::size_t idx : members) {
      const int moved = pitch(idx, delta) + shift;
      if (moved + offset > static_cast<int>(range_.high) ||
          moved + offset < static_cast<int>(range_.low) || moved < 0 || moved > 127)
        return false;
      if (!keep_order)
        continue;
      const Tick begin = notes_[idx].start_tick;
      const Tick end = begin + notes_[idx].duration;
      for (std::size_t other = 0; other < notes_.size(); ++other) {
        if (member[other] || notes_[other].voice == notes_[idx].voice)
          continue;
        const Tick other_begin = notes_[other].start_tick;
        if (other_begin >= end || begin >= other_begin + notes_[other].duration)
          continue;
        const int before = pitch(idx, delta) - pitch(other, delta);
        const int after = moved - pitch(other, delta);
        if (before == 0 || after == 0 || (before > 0) != (after > 0))
          return false;
      }
    }
    return true;
  }

  void moveBar(std::size_t bar_index, int shift, int offset, Plan* out) const {
    const int outward = -shift / interval::kOctave;
    // Voices with a note in this bar, ordered from the edge the move starts at
    // by their mean pitch here.
    std::vector<std::pair<double, VoiceId>> ranked;
    std::vector<VoiceId> outside;
    for (std::size_t idx = 0; idx < notes_.size(); ++idx) {
      if (bar_[idx] != bar_index)
        continue;
      const VoiceId voice = notes_[idx].voice;
      if (side(idx, out->delta, offset) == outward &&
          std::find(outside.begin(), outside.end(), voice) == outside.end())
        outside.push_back(voice);
      if (std::none_of(ranked.begin(), ranked.end(),
                       [voice](const auto& entry) { return entry.second == voice; })) {
        double sum = 0.0;
        int count = 0;
        for (std::size_t other = 0; other < notes_.size(); ++other) {
          if (bar_[other] == bar_index && notes_[other].voice == voice) {
            sum += pitch(other, out->delta);
            ++count;
          }
        }
        ranked.emplace_back(sum / count, voice);
      }
    }
    std::sort(ranked.begin(), ranked.end(), [outward](const auto& lhs, const auto& rhs) {
      if (lhs.first != rhs.first)
        return outward > 0 ? lhs.first > rhs.first : lhs.first < rhs.first;
      return lhs.second < rhs.second;
    });

    const auto membersOf = [&](const std::vector<VoiceId>& voices) {
      std::vector<std::size_t> members;
      for (std::size_t idx = 0; idx < notes_.size(); ++idx) {
        if (bar_[idx] == bar_index &&
            std::find(voices.begin(), voices.end(), notes_[idx].voice) != voices.end())
          members.push_back(idx);
      }
      return members;
    };
    const auto anyPinned = [&](const std::vector<std::size_t>& members) {
      return std::any_of(members.begin(), members.end(),
                         [&](std::size_t idx) { return pinned_[idx]; });
    };
    const auto apply = [&](const std::vector<std::size_t>& members, bool crossing) {
      for (std::size_t idx : members) {
        out->delta[idx] += shift;
        if (pinned_[idx])
          ++out->pinned;
      }
      out->moved += members.size();
      if (crossing)
        out->crossing += members.size();
    };

    // The smallest run of adjacent voices, from the moving edge, that takes
    // every voice outside the compass, crosses nothing left in place and holds
    // no pinned note.
    std::vector<VoiceId> group;
    for (const auto& entry : ranked) {
      group.push_back(entry.second);
      const bool covers = std::all_of(outside.begin(), outside.end(), [&group](VoiceId voice) {
        return std::find(group.begin(), group.end(), voice) != group.end();
      });
      if (!covers)
        continue;
      std::vector<VoiceId> closed = group;
      closeOverDoublings(bar_index, &closed);
      const std::vector<std::size_t> members = membersOf(closed);
      if (!anyPinned(members) && fits(members, shift, offset, out->delta, /*keep_order=*/true)) {
        apply(members, /*crossing=*/false);
        return;
      }
    }
    // No such group: the outside voices move alone, crossing what they must.
    std::vector<VoiceId> alone = outside;
    closeOverDoublings(bar_index, &alone);
    const std::vector<std::size_t> members = membersOf(alone);
    if (fits(members, shift, offset, out->delta, /*keep_order=*/false)) {
      apply(members, /*crossing=*/true);
      return;
    }
    // A bar wider than the compass in one voice: only its outside notes move.
    std::vector<std::size_t> stray;
    for (std::size_t idx : members) {
      if (side(idx, out->delta, offset) == outward)
        stray.push_back(idx);
    }
    apply(stray, /*crossing=*/true);
  }

  const std::vector<NoteEvent>& notes_;
  const std::vector<NoteProvenance>& provenance_;
  const Material& material_;
  const HarmonicPlan& harmony_;
  InstrumentPitchRange range_;
  Tick bar_ticks_ = kTicksPerBar;
  std::vector<std::size_t> bar_;
  std::vector<bool> pinned_;
};

}  // namespace

std::optional<CompassPlacement> placeInOutputCompass(
    ComposeResult* result, Material* material, const HarmonicPlan& harmony, Key key,
    InstrumentType instrument, Tick ticks_per_bar,
    const std::function<bool(const ComposeResult&)>& accept) {
  const std::optional<int> nearest = selectOutputOctaveShift(result->notes, key, instrument);
  if (!nearest)
    return std::nullopt;
  CompassPlacement placement;
  placement.octave_shift = *nearest;
  const InstrumentPitchRange range = pitchRangeFor(instrument);
  if (result->notes.empty())
    return placement;

  const int key_shift = keyTranspositionSemitones(key);
  int low = 127;
  int high = 0;
  for (const NoteEvent& note : result->notes) {
    low = std::min(low, static_cast<int>(note.pitch) + key_shift);
    high = std::max(high, static_cast<int>(note.pitch) + key_shift);
  }

  // Every displacement leaving less than an octave outside on either side is a
  // candidate, ranked by pinned notes moved, then notes moved across voices,
  // then notes moved; a whole-score fit moves none and wins outright.
  const Planner planner(*result, *material, harmony, range, ticks_per_bar);
  std::vector<Plan> plans;
  for (int octaves = -10; octaves <= 10; ++octaves) {
    const int shift = octaves * interval::kOctave;
    if (static_cast<int>(range.low) - (low + shift) >= interval::kOctave ||
        (high + shift) - static_cast<int>(range.high) >= interval::kOctave)
      continue;
    Plan candidate = planner.plan(key_shift + shift);
    candidate.octave_shift = shift;
    plans.push_back(std::move(candidate));
  }
  const auto rank = [](const Plan& plan) {
    return std::make_tuple(plan.pinned, plan.crossing, plan.moved, std::abs(plan.octave_shift),
                           plan.octave_shift);
  };
  std::sort(plans.begin(), plans.end(),
            [&rank](const Plan& lhs, const Plan& rhs) { return rank(lhs) < rank(rhs); });

  for (Plan& plan : plans) {
    planner.settleSeams(key_shift + plan.octave_shift, &plan);
    if (plan.moved == 0) {
      placement.octave_shift = plan.octave_shift;
      return placement;
    }
    ComposeResult moved = *result;
    for (std::size_t idx = 0; idx < moved.notes.size(); ++idx) {
      const int delta = plan.delta[idx];
      if (delta == 0)
        continue;
      moved.notes[idx].pitch = static_cast<std::uint8_t>(moved.notes[idx].pitch + delta);
      if (idx < moved.provenance.size() && moved.provenance[idx].has_authored_note) {
        moved.provenance[idx].authored_pitch =
            static_cast<std::uint8_t>(moved.provenance[idx].authored_pitch + delta);
      }
    }
    // `accept` reads the score against the material, so its declarations move first.
    std::vector<SuspensionPattern> declared = planner.movedSuspensions(plan.delta);
    material->suspension_patterns.swap(declared);
    if (accept(moved)) {
      *result = std::move(moved);
      placement.octave_shift = plan.octave_shift;
      placement.displaced_notes = plan.moved;
      placement.crossing_notes = plan.crossing;
      placement.pinned_notes = plan.pinned;
      return placement;
    }
    material->suspension_patterns.swap(declared);
  }
  return placement;
}

void requireInsideCompass(const std::vector<NoteEvent>& notes, InstrumentType instrument,
                          int sounding_shift, ValidationReport* report) {
  if (countCompassViolations(notes, instrument, sounding_shift) == 0)
    return;
  ValidationFailure failure;
  failure.rule_id = "outside_instrument_compass";
  failure.kind = FailKind::MusicalFail;
  report->failures.push_back(failure);
}

}  // namespace bach::composer
