#include "composer/leading_tone_arrival.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <utility>
#include <vector>

#include "composer/figuration_palette.h"
#include "composer/rule_helpers.h"
#include "composer/texture_helpers.h"
#include "core/pitch_utils.h"

namespace bach::composer {
namespace {

using Line = std::vector<MaterialNote>;
using Quarters = std::array<int, 3>;

constexpr int kSilent = -1;
constexpr Tick kQuarter = static_cast<Tick>(kTicksPerBeat);
constexpr Tick kBar = static_cast<Tick>(kTicksPerBar34);
/// A tone the ear still takes for a quarter where the line re-articulates after it.
constexpr Tick kHeardQuarter = kQuarter * 85 / 100;
constexpr int kWideLeap = interval::kPerfect5th;
constexpr int kMiddleLeapLimit = interval::kMajor6th;

int pitchClassOf(int pitch) {
  return ((pitch % interval::kOctave) + interval::kOctave) % interval::kOctave;
}

int direction(int from, int to) {
  return (to > from) - (to < from);
}

int tonicThird(detail::Mode mode) {
  return mode == detail::Mode::Minor ? interval::kMinor3rd : interval::kMajor3rd;
}

bool inTonicChord(int pitch, detail::Mode mode) {
  const int pcl = pitchClassOf(pitch);
  return pcl == 0 || pcl == tonicThird(mode) || pcl == interval::kPerfect5th;
}

std::vector<int> scaleTones(int lowest, int highest, detail::Mode mode) {
  std::vector<int> tones;
  for (int pitch = lowest; pitch <= highest; ++pitch) {
    if (rule_helpers::isDiatonicPc(static_cast<std::uint8_t>(pitchClassOf(pitch)), 0,
                                   mode == detail::Mode::Minor))
      tones.push_back(pitch);
  }
  return tones;
}

/// A seventh, more than an octave, or in minor the raised seventh beside the third.
bool isForbiddenMove(int from, int to, detail::Mode mode) {
  const int size = std::abs(to - from);
  if (size == interval::kMinor7th || size == interval::kMajor7th || size > interval::kOctave)
    return true;
  const int low = std::min(pitchClassOf(from), pitchClassOf(to));
  const int high = std::max(pitchClassOf(from), pitchClassOf(to));
  return mode == detail::Mode::Minor && high == interval::kMajor7th && low == interval::kMinor3rd;
}

/// Whether `tone` is of the tonic chord, or passes by step between its neighbours.
bool isChordalOrPassing(int before, int tone, int after, detail::Mode mode) {
  return inTonicChord(tone, mode) || (std::abs(tone - before) <= 2 && std::abs(after - tone) <= 2 &&
                                      direction(before, tone) == direction(tone, after));
}

/// Seconds and sevenths with their compounds, counted from `lower` upward.
bool isSecondOrSeventh(int upper, int lower) {
  const int size = pitchClassOf(upper - lower);
  return size == interval::kMinor2nd || size == interval::kMajor2nd ||
         size == interval::kMinor7th || size == interval::kMajor7th;
}

bool isDissonantOverBass(int upper, int bass) {
  const int size = pitchClassOf(upper - bass);
  return isSecondOrSeventh(upper, bass) || size == interval::kPerfect4th ||
         size == interval::kTritone;
}

/// Leaps of a fifth or more from `before` through `tones` to `after`; a silent end has none.
int wideLeaps(int before, const Quarters& tones, int after) {
  const auto wide = [](int from, int to) {
    return from != kSilent && to != kSilent && std::abs(to - from) >= kWideLeap ? 1 : 0;
  };
  return wide(before, tones[0]) + wide(tones[0], tones[1]) + wide(tones[1], tones[2]) +
         wide(tones[2], after);
}

/// The bar at `bar_tick` where `line` strikes three quarters in it and nothing else.
std::optional<Quarters> threeQuarters(const Line& line, Tick bar_tick) {
  Quarters tones{};
  std::size_t count = 0;
  for (const MaterialNote& note : line) {
    if (note.start_tick < bar_tick || note.start_tick >= bar_tick + kBar)
      continue;
    if (count == tones.size() || note.duration != kQuarter)
      return std::nullopt;
    tones[count++] = static_cast<int>(note.pitch);
  }
  return count == tones.size() ? std::optional<Quarters>(tones) : std::nullopt;
}

Line withQuarters(Line line, Tick bar_tick, const Quarters& tones) {
  for (MaterialNote& note : line) {
    if (note.start_tick >= bar_tick && note.start_tick < bar_tick + kBar)
      note.pitch = static_cast<std::uint8_t>(
          tones[static_cast<std::size_t>((note.start_tick - bar_tick) / kQuarter)]);
  }
  return line;
}

/// How often the line moves off a tone and back, or leaps twice in a row, touching one bar.
struct LineHabits {
  int whole_bar_returns = 0;  ///< Tone, another, the first again on the bar's three quarters.
  int returns = 0;            ///< The same in quarters anywhere.
  int double_leaps = 0;       ///< Two leaps of a fourth or more in a row.
};

LineHabits habitsAround(const Line& line, Tick bar_tick) {
  LineHabits habits;
  for (std::size_t idx = 0; idx + 2 < line.size(); ++idx) {
    const MaterialNote& first = line[idx];
    const MaterialNote& second = line[idx + 1];
    const MaterialNote& third = line[idx + 2];
    if (first.start_tick >= bar_tick + kBar || third.start_tick < bar_tick)
      continue;
    if (first.pitch == third.pitch && first.pitch != second.pitch &&
        second.start_tick - first.start_tick == kQuarter &&
        third.start_tick - second.start_tick == kQuarter && third.duration >= kHeardQuarter) {
      ++habits.returns;
      habits.whole_bar_returns += first.start_tick == bar_tick ? 1 : 0;
    }
    const auto leaps = [](const MaterialNote& from, const MaterialNote& to) {
      return from.start_tick + from.duration == to.start_tick &&
             std::abs(static_cast<int>(to.pitch) - static_cast<int>(from.pitch)) >=
                 interval::kPerfect4th;
    };
    habits.double_leaps += leaps(first, second) && leaps(second, third) ? 1 : 0;
  }
  return habits;
}

struct TopOffer {
  Quarters tones{};
  bool drops = false;
  bool new_turn = false;  ///< Its two directions are heard in no bar the line reaches back over.
  int leaps = 0;
  int kept = 0;
  int motion = 0;
};

struct MiddleOffer {
  Quarters tones{};
  LineHabits habits;
  int moved = 0;
};

std::pair<int, int> turnOf(const Quarters& tones) {
  return {direction(tones[0], tones[1]), direction(tones[1], tones[2])};
}

std::vector<TopOffer> topOffers(const Line& top, Tick bar_tick, const Quarters& own, int leading,
                                const TonicArrivalLimits& limits) {
  std::vector<std::pair<int, int>> turns;
  for (Tick back = kBar; back <= bar_tick - top.front().start_tick; back += kBar) {
    if (const std::optional<Quarters> tones = threeQuarters(top, bar_tick - back))
      turns.push_back(turnOf(*tones));
  }
  const int tonic = leading + 1;
  const int next = soundingMaterialPitch(top, bar_tick + kBar);
  const std::vector<int> scale = scaleTones(limits.floor, limits.ceiling, limits.mode);
  std::vector<TopOffer> offers;
  for (const int second : scale) {
    for (const int third : scale) {
      const Quarters tones = {tonic, second, third};
      if (second == tonic || third == second || third == next ||
          isForbiddenMove(third, next, limits.mode) ||
          !isChordalOrPassing(tonic, second, third, limits.mode) ||
          !isChordalOrPassing(second, third, next, limits.mode))
        continue;
      TopOffer offer;
      offer.tones = tones;
      offer.drops = std::abs(second - tonic) >= kWideLeap;
      offer.new_turn = std::find(turns.begin(), turns.end(), turnOf(tones)) == turns.end();
      offer.leaps = wideLeaps(leading, tones, next);
      offer.kept = (second == own[1] ? 1 : 0) + (third == own[2] ? 1 : 0);
      offer.motion = std::abs(second - tonic) + std::abs(third - second) + std::abs(next - third);
      offers.push_back(offer);
    }
  }
  return offers;
}

std::vector<MiddleOffer> middleOffers(const Line& middle, Tick bar_tick, const Quarters& own,
                                      const TonicArrivalLimits& limits) {
  const int before = soundingMaterialPitch(middle, bar_tick - 1);
  const int next = soundingMaterialPitch(middle, bar_tick + kBar);
  const int own_leaps = wideLeaps(before, own, next);
  const std::vector<int> scale = scaleTones(limits.floor, limits.ceiling, limits.mode);
  const auto moves = [](int from, int to) {
    return from != to && std::abs(to - from) <= kMiddleLeapLimit;
  };
  std::vector<MiddleOffer> offers;
  for (const int first : scale) {
    if ((!inTonicChord(first, limits.mode) && first != own[0]) ||
        (before != kSilent && isForbiddenMove(before, first, limits.mode)))
      continue;
    for (const int second : scale) {
      if (!moves(first, second))
        continue;
      for (const int third : scale) {
        const Quarters tones = {first, second, third};
        if (!moves(second, third) || (next != kSilent && !moves(third, next)) ||
            !isChordalOrPassing(first, second, third, limits.mode) ||
            !isChordalOrPassing(second, third, next, limits.mode) ||
            wideLeaps(before, tones, next) > own_leaps)
          continue;
        MiddleOffer offer;
        offer.tones = tones;
        offer.habits = habitsAround(withQuarters(middle, bar_tick, tones), bar_tick);
        offer.moved =
            (first != own[0] ? 1 : 0) + (second != own[1] ? 1 : 0) + (third != own[2] ? 1 : 0);
        offers.push_back(offer);
      }
    }
  }
  return offers;
}

/// What decides between two clean offers, the first difference first; least is best.
using OfferOrder = std::array<int, 12>;

OfferOrder orderOf(const TopOffer& top, const MiddleOffer& middle, const LineHabits& own, int bass,
                   detail::Mode mode) {
  int leaps_and_seconds = std::max(0, middle.habits.double_leaps - own.double_leaps);
  int dissonances = 0;
  // A second or seventh struck between the uppers and a pair of leaps count one for one: no figure
  // of Bach's orders these two kinds against each other at this place; it is no weight to tune.
  for (std::size_t beat = 1; beat < top.tones.size(); ++beat) {
    leaps_and_seconds += isSecondOrSeventh(top.tones[beat], middle.tones[beat]) ? 1 : 0;
    dissonances += (isDissonantOverBass(top.tones[beat], bass) ? 1 : 0) +
                   (isDissonantOverBass(middle.tones[beat], bass) ? 1 : 0);
  }
  return {top.drops ? 1 : 0,
          std::max(0, middle.habits.whole_bar_returns - own.whole_bar_returns),
          pitchClassOf(middle.tones[0]) != tonicThird(mode) ? 1 : 0,
          leaps_and_seconds,
          top.new_turn ? 1 : 0,
          middle.habits.whole_bar_returns,
          top.leaps,
          dissonances,
          middle.habits.returns,
          middle.moved,
          -top.kept,
          top.motion};
}

/// Whether every perfect interval from the bar's head to the next is reached by a clean motion.
bool reachesPerfectsCleanly(const UpperBarLines& lines, Tick bar_tick) {
  const std::array<const Line*, 3> voices = {&lines.top, &lines.middle, &lines.ground};
  for (const Line* struck : voices) {
    for (const MaterialNote& note : *struck) {
      const Tick tick = note.start_tick;
      if (tick < bar_tick || tick > bar_tick + kBar)
        continue;
      Quarters before{};
      Quarters now{};
      for (std::size_t voice = 0; voice < voices.size(); ++voice) {
        before[voice] = soundingMaterialPitch(*voices[voice], tick - 1);
        now[voice] = soundingMaterialPitch(*voices[voice], tick);
      }
      const auto clean = [&](std::size_t upper, std::size_t lower) {
        return perfectMotionRank(before[upper], now[upper], before[lower], now[lower]) ==
               kMotionRankClean;
      };
      // Top and ground can meet only where the ground leaps an octave up to a bar opened on C or G.
      if (!clean(0, 1) || !clean(0, 2) || !clean(1, 2))
        return false;
    }
  }
  return true;
}

}  // namespace

std::optional<TonicArrival> chooseTonicArrival(const UpperBarLines& lines, Tick bar_tick,
                                               const TonicArrivalLimits& limits) {
  const std::optional<Quarters> own_top = threeQuarters(lines.top, bar_tick);
  const std::optional<Quarters> own_middle = threeQuarters(lines.middle, bar_tick);
  const int leading = soundingMaterialPitch(lines.top, bar_tick - 1);
  if (!own_top || !own_middle || leading + 1 > limits.ceiling)
    return std::nullopt;

  const std::vector<TopOffer> tops = topOffers(lines.top, bar_tick, *own_top, leading, limits);
  const std::vector<MiddleOffer> middles =
      middleOffers(lines.middle, bar_tick, *own_middle, limits);
  const LineHabits own_habits = habitsAround(lines.middle, bar_tick);
  const int bass = soundingMaterialPitch(lines.ground, bar_tick);

  std::optional<TonicArrival> best;
  OfferOrder best_order{};
  for (const TopOffer& top : tops) {
    for (const MiddleOffer& middle : middles) {
      const OfferOrder order = orderOf(top, middle, own_habits, bass, limits.mode);
      if (best && order >= best_order)
        continue;
      const UpperBarLines offered = {withQuarters(lines.top, bar_tick, top.tones),
                                     withQuarters(lines.middle, bar_tick, middle.tones),
                                     lines.ground};
      if (!reachesPerfectsCleanly(offered, bar_tick))
        continue;
      best = TonicArrival{top.tones, middle.tones};
      best_order = order;
    }
  }
  // Only the middle's own first tone can lie outside the chord, and there the bar stays: over the
  // sixth an ornament would strike the leading tone again just as the top's arrives.
  if (best && !inTonicChord(best->middle[0], limits.mode))
    return std::nullopt;
  return best;
}

}  // namespace bach::composer
