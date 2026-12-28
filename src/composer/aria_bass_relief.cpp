#include "composer/aria_bass_relief.h"

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <iterator>
#include <tuple>
#include <utility>

#include "composer/bar_material.h"
#include "composer/texture_helpers.h"
#include "core/basic_types.h"
#include "core/pitch_utils.h"

namespace bach::composer {
namespace {

constexpr int kSilent = -1;
constexpr int kLeadingTone = 11;
constexpr int kMinorThird = 3;

// How far a line may leave its root: a fourth down, a sixth up.
constexpr int kReachBelow = 5;
constexpr int kReachAbove = 9;

// C2, the tonic ground tone and the lowest tone of any ground.
constexpr int kLowestTone = 36;

int pitchClass(int pitch) {
  return ((pitch % 12) + 12) % 12;
}

// The tones a bar on any ground may walk. Minor has both sixths and no flat seventh, which would
// stand against the leading tone over the dominant.
bool isBassScaleTone(int pitch, detail::Mode mode) {
  switch (pitchClass(pitch)) {
    case 0:
    case 2:
    case 5:
    case 7:
    case 9:
    case kLeadingTone:
      return true;
    case 4:
      return mode == detail::Mode::Major;
    case kMinorThird:
    case 8:
      return mode == detail::Mode::Minor;
    default:
      return false;
  }
}

bool isStep(int from, int onto) {
  const int size = std::abs(onto - from);
  return size == 1 || size == 2;
}

// The interval class over the bass where it is a dissonance or a fourth, else 0.
int clashOverBass(int upper, int bass) {
  const int over = pitchClass(upper - bass);
  switch (over) {
    case 1:
    case 2:
    case 5:
    case 6:
    case 10:
    case 11:
      return over;
    default:
      return 0;
  }
}

bool isNewClash(int upper, int bass, int written) {
  const int clash = clashOverBass(upper, bass);
  return upper != kSilent && clash != 0 && clash != clashOverBass(upper, written);
}

// The last note of `line` to start before `tick`, or null.
const MaterialNote* lastStartedBefore(const std::vector<MaterialNote>& line, Tick tick) {
  const auto next =
      std::lower_bound(line.begin(), line.end(), tick,
                       [](const MaterialNote& note, Tick at) { return note.start_tick < at; });
  return next == line.begin() ? nullptr : &*std::prev(next);
}

int pitchSounding(const std::vector<MaterialNote>& line, Tick tick) {
  const MaterialNote* note = lastStartedBefore(line, tick + 1);
  return note != nullptr && tick < note->start_tick + note->duration ? note->pitch : kSilent;
}

// What the voices do from one moment to the next: the tones over the bass, and which of the bar's
// bass tones sounds under them.
struct Motion {
  std::array<int, 2> from = {kSilent, kSilent};
  std::array<int, 2> onto = {kSilent, kSilent};
  std::size_t bass_from = 0;
  std::size_t bass_onto = 0;
  bool on_beat = false;
};

// One bar of the aria bass as written. Tone 0 is the one before the bar and the last tone the one
// after it.
struct BarReading {
  std::vector<int> written;
  std::vector<std::size_t> tone_of_note;  // From the bar's first note on.
  std::size_t first_note = 0;
  std::vector<bool> fixed;     // Per tone: the root the bar keeps.
  std::vector<int> strokes;    // Per tone: leading tones struck under a held one.
  std::vector<Motion> onsets;  // Every onset of any voice, up to the next bar's head.
  std::vector<Motion> beats;   // From each beat to the next.
};

bool strikesUnderHeldLeadingTone(const VoicesOverAriaBass& above, const MaterialNote& struck) {
  if (pitchClass(struck.pitch) != kLeadingTone)
    return false;
  return std::any_of(above.begin(), above.end(), [&](const std::vector<MaterialNote>* line) {
    const MaterialNote* held = lastStartedBefore(*line, struck.start_tick);
    return held != nullptr && pitchClass(held->pitch) == kLeadingTone &&
           struck.start_tick < held->start_tick + held->duration;
  });
}

BarReading readBar(const VoicesOverAriaBass& above, const std::vector<MaterialNote>& bass,
                   int bar) {
  const Tick head = barTick(bar);
  const Tick end = barTick(bar + 1);
  BarReading reading;
  const auto first =
      std::lower_bound(bass.begin(), bass.end(), head,
                       [](const MaterialNote& note, Tick at) { return note.start_tick < at; });
  reading.first_note = static_cast<std::size_t>(first - bass.begin());
  if (first == bass.begin())
    return reading;
  std::vector<Tick> ticks;
  std::vector<Tick> tone_starts = {std::prev(first)->start_tick};
  reading.written = {std::prev(first)->pitch};
  reading.fixed = {true};
  reading.strokes = {0};
  auto note = first;
  for (; note != bass.end() && note->start_tick < end; ++note) {
    // A tone struck twice in a row is one tone of the line.
    if (note == first || note->pitch != std::prev(note)->pitch) {
      reading.written.push_back(note->pitch);
      reading.fixed.push_back(note == first || note->start_tick == head + kHalf);
      reading.strokes.push_back(0);
      tone_starts.push_back(note->start_tick);
    }
    reading.tone_of_note.push_back(reading.written.size() - 1);
    reading.strokes.back() += strikesUnderHeldLeadingTone(above, *note) ? 1 : 0;
    ticks.push_back(note->start_tick);
  }
  if (note == bass.end())
    return {};
  reading.fixed.back() = true;
  reading.written.push_back(note->pitch);
  reading.fixed.push_back(true);
  reading.strokes.push_back(0);
  tone_starts.push_back(end);
  ticks.push_back(end);

  for (const std::vector<MaterialNote>* line : above) {
    auto upper =
        std::lower_bound(line->begin(), line->end(), head,
                         [](const MaterialNote& tone, Tick at) { return tone.start_tick < at; });
    for (; upper != line->end() && upper->start_tick < end; ++upper)
      ticks.push_back(upper->start_tick);
  }
  std::sort(ticks.begin(), ticks.end());
  ticks.erase(std::unique(ticks.begin(), ticks.end()), ticks.end());

  const auto tone_at = [&](Tick tick) {
    const auto next = std::upper_bound(tone_starts.begin(), tone_starts.end(), tick);
    return static_cast<std::size_t>(next - tone_starts.begin()) - 1;
  };
  const auto motion = [&](Tick from, Tick onto) {
    Motion read;
    for (std::size_t voice = 0; voice < above.size(); ++voice) {
      read.from[voice] = pitchSounding(*above[voice], from);
      read.onto[voice] = pitchSounding(*above[voice], onto);
    }
    read.bass_from = tone_at(from);
    read.bass_onto = tone_at(onto);
    read.on_beat = onto % kTicksPerBeat == 0;
    return read;
  };
  for (const Tick tick : ticks)
    reading.onsets.push_back(motion(tick - 1, tick));
  for (Tick tick = head + kTicksPerBeat; tick <= end; tick += kTicksPerBeat)
    reading.beats.push_back(motion(tick - kTicksPerBeat, tick));
  return reading;
}

int approachRank(const Motion& motion, std::size_t voice, const std::vector<int>& line) {
  const int from = motion.from[voice];
  const int onto = motion.onto[voice];
  if (from == kSilent || onto == kSilent || from == onto || motion.bass_from == motion.bass_onto)
    return kMotionRankClean;
  return perfectMotionRank(line[motion.bass_from], line[motion.bass_onto], from, onto);
}

// Searches the lines of one bar, tone by tone from its root.
class LineSearch {
 public:
  LineSearch(const BarReading& reading, detail::Mode mode)
      : reading_(reading), mode_(mode), root_(reading.written[1]), line_(reading.written) {
    for (const int strokes : reading.strokes)
      written_strokes_ += strokes;
    written_leaps_ = leaps(reading.written);
    written_off_beat_ = offBeatClashes(reading.written);
    offers_.resize(reading.written.size());
    for (std::size_t tone = 0; tone < reading.written.size(); ++tone)
      offers_[tone] = offersFor(tone);
  }

  std::vector<AriaBassLine> run() {
    extend(1);
    return std::move(admitted_);
  }

 private:
  struct Offer {
    int pitch = 0;
    bool by_step = false;  // Only entered and left by step.
  };

  std::vector<Offer> offersFor(std::size_t tone) const {
    const int written = reading_.written[tone];
    std::vector<Offer> offers;
    if (reading_.fixed[tone]) {
      offers.push_back({written, false});
      return offers;
    }
    const int lowest = std::max(kLowestTone, root_ - kReachBelow);
    for (int pitch = lowest; pitch <= root_ + kReachAbove; ++pitch) {
      const bool admitted = pitch == written || (pitch != root_ && isBassScaleTone(pitch, mode_) &&
                                                 soundsWithVoicesAbove(tone, pitch));
      if (admitted)
        offers.push_back({pitch, clashOverBass(pitch, root_) != 0 || clashesOffBeat(tone, pitch)});
    }
    return offers;
  }

  // Whether a tone doubles no leading tone and is no worse on a beat than the one written.
  bool soundsWithVoicesAbove(std::size_t tone, int pitch) const {
    const int written = reading_.written[tone];
    for (const Motion& onset : reading_.onsets) {
      if (onset.bass_onto != tone || pitchClass(pitch) != kLeadingTone)
        continue;
      for (const int upper : onset.onto) {
        if (upper != kSilent && pitchClass(upper) == kLeadingTone)
          return false;
      }
    }
    for (const Motion& beat : reading_.beats) {
      if (beat.bass_onto != tone)
        continue;
      for (const int upper : beat.onto) {
        if (upper == kSilent)
          continue;
        // The flat third against the leading tone sounds a sixth and is an augmented fifth.
        if (std::min(pitchClass(upper), pitchClass(pitch)) == kMinorThird &&
            std::max(pitchClass(upper), pitchClass(pitch)) == kLeadingTone)
          return false;
        if (isNewClash(upper, pitch, written))
          return false;
      }
    }
    return true;
  }

  bool clashesOffBeat(std::size_t tone, int pitch) const {
    const int written = reading_.written[tone];
    return std::any_of(reading_.onsets.begin(), reading_.onsets.end(), [&](const Motion& onset) {
      return onset.bass_onto == tone && !onset.on_beat &&
             std::any_of(onset.onto.begin(), onset.onto.end(),
                         [&](int upper) { return isNewClash(upper, pitch, written); });
    });
  }

  // The scale letter, one for both inflections of a degree.
  int letter(int pitch) const { return detail::diatonicLetter(pitch, /*tonic_pc=*/0, mode_); }

  // Whether the line may go from the tone before `tone` onto it.
  bool moves(std::size_t tone) const {
    const int from = line_[tone - 1];
    const int onto = line_[tone];
    if (from == reading_.written[tone - 1] && onto == reading_.written[tone])
      return true;
    return std::abs(onto - from) <= interval::kPerfect5th && letter(from) != letter(onto);
  }

  static int leaps(const std::vector<int>& line) {
    int count = 0;
    for (std::size_t tone = 1; tone < line.size(); ++tone)
      count += std::abs(line[tone] - line[tone - 1]) > 2 ? 1 : 0;
    return count;
  }

  // Dissonances and fourths over the bass off the beat.
  std::array<int, 2> offBeatClashes(const std::vector<int>& line) const {
    std::array<int, 2> count{};
    for (const Motion& onset : reading_.onsets) {
      if (onset.on_beat)
        continue;
      for (const int upper : onset.onto) {
        const int clash = upper == kSilent ? 0 : clashOverBass(upper, line[onset.bass_onto]);
        if (clash != 0)
          ++count[clash == interval::kPerfect4th ? 1 : 0];
      }
    }
    return count;
  }

  // Whether the line forms a perfect motion the bar as written did not.
  bool addsPerfectMotion() const {
    for (std::size_t voice = 0; voice < 2; ++voice) {
      for (const Motion& onset : reading_.onsets) {
        const int rank = approachRank(onset, voice, line_);
        if (rank != kMotionRankClean && rank != approachRank(onset, voice, reading_.written))
          return true;
      }
      for (const Motion& beat : reading_.beats) {
        const int rank = approachRank(beat, voice, line_);
        if (rank >= kMotionRankAntiParallel && rank != approachRank(beat, voice, reading_.written))
          return true;
      }
    }
    return false;
  }

  void extend(std::size_t tone) {
    if (tone == line_.size()) {
      admit();
      return;
    }
    for (const Offer& offer : offers_[tone]) {
      line_[tone] = offer.pitch;
      if (!moves(tone) || ((by_step_ || offer.by_step) && !isStep(line_[tone - 1], line_[tone])))
        continue;
      const bool outer = std::exchange(by_step_, offer.by_step);
      extend(tone + 1);
      by_step_ = outer;
    }
  }

  void admit() {
    AriaBassLine admitted;
    admitted.leaps = leaps(line_);
    for (std::size_t tone = 1; tone + 1 < line_.size(); ++tone) {
      const bool kept = line_[tone] == reading_.written[tone];
      const int strokes = kept ? reading_.strokes[tone] : 0;
      admitted.strokes += strokes;
      admitted.kept_places = admitted.kept_places * 2 + (strokes > 0 ? 1 : 0);
      admitted.changed += kept ? 0 : 1;
      admitted.tones.push_back(static_cast<std::uint8_t>(line_[tone]));
    }
    if (admitted.strokes >= written_strokes_ || admitted.leaps > written_leaps_)
      return;
    const std::array<int, 2> off_beat = offBeatClashes(line_);
    if (off_beat[0] > written_off_beat_[0] || off_beat[1] > written_off_beat_[1] ||
        addsPerfectMotion())
      return;
    admitted_.push_back(std::move(admitted));
  }

  const BarReading& reading_;
  detail::Mode mode_;
  int root_;
  int written_strokes_ = 0;
  int written_leaps_ = 0;
  std::array<int, 2> written_off_beat_{};
  std::vector<std::vector<Offer>> offers_;
  std::vector<int> line_;
  bool by_step_ = false;  // The tone the line stands on is left only by step.
  std::vector<AriaBassLine> admitted_;
};

std::vector<AriaBassLine> searchLines(const BarReading& reading, detail::Mode mode) {
  if (std::all_of(reading.strokes.begin(), reading.strokes.end(),
                  [](int strokes) { return strokes == 0; }))
    return {};
  return LineSearch(reading, mode).run();
}

}  // namespace

std::vector<AriaBassLine> admittedAriaBassLines(const VoicesOverAriaBass& above,
                                                const std::vector<MaterialNote>& bass,
                                                detail::Mode mode, int bar) {
  return searchLines(readBar(above, bass, bar), mode);
}

void relieveStruckLeadingTones(const VoicesOverAriaBass& above, detail::Mode mode, int first_bar,
                               int end_bar, std::vector<MaterialNote>* bass) {
  const auto weight = [](const AriaBassLine& line) {
    return std::make_tuple(line.strokes, line.kept_places, line.leaps, line.changed);
  };
  for (int bar = first_bar; bar < end_bar; ++bar) {
    const BarReading reading = readBar(above, *bass, bar);
    const std::vector<AriaBassLine> lines = searchLines(reading, mode);
    if (lines.empty())
      continue;
    const auto best = weight(*std::min_element(
        lines.begin(), lines.end(), [&](const AriaBassLine& lhs, const AriaBassLine& rhs) {
          return weight(lhs) < weight(rhs);
        }));
    std::vector<const AriaBassLine*> alike;
    for (const AriaBassLine& line : lines) {
      if (weight(line) == best)
        alike.push_back(&line);
    }
    const AriaBassLine& chosen = *alike[static_cast<std::size_t>(bar) % alike.size()];
    for (std::size_t idx = 0; idx < reading.tone_of_note.size(); ++idx)
      (*bass)[reading.first_note + idx].pitch = chosen.tones[reading.tone_of_note[idx] - 1];
  }
}

}  // namespace bach::composer
