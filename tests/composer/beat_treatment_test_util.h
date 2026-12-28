#ifndef BACH_TESTS_COMPOSER_BEAT_TREATMENT_TEST_UTIL_H
#define BACH_TESTS_COMPOSER_BEAT_TREATMENT_TEST_UTIL_H

// How each dissonant beat of a score is treated: what the dissonant tone was before the beat
// and where it goes after. A pair of voices takes the better treated of its two tones, a beat
// the worst of its pairs. A fourth is never read as a dissonance.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <string>
#include <vector>

#include "core/basic_types.h"

namespace bach::composer::test {

/// Treatments from the best to the worst. "Prepared" is sounding before the beat, struck again
/// at once included, and consonant with the other voice, or alone, when it began.
enum class BeatTreatment : std::uint8_t {
  Suspended,   // prepared, left by a step down
  Retarded,    // prepared, left by a step up
  Passing,     // entered and left by step
  Leaning,     // entered by a leap or after a rest, left by step
  Abandoned,   // prepared or entered by step, then left by a leap or a rest
  Unprepared,  // neither prepared nor entered by step, and left by a leap or a rest
};

struct BeatCounts {
  int beats = 0;                 // Beats on which two different tones sound.
  int dissonant = 0;             // Those with a dissonant pair.
  std::array<int, 6> treated{};  // The dissonant ones by BeatTreatment.
  int bare = 0;                  // Untreated ones whose tones fit in no seventh chord.

  int of(BeatTreatment kind) const { return treated[static_cast<std::size_t>(kind)]; }
  int untreated() const { return of(BeatTreatment::Abandoned) + of(BeatTreatment::Unprepared); }
};

/// The most a stretch may hold: two rates per 100 beats and one count.
struct BeatBounds {
  double untreated = 0.0;
  double bare = 0.0;
  int unprepared = 0;
};

/// The names of the bounds `counts` passes, each followed by a space; empty when it keeps all.
inline std::string brokenBounds(const BeatCounts& counts, const BeatBounds& bounds) {
  std::string broken;
  if (100.0 * counts.untreated() > bounds.untreated * counts.beats)
    broken += "untreated ";
  if (100.0 * counts.bare > bounds.bare * counts.beats)
    broken += "bare ";
  if (counts.of(BeatTreatment::Unprepared) > bounds.unprepared)
    broken += "unprepared ";
  return broken;
}

inline bool dissonantOnBeat(int upper, int lower) {
  const int semis = std::abs(upper - lower) % 12;
  return semis == 1 || semis == 2 || semis == 6 || semis == 10 || semis == 11;
}

/// True when one dominant, minor, major, half-diminished or diminished seventh chord holds
/// every one of `pitches`.
inline bool fitsSeventhChord(const std::vector<int>& pitches) {
  constexpr std::array<std::array<int, 4>, 5> kChords = {
      {{0, 4, 7, 10}, {0, 3, 7, 10}, {0, 4, 7, 11}, {0, 3, 6, 10}, {0, 3, 6, 9}}};
  for (int root = 0; root < 12; ++root) {
    for (const auto& chord : kChords) {
      if (std::all_of(pitches.begin(), pitches.end(), [&](int pitch) {
            return std::find(chord.begin(), chord.end(), (pitch + 12 - root) % 12) != chord.end();
          }))
        return true;
    }
  }
  return false;
}

/// Reads the beats of a score voice by voice.
class BeatReader {
 public:
  explicit BeatReader(const std::vector<NoteEvent>& notes) {
    for (const NoteEvent& note : notes) {
      if (note.voice >= lines_.size())
        lines_.resize(note.voice + 1);
      lines_[note.voice].push_back({note.start_tick, note.start_tick + note.duration, note.pitch});
      end_ = std::max(end_, note.start_tick + note.duration);
    }
    for (auto& line : lines_) {
      std::stable_sort(line.begin(), line.end(),
                       [](const Tone& lhs, const Tone& rhs) { return lhs.start < rhs.start; });
    }
  }

  Tick end() const { return end_; }

  /// The beats of [from, until), counted from `from`.
  BeatCounts read(Tick from, Tick until) const {
    BeatCounts counts;
    for (Tick tick = from; tick < until; tick += kTicksPerBeat)
      readBeat(tick, &counts);
    return counts;
  }

 private:
  struct Tone {
    Tick start = 0;
    Tick end = 0;
    int pitch = 0;
  };
  struct Place {
    std::size_t line = 0;
    std::size_t index = 0;
  };

  const Tone& at(const Place& place) const { return lines_[place.line][place.index]; }

  // The latest tone of `line` begun by `tick`, when it still sounds.
  bool sounding(std::size_t line, Tick tick, Place* place) const {
    const auto& tones = lines_[line];
    const auto after =
        std::upper_bound(tones.begin(), tones.end(), tick,
                         [](Tick when, const Tone& tone) { return when < tone.start; });
    if (after == tones.begin() || std::prev(after)->end <= tick)
      return false;
    *place = {line, static_cast<std::size_t>(std::prev(after) - tones.begin())};
    return true;
  }

  static bool byStep(int from, int to) {
    const int semis = std::abs(to - from);
    return semis == 1 || semis == 2;
  }

  // How the tone at `place`, dissonant with the voice `other`, is treated. One that begins on
  // the beat is dissonant at its onset, so it is not prepared.
  BeatTreatment treatment(const Place& place, std::size_t other) const {
    const auto& tones = lines_[place.line];
    const int pitch = at(place).pitch;
    std::size_t first = place.index;
    while (first > 0 && tones[first - 1].pitch == pitch &&
           tones[first - 1].end >= tones[first].start)
      --first;
    std::size_t last = place.index;
    while (last + 1 < tones.size() && tones[last + 1].pitch == pitch &&
           tones[last].end >= tones[last + 1].start)
      ++last;

    Place against;
    const bool prepared = !sounding(other, tones[first].start, &against) ||
                          !dissonantOnBeat(at(against).pitch, pitch);
    const bool entered_by_step = first > 0 && tones[first - 1].end >= tones[first].start &&
                                 byStep(tones[first - 1].pitch, pitch);
    const bool left_by_step = last + 1 < tones.size() && tones[last].end >= tones[last + 1].start &&
                              byStep(pitch, tones[last + 1].pitch);
    if (!left_by_step)
      return prepared || entered_by_step ? BeatTreatment::Abandoned : BeatTreatment::Unprepared;
    if (prepared)
      return tones[last + 1].pitch < pitch ? BeatTreatment::Suspended : BeatTreatment::Retarded;
    return entered_by_step ? BeatTreatment::Passing : BeatTreatment::Leaning;
  }

  void readBeat(Tick tick, BeatCounts* counts) const {
    std::vector<Place> places;
    std::vector<int> pitches;
    for (std::size_t line = 0; line < lines_.size(); ++line) {
      Place place;
      if (!sounding(line, tick, &place))
        continue;
      places.push_back(place);
      pitches.push_back(at(place).pitch);
    }
    // Voices that share one tone, begun and ended together, sound as one.
    if (std::all_of(places.begin(), places.end(), [&](const Place& place) {
          const Tone& tone = at(place);
          const Tone& front = at(places.front());
          return tone.start == front.start && tone.end == front.end && tone.pitch == front.pitch;
        }))
      return;
    ++counts->beats;

    bool dissonant = false;
    BeatTreatment worst = BeatTreatment::Suspended;
    for (std::size_t idx = 0; idx < places.size(); ++idx) {
      for (std::size_t jdx = idx + 1; jdx < places.size(); ++jdx) {
        if (!dissonantOnBeat(pitches[idx], pitches[jdx]))
          continue;
        dissonant = true;
        worst = std::max(worst, std::min(treatment(places[idx], places[jdx].line),
                                         treatment(places[jdx], places[idx].line)));
      }
    }
    if (!dissonant)
      return;
    ++counts->dissonant;
    ++counts->treated[static_cast<std::size_t>(worst)];
    if (worst >= BeatTreatment::Abandoned && !fitsSeventhChord(pitches))
      ++counts->bare;
  }

  std::vector<std::vector<Tone>> lines_;
  Tick end_ = 0;
};

}  // namespace bach::composer::test

#endif  // BACH_TESTS_COMPOSER_BEAT_TREATMENT_TEST_UTIL_H
