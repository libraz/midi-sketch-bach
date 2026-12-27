#include "composer/countersubject_line.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <iterator>
#include <optional>
#include <utility>

#include "composer/figuration.h"
#include "composer/material_pair_guard.h"
#include "composer/rule_helpers.h"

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
  kFaultCount,
};
using FaultCounts = std::array<int, kFaultCount>;

constexpr VoiceId kVoices = 3;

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

  void countVerticals(int index, FaultCounts& counts) const {
    const Surroundings& around = surroundings_[static_cast<std::size_t>(index)];
    const int pitch = pitchAt(index);
    for (const std::vector<int>& vertical : around.verticals) {
      for (const int other : vertical) {
        const int interval = std::abs(pitch - other) % 12;
        counts[kDissonance] += isConsonantIc(interval) ? 0 : 1;
        counts[kSemitone] += interval == 1 || interval == 11 ? 1 : 0;
      }
    }
    const int source =
        soundingMaterialPitch(*setting_.source, line_[static_cast<std::size_t>(index)].start_tick);
    if (setting_.source_is_lowest && source >= 0 && std::abs(pitch - source) % 12 == 5)
      ++counts[kFourthOverBass];
    counts[kDoubledLeadingTone] += doublesLeadingTone(index) ? 1 : 0;
    for (int near = std::max(index - 1, 0); near <= index; ++near)
      counts[kUnrisenSixth] += isUnrisenSixth(near) ? 1 : 0;
  }

  void countJoin(int from_index, const std::vector<ConcurrentMotion>& motions,
                 const KeyContext& key, FaultCounts& counts) const {
    const int from = pitchAt(from_index);
    const int onto = pitchAt(from_index + 1);
    if (from < 0 || onto < 0 || !joinsNext(from_index))
      return;
    for (const ConcurrentMotion& motion : motions) {
      switch (classifyPairFault(from, onto, motion.prev, motion.curr)) {
        case PairFault::kStrict:
          ++counts[kParallel];
          break;
        case PairFault::kHidden:
          ++counts[kHiddenPerfect];
          break;
        case PairFault::kAntiParallel:
        case PairFault::kBattuta:
        case PairFault::kNone:
          break;
      }
    }
    const int size = std::abs(onto - from);
    if (detail::isAugmentedSecond(from, onto, key.tonic_pc, modeOf(key)))
      ++counts[kAugmentedSecond];
    if (size == 0)
      ++counts[kRepeat];
    if (size == 6 || size == 10 || size == 11 || size > 12)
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

  FaultCounts faultsAround(int index) const {
    FaultCounts counts{};
    const Surroundings& around = surroundings_[static_cast<std::size_t>(index)];
    countVerticals(index, counts);
    countJoin(index - 1, around.into, around.key, counts);
    countJoin(index, around.out_of, around.key, counts);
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
  FaultCounts faultsAroundPair(int index, int neighbour) const {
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
          if (targetFaults(after) < targetFaults(before) &&
              std::equal(after.begin(), after.end(), before.begin(), std::less_equal<int>()) &&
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
};

}  // namespace

int settleCountersubjectLine(const CountersubjectSetting& setting,
                             std::vector<MaterialNote>& line) {
  if (line.empty() || setting.source == nullptr || setting.registry == nullptr)
    return 0;
  return LineSettler(setting, line).settle();
}

}  // namespace bach::composer
