#include "composer/countersubject_line.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <iterator>
#include <optional>
#include <unordered_map>
#include <utility>

#include "composer/figuration.h"
#include "composer/material_pair_guard.h"
#include "composer/rule_helpers.h"
#include "core/seed_decision.h"

namespace bach::composer {
namespace {

enum Fault : std::size_t {
  kAugmentedSecond,
  kDoubledLeadingTone,
  kUnrisenSixth,
  kDissonance,
  kSemitone,
  kFourthOverBass,
  kParallel,
  kHiddenPerfect,
  kRepeat,
  kAwkwardInterval,
  kWideLeap,
  kTwoLeaps,
  kLeapsOneWay,
  kShake,
  kInflectedStep,
  kOffChord,
  kUnprepared,
  kBattutaArrival,  // these two bound the leading tones' exits only.
  kDissonanceStruckOnBeat,
  kFaultCount,
};
using FaultCounts = std::array<int, kFaultCount>;

constexpr VoiceId kVoices = 3;
// How far from a leading tone's end a moved line may strike its tonic.
constexpr Tick kNearTonic = 2 * kTicksPerBeat;

detail::Mode modeOf(const KeyContext& key) {
  return key.is_minor ? detail::Mode::Minor : detail::Mode::Major;
}

int letterOf(int pitch, const KeyContext& key) {
  return detail::diatonicLetter(pitch, key.tonic_pc, modeOf(key));
}

// Read by the letters of the key: E flat over B is a diminished fourth, not a third.
bool isConsonantAsSpelled(int first, int second, const KeyContext& key) {
  const detail::SpelledInterval interval =
      detail::spelledInterval(first, second, key.tonic_pc, modeOf(key));
  if (interval.number == 3 || interval.number == 6)
    return interval.quality == detail::SpelledQuality::Major ||
           interval.quality == detail::SpelledQuality::Minor;
  return (interval.number == 1 || interval.number == 4 || interval.number == 5) &&
         interval.quality == detail::SpelledQuality::Perfect;
}

Tick endOf(const MaterialNote& note) {
  return note.start_tick + note.duration;
}

void addTo(FaultCounts& sum, const FaultCounts& more) {
  std::transform(sum.begin(), sum.end(), more.begin(), sum.begin(), std::plus<int>());
}

bool isWithin(const FaultCounts& counts, const FaultCounts& limit) {
  return std::equal(counts.begin(), counts.end(), limit.begin(), std::less_equal<int>());
}

// The three faults a move is made for; every other one only bounds it.
int targetFaults(const FaultCounts& counts) {
  return counts[kAugmentedSecond] + counts[kDoubledLeadingTone] + counts[kUnrisenSixth];
}

class LineSettler {
 public:
  LineSettler(const CountersubjectSetting& setting, std::vector<MaterialNote>& line)
      : setting_(setting), line_(line) {
    for (const MaterialNote& note : line_) {
      const int pitch = static_cast<int>(note.pitch);
      lowest_ = std::min(lowest_, pitch);
      highest_ = std::max(highest_, pitch);
    }
    constexpr Tick kSeamLookback = kTicksPerBeat / 4;
    if (line_.front().start_tick >= kSeamLookback)
      seam_pitch_ = setting_.registry->soundingPitchInVoice(
          setting_.voice, line_.front().start_tick - kSeamLookback);
    collectLeadingTones();
    collectSurroundings();
  }

  int settle() {
    int moved = 0;
    for (std::size_t index = 0; index + 1 < line_.size(); ++index)
      moved += breakAugmentedSecond(static_cast<int>(index)) ? 1 : 0;
    for (std::size_t index = 0; setting_.move_doublings && index < line_.size(); ++index)
      moved += moveOffStatementFault(static_cast<int>(index));
    if (setting_.exits != nullptr && setting_.harmony != nullptr && setting_.harmony->is_minor) {
      weighs_exits_ = true;
      joins_.clear();
      for (std::size_t index = 0; index < line_.size(); ++index)
        answerLeadingTone(static_cast<int>(index));
    }
    return moved;
  }

 private:
  struct Surroundings {
    KeyContext key;
    detail::PcMask chord_pcs = 0;
    std::vector<std::vector<int>> verticals;  // the other voices at the attack, then at each source
                                              // onset under the tone.
    std::vector<int> sounding;                // every other pitch heard under the tone.
    bool meets_lowered_sixth = false;
    std::vector<ConcurrentMotion> into;
    std::vector<ConcurrentMotion> out_of;
  };
  struct Move {
    int index = 0;
    int pitch = 0;
  };
  struct PairMove {
    Move tone;
    Move neighbour;
  };
  struct ExitLine {
    int distance = 0;  // semitones moved.
    std::vector<Move> moves;
  };

  KeyContext keyAtTick(Tick tick) const {
    if (setting_.harmony != nullptr)
      return rule_helpers::keyAt(*setting_.harmony, tick);
    KeyContext key;
    key.is_minor = setting_.mode == detail::Mode::Minor;
    return key;
  }

  int homeTonic() const { return setting_.harmony != nullptr ? setting_.harmony->tonic_pc : 0; }

  // The statement tones that rise a semitone to the local tonic or the home one.
  void collectLeadingTones() {
    const std::vector<MaterialNote>& source = *setting_.source;
    for (std::size_t index = 0; index + 1 < source.size(); ++index) {
      const MaterialNote& tone = source[index];
      const int target = static_cast<int>(source[index + 1].pitch);
      if (endOf(tone) != source[index + 1].start_tick || target != tone.pitch + 1)
        continue;
      if (target % 12 == keyAtTick(tone.start_tick).tonic_pc || target % 12 == homeTonic())
        leading_tones_.push_back(tone);
    }
  }

  std::vector<int> verticalAt(Tick tick) const {
    std::vector<int> pitches;
    setting_.registry->concurrentThemePitches(tick, setting_.voice, pitches);
    std::sort(pitches.begin(), pitches.end());
    pitches.erase(std::unique(pitches.begin(), pitches.end()), pitches.end());
    return pitches;
  }

  std::vector<int> soundingUnder(const MaterialNote& tone) const {
    constexpr Tick kSlot = kTicksPerBeat / 4;
    std::vector<int> heard;
    std::vector<int> at_slot;
    for (Tick tick = tone.start_tick; tick < endOf(tone); tick += kSlot) {
      setting_.registry->concurrentThemePitches(tick, setting_.voice, at_slot);
      heard.insert(heard.end(), at_slot.begin(), at_slot.end());
    }
    std::sort(heard.begin(), heard.end());
    heard.erase(std::unique(heard.begin(), heard.end()), heard.end());
    return heard;
  }

  // Another voice sounds the lowered sixth at `tick`, or left it less than a beat before.
  bool meetsLoweredSixth(Tick tick, const KeyContext& key) const {
    constexpr Tick kSlot = kTicksPerBeat / 4;
    const auto is_lowered_sixth = [&](int pitch) {
      return pitch >= 0 && (pitch + 12 - key.tonic_pc) % 12 == 8;
    };
    for (VoiceId other = 0; key.is_minor && other < kVoices; ++other) {
      if (other == setting_.voice)
        continue;
      const int held = setting_.registry->soundingPitchInVoice(other, tick);
      if (held < 0)
        continue;
      int before = held;
      for (Tick back = 0; before == held && back < kTicksPerBeat && tick > back; back += kSlot)
        before = setting_.registry->soundingPitchInVoice(other, tick - back - 1);
      if (is_lowered_sixth(held) || is_lowered_sixth(before))
        return true;
    }
    return false;
  }

  void collectSurroundings() {
    surroundings_.resize(line_.size());
    for (std::size_t index = 0; index < line_.size(); ++index) {
      const MaterialNote& tone = line_[index];
      Surroundings& around = surroundings_[index];
      around.key = keyAtTick(tone.start_tick);
      if (setting_.harmony != nullptr)
        around.chord_pcs = rule_helpers::chordPcsAt(*setting_.harmony, tone.start_tick);
      around.verticals.push_back(verticalAt(tone.start_tick));
      for (const MaterialNote& other : *setting_.source) {
        if (other.start_tick > tone.start_tick && other.start_tick < endOf(tone))
          around.verticals.push_back(verticalAt(other.start_tick));
      }
      around.sounding = soundingUnder(tone);
      around.meets_lowered_sixth = meetsLoweredSixth(tone.start_tick, around.key);
      setting_.registry->motionsIntoOnset(tone.start_tick, setting_.voice, kVoices, around.into);
      setting_.registry->motionsIntoOnset(endOf(tone), setting_.voice, kVoices, around.out_of);
    }
  }

  // Index -1 is the tone this voice sounds into the line; outside the line reads as -1.
  int pitchAt(int index) const {
    if (index == -1)
      return seam_pitch_;
    if (index < 0 || index >= static_cast<int>(line_.size()))
      return -1;
    return static_cast<int>(line_[static_cast<std::size_t>(index)].pitch);
  }

  bool joinsNext(int index) const {
    if (index == -1)
      return true;
    if (index < 0 || index + 1 >= static_cast<int>(line_.size()))
      return false;
    const std::size_t position = static_cast<std::size_t>(index);
    return endOf(line_[position]) == line_[position + 1].start_tick;
  }

  int stepFrom(int index) const {
    const int from = pitchAt(index);
    const int onto = pitchAt(index + 1);
    return from < 0 || onto < 0 ? 0 : std::abs(onto - from);
  }

  // Two leaps of a fourth or more in one direction, heard as one span of a seventh or wider.
  bool outlinesOneWay(int index) const {
    if (stepFrom(index) < 5 || stepFrom(index + 1) < 5)
      return false;
    const int middle = pitchAt(index + 1);
    return (middle > pitchAt(index)) == (pitchAt(index + 2) > middle);
  }

  bool doubles(const MaterialNote& tone, const MaterialNote& lead) const {
    return lead.start_tick < endOf(tone) && endOf(lead) > tone.start_tick &&
           tone.pitch % 12 == lead.pitch % 12;
  }

  bool doublesLeadingTone(int index) const {
    const MaterialNote& tone = line_[static_cast<std::size_t>(index)];
    return std::any_of(leading_tones_.begin(), leading_tones_.end(),
                       [&](const MaterialNote& lead) { return doubles(tone, lead); });
  }

  // A raised sixth beside another voice's lowered one is heard as melodic minor only where the
  // line steps up from it.
  bool isUnrisenSixth(int index) const {
    const Surroundings& around = surroundings_[static_cast<std::size_t>(index)];
    const int onto = pitchAt(index + 1);
    if (!around.meets_lowered_sixth || !joinsNext(index) || onto < 0 ||
        (pitchAt(index) + 12 - around.key.tonic_pc) % 12 != 9)
      return false;
    return onto < pitchAt(index) || onto > pitchAt(index) + 2;
  }

  // In major a doubling may stand that is not struck with the leading tone, one to each.
  bool mayStandDoubled(int index) const {
    if (surroundings_[static_cast<std::size_t>(index)].key.is_minor)
      return false;
    const MaterialNote& tone = line_[static_cast<std::size_t>(index)];
    return std::none_of(
        leading_tones_.begin(), leading_tones_.end(), [&](const MaterialNote& lead) {
          if (!doubles(tone, lead))
            return false;
          return tone.start_tick == lead.start_tick ||
                 std::any_of(line_.begin(), line_.end(), [&](const MaterialNote& other) {
                   return &other != &tone && doubles(other, lead);
                 });
        });
  }

  // What the tone at `index` counts by its own pitch, whatever its neighbours.
  void countOwnFaults(int index, FaultCounts& counts) const {
    const Surroundings& around = surroundings_[static_cast<std::size_t>(index)];
    const int pitch = pitchAt(index);
    for (const std::vector<int>& vertical : around.verticals) {
      for (const int other : vertical) {
        const int interval = std::abs(pitch - other) % 12;
        counts[kDissonance] += isConsonantIc(interval) ? 0 : 1;
        counts[kSemitone] += interval == 1 || interval == 11 ? 1 : 0;
      }
    }
    const Tick onset = line_[static_cast<std::size_t>(index)].start_tick;
    if (weighs_exits_ && onset % kTicksPerBeat == 0) {
      for (const int other : around.verticals.front())
        counts[kDissonanceStruckOnBeat] += isConsonantIc(std::abs(pitch - other) % 12) ? 0 : 1;
    }
    const int source = soundingMaterialPitch(*setting_.source, onset);
    if (setting_.source_is_lowest && source >= 0 && std::abs(pitch - source) % 12 == 5)
      ++counts[kFourthOverBass];
    counts[kDoubledLeadingTone] += doublesLeadingTone(index) ? 1 : 0;
  }

  void countVerticals(int index, FaultCounts& counts) const {
    countOwnFaults(index, counts);
    for (int near = std::max(index - 1, 0); near <= index; ++near)
      counts[kUnrisenSixth] += isUnrisenSixth(near) ? 1 : 0;
  }

  // The step into the tone at `index` (`side` 0) or out of it (1), read once for its two pitches.
  void countJoin(int index, int side, FaultCounts& counts) {
    const int from = pitchAt(index - 1 + side);
    const int onto = pitchAt(index + side);
    if (from < 0 || onto < 0 || !joinsNext(index - 1 + side))
      return;
    const auto [entry, is_new] = joins_.try_emplace(((index * 2 + side) * 128 + from) * 128 + onto);
    if (is_new) {
      const Surroundings& around = surroundings_[static_cast<std::size_t>(index)];
      countStep(from, onto, side == 0 ? around.into : around.out_of, around.key, entry->second);
    }
    addTo(counts, entry->second);
  }

  void countStep(int from, int onto, const std::vector<ConcurrentMotion>& motions,
                 const KeyContext& key, FaultCounts& counts) const {
    for (const ConcurrentMotion& motion : motions) {
      switch (classifyPairFault(from, onto, motion.prev, motion.curr)) {
        case PairFault::kStrict:
          ++counts[kParallel];
          break;
        case PairFault::kHidden:
          ++counts[kHiddenPerfect];
          break;
        case PairFault::kBattuta:
          counts[kBattutaArrival] += weighs_exits_ ? 1 : 0;
          break;
        case PairFault::kAntiParallel:
        case PairFault::kNone:
          break;
      }
    }
    const int size = std::abs(onto - from);
    if (detail::isAugmentedSecond(from, onto, key.tonic_pc, modeOf(key)))
      ++counts[kAugmentedSecond];
    if (size == 0)
      ++counts[kRepeat];
    if (isAwkwardLeap(from, onto))
      ++counts[kAwkwardInterval];
    if (size >= 9)
      ++counts[kWideLeap];
    if (size == 1 && letterOf(from, key) == letterOf(onto, key))
      ++counts[kInflectedStep];
  }

  void countShapes(int index, FaultCounts& counts) const {
    for (int from = index - 2; from <= index; ++from) {
      if (stepFrom(from) >= 7 && stepFrom(from + 1) >= 7)
        ++counts[kTwoLeaps];
      if (outlinesOneWay(from))
        ++counts[kLeapsOneWay];
    }
    for (int from = index - 3; from <= index; ++from) {
      const std::array<int, 4> tones{pitchAt(from), pitchAt(from + 1), pitchAt(from + 2),
                                     pitchAt(from + 3)};
      if (*std::min_element(tones.begin(), tones.end()) >= 0 && tones[0] == tones[2] &&
          tones[1] == tones[3] && tones[0] != tones[1])
        ++counts[kShake];
    }
    // A tone off the chord is heard as one on a beat, or beside anything but a step.
    const int last = static_cast<int>(line_.size()) - 1;
    for (int near = std::max(index - 1, 0); near <= std::min(index + 1, last); ++near) {
      const std::size_t position = static_cast<std::size_t>(near);
      const detail::PcMask chord_pcs = surroundings_[position].chord_pcs;
      if (chord_pcs == 0 || (chord_pcs & detail::pcBit(pitchAt(near))) != 0)
        continue;
      if (line_[position].start_tick % kTicksPerBeat == 0 || stepFrom(near - 1) > 2 ||
          stepFrom(near) > 2)
        ++counts[kOffChord];
      if ((stepFrom(near - 1) > 2 || stepFrom(near) > 2) && !isConsonantThroughout(near))
        ++counts[kUnprepared];
    }
  }

  FaultCounts faultsAround(int index) {
    FaultCounts counts{};
    countVerticals(index, counts);
    countJoin(index, 0, counts);
    countJoin(index, 1, counts);
    countShapes(index, counts);
    return counts;
  }

  bool belongsToKey(int pitch, int index) const {
    const Surroundings& around = surroundings_[static_cast<std::size_t>(index)];
    const detail::Mode mode = modeOf(around.key);
    return detail::inSpelledScale(pitch, around.key.tonic_pc, mode, 0) ||
           detail::inSpelledScale(pitch, around.key.tonic_pc, mode, around.chord_pcs);
  }

  bool isConsonantThroughout(int index) const {
    const Surroundings& around = surroundings_[static_cast<std::size_t>(index)];
    return std::all_of(around.sounding.begin(), around.sounding.end(), [&](int other) {
      return isConsonantAsSpelled(pitchAt(index), other, around.key);
    });
  }

  // At a bar head whose bass is still to come, some tone of the bar's chord has to stay open to
  // it: consonant with every voice above, and a fifth or octave only under a tone that does not
  // move. The bass is written after this line and takes a dissonant chord tone where none is open.
  bool leavesBassChordTone(int index) const {
    const MaterialNote& tone = line_[static_cast<std::size_t>(index)];
    const Surroundings& around = surroundings_[static_cast<std::size_t>(index)];
    if (tone.start_tick % kTicksPerBar != 0 || around.chord_pcs == 0 || setting_.source_is_lowest)
      return true;
    std::vector<ConcurrentMotion> above{{setting_.voice, pitchAt(index - 1), pitchAt(index)}};
    std::copy_if(around.into.begin(), around.into.end(), std::back_inserter(above),
                 [](const ConcurrentMotion& motion) { return motion.curr >= 0; });
    const auto open_under = [&](int bass_pc, const ConcurrentMotion& upper) {
      const int interval = (upper.curr - bass_pc) % 12;
      const bool perfect = interval == 0 || interval == 7;
      const bool moves = upper.prev >= 0 && upper.prev != upper.curr;
      return isConsonantIc(interval) && interval != 5 && !(perfect && moves);
    };
    for (int bass_pc = 0; bass_pc < 12; ++bass_pc) {
      if ((around.chord_pcs & detail::pcBit(bass_pc)) != 0 &&
          std::all_of(above.begin(), above.end(),
                      [&](const ConcurrentMotion& upper) { return open_under(bass_pc, upper); }))
        return true;
    }
    return false;
  }

  // `spared` is the one fault the move may add; kFaultCount spares none.
  bool take(const Move& move, std::size_t spared, bool for_bass) {
    if (move.pitch < lowest_ || move.pitch > highest_)
      return false;
    MaterialNote& tone = line_[static_cast<std::size_t>(move.index)];
    const FaultCounts before = faultsAround(move.index);
    const std::uint8_t written = tone.pitch;
    tone.pitch = static_cast<std::uint8_t>(move.pitch);
    const FaultCounts after = faultsAround(move.index);
    bool accepted = targetFaults(after) < targetFaults(before);
    for (std::size_t fault = 0; fault < kFaultCount; ++fault)
      accepted = accepted && (after[fault] <= before[fault] || fault == spared);
    accepted = accepted && (!for_bass || leavesBassChordTone(move.index));
    if (!accepted)
      tone.pitch = written;
    return accepted;
  }

  // `for_bass` refuses the moves that leave a bass still to come no chord tone.
  bool takeFirst(const std::vector<Move>& moves, bool for_bass) {
    for (const std::size_t spared : {std::size_t{kFaultCount}, std::size_t{kOffChord}}) {
      for (const Move& move : moves) {
        if (take(move, spared, for_bass))
          return true;
      }
    }
    return false;
  }

  bool breakAugmentedSecond(int index) {
    const int from = pitchAt(index);
    const int onto = pitchAt(index + 1);
    const KeyContext& key = surroundings_[static_cast<std::size_t>(index)].key;
    if (!joinsNext(index) || !detail::isAugmentedSecond(from, onto, key.tonic_pc, modeOf(key)))
      return false;
    const int lower = onto > from ? index : index + 1;
    const int upper = onto > from ? index + 1 : index;
    std::vector<Move> moves{{lower, pitchAt(lower) + 1}, {upper, pitchAt(upper) - 1}};
    for (int distance = 1; distance <= highest_ - lowest_; ++distance) {
      for (const int near : {lower, upper})
        offerBothWays(near, distance, moves);
    }
    return takeFirst(moves, /*for_bass=*/false);
  }

  // Moves the tone where one move serves, else the tone and one of its neighbours together, else
  // the tone back to the one before its neighbour, though that makes two leaps of a fifth.
  int moveOffStatementFault(int index) {
    if (mayStandDoubled(index) || (!doublesLeadingTone(index) && !isUnrisenSixth(index)))
      return 0;
    std::vector<Move> moves;
    for (int distance = 1; distance <= highest_ - lowest_; ++distance)
      offerBothWays(index, distance, moves);
    if (takeFirst(moves, /*for_bass=*/true))
      return 1;
    if (const int moved = movePair(index); moved != 0)
      return moved;
    const Move back{index, pitchAt(index - 2)};
    return belongsToKey(back.pitch, index) && take(back, kTwoLeaps, /*for_bass=*/true) ? 1 : 0;
  }

  void setPitch(const Move& move) {
    line_[static_cast<std::size_t>(move.index)].pitch = static_cast<std::uint8_t>(move.pitch);
  }

  // The faults of every tone a change at `index` or `neighbour` can reach.
  FaultCounts faultsAroundPair(int index, int neighbour) {
    FaultCounts sum{};
    const int last = static_cast<int>(line_.size()) - 1;
    for (int near = std::max(std::min(index, neighbour) - 1, 0);
         near <= std::min(std::max(index, neighbour) + 1, last); ++near) {
      const FaultCounts counts = faultsAround(near);
      for (std::size_t fault = 0; fault < kFaultCount; ++fault)
        sum[fault] += counts[fault];
    }
    return sum;
  }

  // Semitones leapt past a fifth by the pair and the tones it joins.
  int excessLeap(int index, int neighbour) const {
    constexpr int kFifth = 7;
    int excess = 0;
    for (int from = std::min(index, neighbour) - 1; from <= std::max(index, neighbour); ++from)
      excess += std::max(0, stepFrom(from) - kFifth);
    return excess;
  }

  std::vector<Move> movesInRange(int index) const {
    std::vector<Move> moves;
    for (int pitch = lowest_; pitch <= highest_; ++pitch) {
      if (pitch != pitchAt(index) && belongsToKey(pitch, index))
        moves.push_back({index, pitch});
    }
    return moves;
  }

  // Ticks from the end of the leading tone at `index` to the tonic above it, or -1 where the line
  // takes the plain seventh first.
  long ticksToTonic(int index) const {
    const int lead = pitchAt(index);
    const Tick left = endOf(line_[static_cast<std::size_t>(index)]);
    for (std::size_t next = static_cast<std::size_t>(index) + 1; next < line_.size(); ++next) {
      const MaterialNote& tone = line_[next];
      if (tone.pitch % 12 == (lead + 11) % 12)
        return -1;
      if (tone.pitch == lead + 1)
        return static_cast<long>(tone.start_tick - left);
    }
    return -1;
  }

  // A leading tone struck last of its group whose tonic does not come within `within`.
  bool waitsForTonic(int index, Tick within) const {
    const MaterialNote& lead = line_[static_cast<std::size_t>(index)];
    if (!rule_helpers::isContextualLeadingTone(lead.pitch, *setting_.harmony, lead.start_tick))
      return false;
    for (std::size_t next = static_cast<std::size_t>(index) + 1; next < line_.size(); ++next) {
      if (line_[next].pitch == lead.pitch)
        return false;
      if (line_[next].pitch == lead.pitch + 1 || line_[next].pitch % 12 == (lead.pitch + 11) % 12)
        break;
    }
    const long reached = ticksToTonic(index);
    return reached < 0 || reached > static_cast<long>(within);
  }

  int countWaiting() const {
    int waiting = 0;
    for (int index = 0; index < static_cast<int>(line_.size()); ++index)
      waiting += waitsForTonic(index, kNearTonic) ? 1 : 0;
    return waiting;
  }

  FaultCounts ownFaults(int index, int pitch) {
    const Move written{index, pitchAt(index)};
    setPitch({index, pitch});
    FaultCounts counts{};
    countOwnFaults(index, counts);
    setPitch(written);
    return counts;
  }

  // The tones about a leading tone and its tonic, and the pitches each may take, none where it
  // stands. `limit` bounds what they may count.
  struct Stretch {
    int low = 0;
    int high = 0;
    FaultCounts limit{};
    std::vector<std::vector<std::pair<Move, FaultCounts>>> moves;
  };

  // Offers every line with `others` tones from `near` on moved. `standing` is what the tones before
  // it count by themselves and by the steps between them.
  template <typename Offer>
  void combineMoves(const Stretch& stretch, int near, int others, const FaultCounts& standing,
                    std::vector<Move>& moves, const Offer& offer) {
    if (near > stretch.high) {
      if (others == 0)
        offer(moves);
      return;
    }
    const auto go_on = [&](const FaultCounts& own, int left) {
      FaultCounts counts = standing;
      addTo(counts, own);
      countJoin(near, 0, counts);
      if (near > stretch.low)
        countJoin(near - 1, 1, counts);
      if (isWithin(counts, stretch.limit))
        combineMoves(stretch, near + 1, left, counts, moves, offer);
    };
    const int written = pitchAt(near);
    if (others > 0) {
      for (const auto& [move, own] : stretch.moves[static_cast<std::size_t>(near - stretch.low)]) {
        setPitch(move);
        moves.push_back(move);
        go_on(own, others - 1);
        moves.pop_back();
      }
      setPitch({near, written});
    }
    go_on(ownFaults(near, written), others);
  }

  // Every way to strike the tonic of the leading tone at `index` on one of `places` with `others`
  // more tones moved, no class of fault rising but `spared`.
  std::vector<ExitLine> linesToTonic(int index, const std::vector<int>& places, int others,
                                     std::size_t spared) {
    std::vector<ExitLine> found;
    const int last = static_cast<int>(line_.size()) - 1;
    const int waiting = countWaiting();
    for (const int place : places) {
      const int low = std::max(index - 1, 0);
      const int high = std::min(place + 1, last);
      const FaultCounts before = faultsAroundPair(low, high);
      Stretch stretch{low, high, before, {}};
      std::vector<int> written;
      for (int near = low; near <= high; ++near) {
        written.push_back(pitchAt(near));
        stretch.moves.emplace_back();
        if (near == index || near == place)
          continue;
        for (const Move& move : movesInRange(near))
          stretch.moves.back().push_back({move, ownFaults(near, move.pitch)});
      }
      const auto offer = [&](const std::vector<Move>& moves) {
        const long reached = ticksToTonic(index);
        if (reached < 0 || reached > static_cast<long>(kNearTonic))
          return;
        FaultCounts after = faultsAroundPair(low, high);
        if (spared < kFaultCount)
          after[spared] = std::min(after[spared], before[spared]);
        if (!isWithin(after, before) ||
            !std::all_of(moves.begin(), moves.end(),
                         [&](const Move& move) { return leavesBassChordTone(move.index); }) ||
            countWaiting() >= waiting)
          return;
        int distance = 0;
        for (const Move& move : moves)
          distance += std::abs(move.pitch - written[static_cast<std::size_t>(move.index - low)]);
        found.push_back({distance, moves});
      };
      std::vector<Move> moves = {{place, pitchAt(index) + 1}};
      setPitch(moves.front());
      combineMoves(stretch, low, others, FaultCounts{}, moves, offer);
      setPitch({place, written[static_cast<std::size_t>(place - low)]});
    }
    return found;
  }

  // The line that moves least, with as few tones moved as will do. Where none serves and two
  // neighbouring leaps would, one more tone may move, and the piece draws among all that serve.
  std::vector<Move> chooseExit(int index, const std::vector<int>& places) {
    constexpr int kOtherTones = 2;
    const auto by_distance = [](const ExitLine& lhs, const ExitLine& rhs) {
      return lhs.distance < rhs.distance;
    };
    for (int others = 0; others <= kOtherTones; ++others) {
      const std::vector<ExitLine> lines = linesToTonic(index, places, others, kFaultCount);
      if (!lines.empty())
        return std::min_element(lines.begin(), lines.end(), by_distance)->moves;
    }
    std::vector<ExitLine> lines;
    for (int others = 0; others <= kOtherTones + 1; ++others) {
      if (others > kOtherTones && lines.empty())
        return {};
      for (ExitLine& line : linesToTonic(index, places, others, kTwoLeaps))
        lines.push_back(std::move(line));
    }
    const std::uint32_t drawn =
        rng::seedChoice(setting_.exits->seed, rng::SeedDecision::kLeadingToneExit,
                        static_cast<std::uint32_t>(lines.size()));
    return lines[drawn].moves;
  }

  void answerLeadingTone(int index) {
    // A tonic that comes within a whole note answers the leading tone.
    constexpr Tick kAnswered = 4 * kTicksPerBeat;
    if (!waitsForTonic(index, kAnswered) || pitchAt(index) + 1 > highest_)
      return;
    const Tick left = endOf(line_[static_cast<std::size_t>(index)]);
    std::vector<int> places;
    for (int next = index + 1;
         next < static_cast<int>(line_.size()) && joinsNext(next - 1) &&
         line_[static_cast<std::size_t>(next)].start_tick <= left + kNearTonic;
         ++next)
      places.push_back(next);
    const std::vector<Move> moves = chooseExit(index, places);
    if (moves.empty())
      return;
    for (const Move& move : moves)
      setPitch(move);
    setting_.exits->moved.push_back(
        {line_.front().start_tick, endOf(line_.back()), setting_.voice});
  }

  // Least leaping past a fifth, then least movement, the tone after before the tone before; no
  // class of fault may rise.
  int movePair(int index) {
    const int last = static_cast<int>(line_.size()) - 1;
    std::optional<std::pair<std::pair<int, int>, PairMove>> best;
    for (const int neighbour : {index + 1, index - 1}) {
      if (neighbour < 0 || neighbour > last || !joinsNext(std::min(index, neighbour)))
        continue;
      const Move written{index, pitchAt(index)};
      const Move written_neighbour{neighbour, pitchAt(neighbour)};
      const FaultCounts before = faultsAroundPair(index, neighbour);
      const std::vector<Move> neighbour_moves = movesInRange(neighbour);
      for (const Move& tone : movesInRange(index)) {
        for (const Move& beside : neighbour_moves) {
          setPitch(tone);
          setPitch(beside);
          const FaultCounts after = faultsAroundPair(index, neighbour);
          if (targetFaults(after) < targetFaults(before) && isWithin(after, before) &&
              leavesBassChordTone(index) && leavesBassChordTone(neighbour)) {
            const std::pair<int, int> cost{excessLeap(index, neighbour),
                                           std::abs(tone.pitch - written.pitch) +
                                               std::abs(beside.pitch - written_neighbour.pitch)};
            if (!best || cost < best->first)
              best = std::pair{cost, PairMove{tone, beside}};
          }
        }
      }
      setPitch(written);
      setPitch(written_neighbour);
    }
    if (!best)
      return 0;
    setPitch(best->second.tone);
    setPitch(best->second.neighbour);
    return 2;
  }

  void offerBothWays(int index, int distance, std::vector<Move>& moves) const {
    for (const int pitch : {pitchAt(index) + distance, pitchAt(index) - distance}) {
      if (pitch >= 0 && pitch <= 127 && belongsToKey(pitch, index))
        moves.push_back({index, pitch});
    }
  }

  const CountersubjectSetting& setting_;
  std::vector<MaterialNote>& line_;
  std::vector<MaterialNote> leading_tones_;
  std::vector<Surroundings> surroundings_;
  int lowest_ = 127;
  int highest_ = 0;
  int seam_pitch_ = -1;
  bool weighs_exits_ = false;
  std::unordered_map<int, FaultCounts> joins_;
};

}  // namespace

int settleCountersubjectLine(const CountersubjectSetting& setting,
                             std::vector<MaterialNote>& line) {
  if (line.empty() || setting.source == nullptr || setting.registry == nullptr)
    return 0;
  return LineSettler(setting, line).settle();
}

}  // namespace bach::composer
