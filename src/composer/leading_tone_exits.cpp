#include "composer/leading_tone_exits.h"

#include <algorithm>
#include <cstdlib>
#include <iterator>
#include <optional>
#include <unordered_map>
#include <utility>

#include "composer/figuration.h"
#include "composer/figuration_palette.h"
#include "composer/harness_fixture.h"
#include "composer/rule_helpers.h"
#include "composer/texture_helpers.h"
#include "composer/voice_intent.h"

namespace bach::composer {
namespace {

constexpr Tick kBeat = kTicksPerBeat;
constexpr int kVoices = 3;
// Nearest a leading tone's tonic may come without a cure, and the farthest a cure may set it.
constexpr Tick kAnswered = 4 * kBeat;
constexpr Tick kNearTonic = 2 * kBeat;

enum Fault : std::size_t {
  kDissonanceOnBeat,  // fourths over the lowest voice included.
  kClashOnBeat,
  kNoChordOnBeat,  // three voices on tones of no one triad or seventh chord.
  kDissonance,
  kHarshDissonance,
  kFourthOverLowest,
  kDoubledLeadingTone,
  kOffChordOnBeat,
  kOffChordAtBarHead,  // which figuration may not open a bar on.
  kPlainSeventhOverDominant,
  kCrossRelation,
  kBattuta,
  kHiddenPerfect,
  kParallelPerfect,  // in contrary motion too.
  kAwkwardLeap,
  kWideLeap,
  kAugmentedSecond,
  kInflectedStep,
  kUnresolvedEnd,  // a held dissonance left before a rest by no fall of a step.
  kRepeat,
  kTwoWideLeaps,
  kLeapsOneWay,
  kUnansweredLead,
  kSeventhStruckOnBeat,  // or a second.
  kFaultCount,
};
using FaultCounts = std::array<int, kFaultCount>;

void addTo(FaultCounts& sum, const FaultCounts& more) {
  std::transform(sum.begin(), sum.end(), more.begin(), sum.begin(), std::plus<int>());
}

bool isWithin(const FaultCounts& counts, const FaultCounts& limit) {
  return std::equal(counts.begin(), counts.end(), limit.begin(), std::less_equal<int>());
}

int perfectArrivals(const FaultCounts& counts) {
  return counts[kBattuta] + counts[kHiddenPerfect] + counts[kParallelPerfect];
}

// What a figuration drawn beside a line since moved is cleared of.
int faultsBesideMovedLine(const FaultCounts& counts) {
  return perfectArrivals(counts) + counts[kDoubledLeadingTone] + counts[kAwkwardLeap] +
         counts[kLeapsOneWay] + counts[kUnresolvedEnd] + counts[kNoChordOnBeat];
}

bool isDissonant(int semitones) {
  return semitones == 1 || semitones == 2 || semitones == 6 || semitones == 10 || semitones == 11;
}

// Whether three voices sound tones of one triad or seventh chord; two pitch classes always do.
bool isOneChord(int first, int second, int third) {
  constexpr std::array<std::array<int, 4>, 6> kChords = {
      {{0, 4, 7, 10}, {0, 4, 7, 11}, {0, 3, 7, 10}, {0, 3, 6, 10}, {0, 3, 6, 9}, {0, 4, 8, 8}}};
  first %= 12;
  second %= 12;
  third %= 12;
  if (first == second || second == third || third == first)
    return true;
  for (int root = 0; root < 12; ++root) {
    const auto holds = [&](const std::array<int, 4>& chord) {
      const auto has = [&](int pitch) {
        return std::find(chord.begin(), chord.end(), (pitch - root + 12) % 12) != chord.end();
      };
      return has(first) && has(second) && has(third);
    };
    if (std::any_of(kChords.begin(), kChords.end(), holds))
      return true;
  }
  return false;
}

class FigurationSettler {
 public:
  FigurationSettler(const HarmonicPlan& plan, const std::vector<VoiceStretch>& statements,
                    const std::array<int, 3>& band_lo, const std::array<int, 3>& band_hi,
                    FinishedLines& lines)
      : plan_(plan), statements_(statements), band_lo_(band_lo), band_hi_(band_hi), lines_(lines) {}

  // `followers` are the figures that set out from where a moved line ends.
  void clearBeside(const std::vector<VoiceStretch>& moved,
                   const std::vector<VoiceStretch>& followers) {
    for (int voice = 0; voice < kVoices; ++voice) {
      readVoice(voice);
      for (int index = 1; index < size(); ++index) {
        const Tick onset = at(index).start;
        const auto is_beside = [&](const VoiceStretch& line) {
          return onset >= line.start && onset <= line.end;
        };
        const auto is_in = [&](const VoiceStretch& figure) {
          return figure.voice == voice && onset >= figure.start && onset < figure.end;
        };
        if (at(index).figure != nullptr &&
            (std::any_of(moved.begin(), moved.end(), is_beside) ||
             (!besideStatement(index) && std::any_of(followers.begin(), followers.end(), is_in))))
          clearTone(index);
      }
    }
  }

  void answerLeadingTones() {
    for (int voice = 0; voice < kVoices; ++voice) {
      readVoice(voice);
      for (int index = 0; index < size(); ++index)
        answerLeadingTone(index);
    }
  }

 private:
  struct Move {
    int index = 0;
    int pitch = 0;
  };
  // Semitones leapt past a fifth, semitones moved.
  using Cost = std::pair<int, int>;
  // What a tone is by itself, the other voices standing.
  struct Placed {
    FaultCounts verticals{};
    bool leading_tone = false;
  };
  // The key and the other voices at the attack of a tone and just before it, -1 at a rest.
  struct Around {
    KeyContext key;
    std::array<int, kVoices> now{};
    std::array<int, kVoices> before{};
  };
  struct Search {
    int low = 0;
    int high = 0;
    FaultCounts limit{};
    int targets = 0;  // faults the moves are made for; they must fall below this.
    int lead = -1;    // the leading tone to answer, or -1 to clear a tone.
    std::optional<std::pair<Cost, std::vector<Move>>> best;
  };

  void readVoice(int voice) {
    voice_ = voice;
    placed_.clear();
    around_.clear();
    for (const FinishedTone& tone : line()) {
      Around around;
      around.key = keyAt(tone.start);
      around.now.fill(-1);
      around.before.fill(-1);
      for (int other = 0; other < kVoices; ++other) {
        const std::vector<FinishedTone>& beside = lines_[static_cast<std::size_t>(other)];
        const FinishedTone* now = other == voice_ ? nullptr : sounding(beside, tone.start);
        if (now == nullptr)
          continue;
        around.now[static_cast<std::size_t>(other)] = now->pitch;
        around.before[static_cast<std::size_t>(other)] = lastBefore(beside, tone.start);
      }
      around_.push_back(around);
    }
  }

  // The tone at `index` as it would be at `pitch`, read once.
  const Placed& placed(int index, int pitch) {
    const auto [entry, is_new] = placed_.try_emplace(index * 128 + pitch);
    if (is_new) {
      FinishedTone tone = at(index);
      tone.pitch = pitch;
      countVerticals(tone, entry->second.verticals);
      entry->second.leading_tone = around_[static_cast<std::size_t>(index)].key.is_minor &&
                                   rule_helpers::isContextualLeadingTone(
                                       static_cast<std::uint8_t>(pitch), plan_, tone.start);
    }
    return entry->second;
  }

  std::vector<FinishedTone>& line() { return lines_[static_cast<std::size_t>(voice_)]; }
  int size() { return static_cast<int>(line().size()); }
  FinishedTone& at(int index) { return line()[static_cast<std::size_t>(index)]; }
  bool joinsNext(int index) {
    return index >= 0 && index + 1 < size() && at(index).end == at(index + 1).start;
  }
  KeyContext keyAt(Tick tick) const { return rule_helpers::keyAt(plan_, tick); }

  static const FinishedTone* sounding(const std::vector<FinishedTone>& voice, Tick tick) {
    const auto next =
        std::upper_bound(voice.begin(), voice.end(), tick,
                         [](Tick onset, const FinishedTone& tone) { return onset < tone.start; });
    if (next == voice.begin() || std::prev(next)->end <= tick)
      return nullptr;
    return &*std::prev(next);
  }

  static int lastBefore(const std::vector<FinishedTone>& voice, Tick tick) {
    const auto next =
        std::lower_bound(voice.begin(), voice.end(), tick,
                         [](const FinishedTone& tone, Tick onset) { return tone.start < onset; });
    return next == voice.begin() ? -1 : std::prev(next)->pitch;
  }

  bool isLeadingTone(int index) { return placed(index, at(index).pitch).leading_tone; }

  // Ticks from the end of the leading tone at `index` to the tonic above it, or -1 where the
  // voice takes the plain seventh first.
  long ticksToTonic(int index) {
    const int lead = at(index).pitch;
    for (int next = index + 1; next < size(); ++next) {
      if (at(next).pitch % 12 == (lead + 11) % 12)
        return -1;
      if (at(next).pitch == lead + 1)
        return static_cast<long>(at(next).start - at(index).end);
    }
    return -1;
  }

  bool strikesAgain(int index) {
    const int lead = at(index).pitch;
    for (int next = index + 1; next < size(); ++next) {
      if (at(next).pitch == lead)
        return true;
      if (at(next).pitch == lead + 1 || at(next).pitch % 12 == (lead + 11) % 12)
        return false;
    }
    return false;
  }

  bool waitsForTonic(int index, Tick within) {
    if (!isLeadingTone(index) || strikesAgain(index))
      return false;
    const long reached = ticksToTonic(index);
    return reached < 0 || reached > static_cast<long>(within);
  }

  // Counts a tone of this voice against the other voices at its attack and at theirs under it.
  void countVerticals(const FinishedTone& tone, FaultCounts& counts) {
    std::vector<Tick> onsets = {tone.start};
    std::vector<HeardTone> heard;
    for (int other = 0; other < kVoices; ++other) {
      if (other == voice_)
        continue;
      const std::vector<FinishedTone>& voice = lines_[static_cast<std::size_t>(other)];
      auto near = std::lower_bound(
          voice.begin(), voice.end(), tone.start,
          [](const FinishedTone& one, Tick onset) { return one.end + kBeat <= onset; });
      for (; near != voice.end() && near->start <= tone.end; ++near) {
        heard.push_back({near->pitch, std::max(near->start, tone.start)});
        if (near->start > tone.start && near->start < tone.end)
          onsets.push_back(near->start);
      }
    }
    std::sort(onsets.begin(), onsets.end());
    onsets.erase(std::unique(onsets.begin(), onsets.end()), onsets.end());
    counts[kCrossRelation] += formsCrossRelation(tone.pitch, heard, plan_) ? 1 : 0;
    const int leading = (keyAt(tone.start).tonic_pc + 11) % 12;
    for (const Tick onset : onsets) {
      std::array<const FinishedTone*, kVoices> others{};
      int lowest = tone.pitch;
      for (int other = 0; other < kVoices; ++other) {
        if (other != voice_)
          others[static_cast<std::size_t>(other)] =
              sounding(lines_[static_cast<std::size_t>(other)], onset);
        if (const FinishedTone* one = others[static_cast<std::size_t>(other)])
          lowest = std::min(lowest, one->pitch);
      }
      const bool on_beat = onset % kBeat == 0;
      const FinishedTone* next = others[static_cast<std::size_t>((voice_ + 1) % kVoices)];
      const FinishedTone* last = others[static_cast<std::size_t>((voice_ + 2) % kVoices)];
      if (on_beat && next != nullptr && last != nullptr)
        counts[kNoChordOnBeat] += isOneChord(tone.pitch, next->pitch, last->pitch) ? 0 : 1;
      for (int other = 0; other < kVoices; ++other) {
        const FinishedTone* one = others[static_cast<std::size_t>(other)];
        if (one == nullptr)
          continue;
        const int semitones = std::abs(one->pitch - tone.pitch) % 12;
        const bool fourth = semitones == 5 && std::min(one->pitch, tone.pitch) == lowest;
        const bool clash = isDissonant(semitones);
        counts[kDissonance] += clash || fourth ? 1 : 0;
        counts[kFourthOverLowest] += fourth ? 1 : 0;
        counts[kHarshDissonance] += clash && semitones != 2 && semitones != 10 ? 1 : 0;
        counts[kDissonanceOnBeat] += (clash || fourth) && on_beat ? 1 : 0;
        counts[kClashOnBeat] += clash && on_beat ? 1 : 0;
        const bool struck = one->start == onset || tone.start == onset;
        counts[kSeventhStruckOnBeat] += clash && struck && on_beat && semitones != 6 ? 1 : 0;
        counts[kDoubledLeadingTone] +=
            tone.pitch % 12 == leading && one->pitch % 12 == leading ? 1 : 0;
      }
    }
    if (tone.start % kBeat == 0 &&
        (rule_helpers::chordPcsAt(plan_, tone.start) & detail::pcBit(tone.pitch % 12)) == 0)
      ++counts[kOffChordOnBeat];
    const KeyContext key = keyAt(tone.start);
    if (key.is_minor && tone.pitch % 12 == (key.tonic_pc + 10) % 12 &&
        (rule_helpers::chordPcsAt(plan_, tone.start) & detail::pcBit(leading)) != 0)
      ++counts[kPlainSeventhOverDominant];
    counts[kOffChordAtBarHead] +=
        tone.start % kTicksPerBar == 0 &&
                !rule_helpers::isFigurationAnchorTone(plan_, tone.start, tone.pitch)
            ? 1
            : 0;
  }

  // Whether the tone at `index`, the last before a rest, leaves a dissonance over the lowest voice
  // that was held from the beat before it, and does not leave it by a step down.
  bool endsUnresolved(int index) {
    const Tick beat = (at(index).start - 1) / kBeat * kBeat;
    const int held = at(index - 1).pitch;
    if (index + 1 >= size() || at(index - 1).start > beat)
      return false;
    const auto lowest_other = [&](Tick tick) {
      int lowest = -1;
      for (int other = 0; other < kVoices; ++other) {
        const FinishedTone* tone =
            other == voice_ ? nullptr : sounding(lines_[static_cast<std::size_t>(other)], tick);
        if (tone != nullptr && (lowest < 0 || tone->pitch < lowest))
          lowest = tone->pitch;
      }
      return lowest;
    };
    const int lowest = lowest_other(beat);
    if (lowest < 0 || held <= lowest || lowest_other(at(index).start) != lowest ||
        rule_helpers::isConsonantAboveBass(static_cast<std::uint8_t>(held),
                                           static_cast<std::uint8_t>(lowest)))
      return false;
    const int fall = held - at(index).pitch;
    return fall != 1 && fall != 2;
  }

  // Counts the step into the tone at `index`, and the two around it.
  void countSteps(int index, FaultCounts& counts) {
    const FinishedTone& tone = at(index);
    const int from = at(index - 1).pitch;
    const Around& around = around_[static_cast<std::size_t>(index)];
    for (int other = 0; other < kVoices; ++other) {
      if (other == voice_)
        continue;
      const int now = around.now[static_cast<std::size_t>(other)];
      const int before = around.before[static_cast<std::size_t>(other)];
      if (now < 0 || before < 0)
        continue;
      switch (other > voice_ ? perfectMotionRank(from, tone.pitch, before, now)
                             : perfectMotionRank(before, now, from, tone.pitch)) {
        case kMotionRankClean:
          break;
        case kMotionRankBattuta:
          ++counts[kBattuta];
          break;
        case kMotionRankHidden:
          ++counts[kHiddenPerfect];
          break;
        default:
          ++counts[kParallelPerfect];
          break;
      }
    }
    if (!joinsNext(index - 1))
      return;
    const int leap = std::abs(tone.pitch - from);
    const bool is_bass = voice_ + 1 == kVoices;
    const KeyContext& key = around.key;
    counts[kAwkwardLeap] += isAwkwardLeap(from, tone.pitch) ? 1 : 0;
    // A bass falls and rises by octaves as other voices do not.
    counts[kWideLeap] += leap >= 9 && !(is_bass && leap == 12) ? 1 : 0;
    counts[kRepeat] += leap == 0 ? 1 : 0;
    const detail::Mode mode = key.is_minor ? detail::Mode::Minor : detail::Mode::Major;
    counts[kAugmentedSecond] +=
        detail::isAugmentedSecond(from, tone.pitch, key.tonic_pc, mode) ? 1 : 0;
    counts[kInflectedStep] +=
        leap == 1 && detail::spelledInterval(from, tone.pitch, key.tonic_pc, mode).number == 1 ? 1
                                                                                               : 0;
    if (!joinsNext(index)) {
      counts[kUnresolvedEnd] += endsUnresolved(index) ? 1 : 0;
      return;
    }
    const int onward = at(index + 1).pitch - tone.pitch;
    counts[kTwoWideLeaps] += !is_bass && leap >= 7 && std::abs(onward) >= 7 ? 1 : 0;
    counts[kLeapsOneWay] +=
        leap >= 5 && std::abs(onward) >= 5 && (tone.pitch > from) == (onward > 0) ? 1 : 0;
  }

  FaultCounts faultsOf(int low, int high) {
    FaultCounts counts{};
    for (int index = low; index <= high; ++index) {
      addTo(counts, placed(index, at(index).pitch).verticals);
      counts[kUnansweredLead] += waitsForTonic(index, kNearTonic) ? 1 : 0;
      if (index > 0)
        countSteps(index, counts);
    }
    return counts;
  }

  int excessLeap(int low, int high) {
    constexpr int kFifth = 7;
    int excess = 0;
    for (int index = std::max(low, 1); index <= high; ++index)
      excess += joinsNext(index - 1)
                    ? std::max(0, std::abs(at(index).pitch - at(index - 1).pitch) - kFifth)
                    : 0;
    return excess;
  }

  std::vector<int> replacements(int index) {
    std::vector<int> pitches;
    const KeyContext& key = around_[static_cast<std::size_t>(index)].key;
    const std::size_t voice = static_cast<std::size_t>(voice_);
    for (int pitch = band_lo_[voice]; pitch <= band_hi_[voice]; ++pitch) {
      if (pitch != at(index).pitch && inKey(pitch, key))
        pitches.push_back(pitch);
    }
    return pitches;
  }

  Search searchAround(int first, int last) {
    Search search;
    search.low = std::max(first - 4, 0);
    search.high = std::min(last + 8, size() - 1);
    search.limit = faultsOf(search.low, search.high);
    return search;
  }

  // Keeps the cheapest moves that lower the targets and raise no class of fault past its limit.
  void judge(const std::vector<Move>& moves, Search& search) {
    std::vector<int> written;
    for (const Move& move : moves) {
      written.push_back(at(move.index).pitch);
      at(move.index).pitch = move.pitch;
    }
    const long reached = search.lead < 0 ? 0 : ticksToTonic(search.lead);
    if (reached >= 0 && reached <= static_cast<long>(kNearTonic)) {
      const FaultCounts counts = faultsOf(search.low, search.high);
      const int targets = search.lead < 0 ? faultsBesideMovedLine(counts) : counts[kUnansweredLead];
      if (targets < search.targets && isWithin(counts, search.limit)) {
        int distance = 0;
        for (std::size_t one = 0; one < moves.size(); ++one)
          distance += std::abs(moves[one].pitch - written[one]);
        const Cost cost{excessLeap(search.low, search.high), distance};
        if (!search.best || cost < search.best->first)
          search.best = std::pair{cost, moves};
      }
    }
    for (std::size_t one = 0; one < moves.size(); ++one)
      at(moves[one].index).pitch = written[one];
  }

  // Tries every spelling of `count` neighbouring tones from `first` on. `standing` is what the
  // tones left and those spelt so far already count by themselves.
  void tryRun(int first, int count, const FaultCounts& standing, std::vector<Move>& moves,
              Search& search) {
    if (static_cast<int>(moves.size()) == count) {
      judge(moves, search);
      return;
    }
    const int index = first + static_cast<int>(moves.size());
    for (const int pitch : replacements(index)) {
      FaultCounts counts = standing;
      addTo(counts, placed(index, pitch).verticals);
      if (!isWithin(counts, search.limit))
        continue;
      moves.push_back({index, pitch});
      tryRun(first, count, counts, moves, search);
      moves.pop_back();
    }
  }

  FaultCounts standingAround(int first, int count, const Search& search) {
    FaultCounts counts{};
    for (int index = search.low; index <= search.high; ++index) {
      if (index < first || index >= first + count)
        addTo(counts, placed(index, at(index).pitch).verticals);
    }
    return counts;
  }

  bool mayMove(int first, int count) {
    if (first < 0 || first + count > size())
      return false;
    return std::all_of(line().begin() + first, line().begin() + first + count,
                       [](const FinishedTone& tone) { return tone.movable; });
  }

  bool take(const Search& search) {
    if (!search.best)
      return false;
    for (const Move& move : search.best->second) {
      at(move.index).pitch = move.pitch;
      at(move.index).figure->pitch = static_cast<std::uint8_t>(move.pitch);
    }
    return true;
  }

  // Spells the tone, or up to three neighbouring tones with it, so that what is wrong at it goes.
  void clearTone(int index) {
    const FaultCounts here = faultsOf(index, index);
    if (faultsBesideMovedLine(here) == 0)
      return;
    Search search = searchAround(index, index);
    search.targets = faultsBesideMovedLine(search.limit);
    // A bass may then strike one tone again, and may close one hidden perfect where that ends two
    // faults.
    const int passes = voice_ + 1 == kVoices ? 3 : 1;
    // Runs of tones to spell: how far before the tone each starts, and its length.
    constexpr std::array<std::pair<int, int>, 9> kRuns = {
        {{0, 1}, {1, 1}, {1, 2}, {0, 2}, {2, 2}, {1, 3}, {0, 3}, {2, 3}, {3, 3}}};
    for (int pass = 0; pass < passes; ++pass) {
      search.limit[kRepeat] += pass == 1 ? 1 : 0;
      search.limit[kHiddenPerfect] += pass == 2 ? 1 : 0;
      // A tritone on a beat may become a seventh only where nothing else serves.
      const int sevenths = search.limit[kSeventhStruckOnBeat];
      for (const int limit : {sevenths, search.limit[kDissonanceOnBeat]}) {
        search.limit[kSeventhStruckOnBeat] = limit;
        for (const auto& [before, count] : kRuns) {
          std::vector<Move> moves;
          const int first = index - before;
          if (mayMove(first, count))
            tryRun(first, count, standingAround(first, count, search), moves, search);
          if (take(search))
            return;
        }
      }
      search.limit[kSeventhStruckOnBeat] = sevenths;
    }
  }

  bool besideStatement(int index) {
    const Tick onset = at(index).start;
    return std::any_of(statements_.begin(), statements_.end(), [&](const VoiceStretch& statement) {
      return onset >= statement.start && onset < statement.end;
    });
  }

  // Sets the tonic on a tone within a half note of the leading tone, moving one other tone with
  // it where it does not serve alone.
  void answerLeadingTone(int lead) {
    if (at(lead).figure == nullptr || !besideStatement(lead) || !waitsForTonic(lead, kAnswered))
      return;
    const int tonic = at(lead).pitch + 1;
    if (tonic > band_hi_[static_cast<std::size_t>(voice_)])
      return;
    std::optional<std::pair<Cost, std::vector<Move>>> best;
    for (const bool with_other : {false, true}) {
      for (int place = lead + 1; place < size() && at(place).start <= at(lead).end + kNearTonic;
           ++place) {
        if (!at(place).movable)
          continue;
        Search search = searchAround(lead, place);
        search.targets = search.limit[kUnansweredLead];
        search.lead = lead;
        search.best = std::move(best);
        if (!with_other)
          judge({{place, tonic}}, search);
        for (int other = lead + 1; with_other && other <= std::min(place + 1, size() - 1);
             ++other) {
          if (other == place || !at(other).movable)
            continue;
          for (const int pitch : replacements(other))
            judge({{place, tonic}, {other, pitch}}, search);
        }
        best = std::move(search.best);
      }
      if (best)
        break;
    }
    Search found;
    found.best = std::move(best);
    if (!take(found))
      return;
    int last = lead;
    for (const Move& move : found.best->second)
      last = std::max(last, move.index);
    // The tone after the moved ones may now be leapt to awkwardly.
    if (last + 1 < size() && at(last + 1).figure != nullptr)
      clearTone(last + 1);
  }

  const HarmonicPlan& plan_;
  const std::vector<VoiceStretch>& statements_;
  const std::array<int, 3>& band_lo_;
  const std::array<int, 3>& band_hi_;
  FinishedLines& lines_;
  int voice_ = 0;
  std::vector<Around> around_;
  std::unordered_map<int, Placed> placed_;
};

}  // namespace

FinishedLines readFinishedLines(HarnessFixture& out, Tick from,
                                const std::function<int(VoiceId, Tick)>& sounding) {
  // The finest stride any voice attacks on (a diminished entry).
  constexpr Tick kAttackGrain = static_cast<Tick>(kTicksPerBeat) / 8;
  Tick piece_end = 0;
  for (const Span& span : out.voice_plan.spans)
    piece_end = std::max(piece_end, span.end_tick);
  FinishedLines lines;
  for (FigurationSection& section : out.material.figuration_sections) {
    for (MaterialNote& note : section.notes) {
      if (note.start_tick >= from)
        lines[section.voice].push_back({note.start_tick, note.start_tick + note.duration,
                                        static_cast<int>(note.pitch), &note});
    }
  }
  const auto by_start = [](const FinishedTone& lhs, const FinishedTone& rhs) {
    return lhs.start < rhs.start;
  };
  for (VoiceId voice = 0; voice < lines.size(); ++voice) {
    std::vector<FinishedTone>& line = lines[voice];
    std::sort(line.begin(), line.end(), by_start);
    std::vector<FinishedTone> rest;
    Tick tick = from;
    const auto read_until = [&](Tick end) {
      for (; tick < end; tick += kAttackGrain) {
        const int pitch = sounding(voice, tick);
        if (pitch < 0)
          continue;
        if (!rest.empty() && rest.back().pitch == pitch && rest.back().end == tick)
          rest.back().end += kAttackGrain;
        else
          rest.push_back({tick, tick + kAttackGrain, pitch});
      }
    };
    for (const FinishedTone& tone : line) {
      read_until(tone.start);
      tick = std::max(tick, tone.end);
    }
    read_until(piece_end);
    line.insert(line.end(), rest.begin(), rest.end());
    std::sort(line.begin(), line.end(), by_start);
  }
  return lines;
}

void settleFigurationExits(const HarnessFixture& out, const std::array<int, 3>& band_lo,
                           const std::array<int, 3>& band_hi, FinishedLines& lines,
                           const std::vector<VoiceStretch>& moved) {
  if (!out.harmony.is_minor)
    return;
  const std::vector<SuspensionPattern>& patterns = out.material.suspension_patterns;
  for (std::vector<FinishedTone>& line : lines) {
    for (FinishedTone& tone : line)
      tone.movable =
          tone.movable &&
          std::none_of(patterns.begin(), patterns.end(), [&](const SuspensionPattern& pattern) {
            return tone.start <= pattern.resolution_tick && tone.end >= pattern.preparation_tick;
          });
  }
  std::vector<VoiceStretch> statements;
  for (const Span& span : out.voice_plan.spans) {
    if (span.intent == VoiceIntent::SubjectCarrier || span.intent == VoiceIntent::AnswerCarrier ||
        span.intent == VoiceIntent::MiddleEntryCarrier)
      statements.push_back({span.start_tick, span.end_tick, span.voice});
  }
  std::vector<VoiceStretch> followers;
  for (const Span& span : out.voice_plan.spans) {
    if (span.intent == VoiceIntent::FigurationCarrier &&
        std::any_of(moved.begin(), moved.end(),
                    [&](const VoiceStretch& line) { return line.end == span.start_tick; }))
      followers.push_back({span.start_tick, span.end_tick, span.voice});
  }
  FigurationSettler settler(out.harmony, statements, band_lo, band_hi, lines);
  if (!moved.empty())
    settler.clearBeside(moved, followers);
  settler.answerLeadingTones();
}

}  // namespace bach::composer
