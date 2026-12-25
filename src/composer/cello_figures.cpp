#include "composer/cello_figures.h"

#include <algorithm>
#include <cstdlib>

#include "core/pitch_utils.h"
#include "core/seed_decision.h"

namespace bach::composer::cello {

namespace {

using rng::seedBlockChoice;
using rng::seedChoice;
using rng::SeedDecision;

// Runs of one kind as long as Bach's: a median of 30% over chance to stay.
constexpr std::uint32_t kKeepKindPercent = 30;
// Drawing at 1.7 times the return share brings the share heard near it: a figure that
// returns over another chord often reads as a new one.
constexpr std::uint32_t kReturnGainTenths = 17;
// Bach answers a bar's first half with itself (half of that at pitch) 25%, with an
// earlier figure 35% and with a new one 40%. Upper bounds of a draw of 200.
constexpr std::uint32_t kAnswerDraws = 200;
constexpr std::uint32_t kAnswerSameBelow = 25;
constexpr std::uint32_t kAnswerMovedBelow = 50;
constexpr std::uint32_t kAnswerEarlierBelow = 120;
// Steps past a fifth, percent of the notes. The register spread later adds its own, up to
// the 20% of Bach's widest prelude.
constexpr int kWideStepPercent = 14;
// Running leaps, percent of the notes, below the tenth that BWV 1010 reaches.
constexpr int kRunningLeapPercent = 9;
constexpr int kNarrowFromSteps = 1;
constexpr int kMostStepsOverCap = 4;

constexpr int kTriesPerRound = 40;
constexpr int kRounds = 3;
// A longer search for the few bars, mostly minor, that every round leaves without a clean one.
constexpr int kRescueTries = 2000;
constexpr int kTriesPerAnchor = 4;

constexpr FigureSlot degree(int step) {
  return {SlotRole::kDegree, static_cast<std::int8_t>(step), 0};
}

constexpr FigureSlot member(int step) {
  return {SlotRole::kMember, static_cast<std::int8_t>(step), 0};
}

/// @brief Whether the step into note `idx` belongs to four notes that swing between two
///        registers: three skips in alternating directions, each side moving a third at most.
bool isAlternating(const std::vector<int>& line, std::size_t idx) {
  constexpr int kSkip = interval::kMinor3rd;
  constexpr int kStill = interval::kMajor3rd;
  for (std::size_t from = idx > 3 ? idx - 3 : 0; from < idx && from + 3 < line.size(); ++from) {
    const int first = line[from + 1] - line[from];
    const int second = line[from + 2] - line[from + 1];
    const int third = line[from + 3] - line[from + 2];
    if (std::min({std::abs(first), std::abs(second), std::abs(third)}) >= kSkip &&
        first * second < 0 && second * third < 0 && std::abs(first + second) <= kStill &&
        std::abs(second + third) <= kStill)
      return true;
  }
  return false;
}

/// @brief Whether the leap into note `idx` is half of a single note's way out and back.
bool isOutAndBack(const std::vector<int>& line, std::size_t idx) {
  const int leap = line[idx] - line[idx - 1];
  const auto returns = [leap](int other) {
    return std::abs(other) >= interval::kPerfect5th && other * leap < 0 &&
           std::abs(other + leap) <= interval::kMajor2nd;
  };
  return (idx + 1 < line.size() && returns(line[idx + 1] - line[idx])) ||
         (idx > 1 && returns(line[idx - 1] - line[idx - 2]));
}

int walkScale(int pitch, int steps, const detail::ChordSpec& chord, detail::Mode mode) {
  for (int left = std::abs(steps); left > 0; --left)
    pitch = detail::melodicScaleStep(pitch, steps > 0 ? 1 : -1, mode, &chord);
  return pitch;
}

int walkChord(int pitch, int steps, detail::PcMask tones) {
  const int direction = steps > 0 ? 1 : -1;
  for (int left = std::abs(steps); left > 0; --left) {
    do {
      pitch += direction;
    } while ((tones & detail::pcBit(pitch)) == 0);
  }
  return pitch;
}

/// @brief Number of tones of a bar both reached and left by a fifth or more.
int doubleLeaps(int previous, const BarPitches& bar) {
  int count = 0;
  int reached = previous >= 0 ? std::abs(bar[0] - previous) : 0;
  for (std::size_t slot = 1; slot < kBarSlots; ++slot) {
    const int left = std::abs(bar[slot] - bar[slot - 1]);
    count += std::min(reached, left) >= interval::kPerfect5th ? 1 : 0;
    reached = left;
  }
  return count;
}

/// @brief Whether `bar` may displace `held` to answer more leading tones: not by dropping the
///        leading tone, nor at the price of more leaps in a row.
bool mayDisplace(const BarPitches& held, const BarPitches& bar, const BarFrame& frame) {
  const auto carries = [&](const BarPitches& pitches) {
    return std::any_of(pitches.begin(), pitches.end(),
                       [&](int pitch) { return pitch % interval::kOctave == frame.leading_pc; });
  };
  return (!carries(held) || carries(bar)) &&
         doubleLeaps(frame.previous, bar) <= doubleLeaps(frame.previous, held);
}

HalfFigure shifted(HalfFigure half, int steps) {
  for (FigureSlot& slot : half) {
    if (slot.role != SlotRole::kHeld)
      slot.step = static_cast<std::int8_t>(slot.step + steps);
  }
  return half;
}

}  // namespace

BarKind readBarKind(const BarPitches& bar) {
  constexpr int kMoves = static_cast<int>(kBarSlots) - 1;
  std::array<bool, kBarSlots> returning{};
  int steps = 0;
  int skips = 0;
  for (std::size_t slot = 0; slot + 1 < kBarSlots; ++slot) {
    const int move = std::abs(bar[slot + 1] - bar[slot]);
    steps += move == 1 || move == 2 ? 1 : 0;
    skips += move > 2 ? 1 : 0;
    // A tone holding three tenths of the bar, left for one note and taken again.
    if (slot + 2 < kBarSlots && move != 0 && bar[slot] == bar[slot + 2] &&
        std::count(bar.begin(), bar.end(), bar[slot]) >= 5)
      returning[slot] = returning[slot + 1] = returning[slot + 2] = true;
  }
  if (std::count(returning.begin(), returning.end(), true) * 100 >= 45 * (kMoves + 1))
    return BarKind::kReturningTone;
  if (steps * 100 >= 60 * kMoves)
    return BarKind::kScale;
  return skips * 100 >= 55 * kMoves ? BarKind::kBrokenChord : BarKind::kMixed;
}

PieceDraw drawPiece(std::uint32_t seed, SubjectCharacter character) {
  const auto shifted_choice = [&](SeedDecision tag, std::size_t count) {
    const auto modulus = static_cast<std::uint32_t>(count);
    return (seedBlockChoice(seed, tag, modulus) + static_cast<std::uint32_t>(character)) % modulus;
  };
  return {shifted_choice(SeedDecision::kLinearKindMix, kKindMixes.size()),
          shifted_choice(SeedDecision::kLinearReturnShare, kReturnPercents.size())};
}

BarPitches realizeBar(const HalfFigure& first, const HalfFigure& second, int anchor,
                      const detail::ChordSpec& chord, detail::Mode mode) {
  const detail::PcMask tones = detail::chordPcMask(chord);
  BarPitches out{};
  for (std::size_t idx = 0; idx < kBarSlots; ++idx) {
    const FigureSlot& slot = idx < kHalfSlots ? first[idx] : second[idx - kHalfSlots];
    switch (slot.role) {
      case SlotRole::kHeld:
        out[idx] = anchor;
        break;
      case SlotRole::kDegree:
        out[idx] = walkScale(anchor, slot.step, chord, mode);
        break;
      case SlotRole::kMember:
        out[idx] = walkChord(anchor, slot.step, tones);
        break;
      case SlotRole::kNeighbour:
        out[idx] = walkScale(walkChord(anchor, slot.step, tones), slot.side, chord, mode);
        break;
    }
  }
  return out;
}

int stepsPastFifth(int previous, const BarPitches& bar) {
  int wide = previous >= 0 && std::abs(bar[0] - previous) > interval::kPerfect5th ? 1 : 0;
  for (std::size_t slot = 1; slot < kBarSlots; ++slot)
    wide += std::abs(bar[slot] - bar[slot - 1]) > interval::kPerfect5th ? 1 : 0;
  return wide;
}

bool atWideStepLimit(int wide_steps, int notes) {
  return (wide_steps - kNarrowFromSteps) * 100 > notes * kWideStepPercent;
}

bool pastWideStepCap(int wide_steps, int notes) {
  return (wide_steps - kMostStepsOverCap) * 100 > notes * kWideStepPercent;
}

LeapCounts countLeaps(const std::vector<int>& line, std::size_t bar) {
  LeapCounts counts;
  const std::size_t last = std::min((bar + 1) * kBarSlots, line.size());
  for (std::size_t idx = std::max<std::size_t>(bar * kBarSlots, 1); idx < last; ++idx) {
    if (std::abs(line[idx] - line[idx - 1]) < interval::kMajor6th)
      continue;
    if (isAlternating(line, idx))
      ++counts.alternating;
    else if (!isOutAndBack(line, idx))
      ++counts.running;
  }
  return counts;
}

bool alternationWithinIdiom(const std::vector<LeapCounts>& bars, std::size_t first,
                            std::size_t last) {
  // One under Bach's densest 160 and 641 notes (BWV 1007: 29 and 37 such leaps), counted over
  // the 11 and 41 bars that hold any stretch of that many notes.
  struct Window {
    std::size_t bars;
    int most;
  };
  for (const Window& window : {Window{11, 28}, Window{41, 36}}) {
    const std::size_t start = first >= window.bars ? first - window.bars + 1 : 0;
    const std::size_t end = std::min(last + window.bars, bars.size());
    int sum = 0;
    for (std::size_t idx = start; idx < end; ++idx) {
      sum += bars[idx].alternating;
      if (idx >= start + window.bars)
        sum -= bars[idx - window.bars].alternating;
      if (sum > window.most)
        return false;
    }
  }
  return true;
}

int openLeadingTones(const std::vector<int>& line, const std::vector<int>& leading_pcs,
                     std::size_t first, std::size_t last) {
  int open = 0;
  for (std::size_t bar = first; bar <= last && bar < leading_pcs.size(); ++bar) {
    const std::size_t end = (bar + 2) * kBarSlots;
    const std::size_t heard = std::min(end, line.size());
    for (std::size_t idx = bar * kBarSlots; idx < std::min((bar + 1) * kBarSlots, heard); ++idx) {
      if (line[idx] % interval::kOctave != leading_pcs[bar])
        continue;
      const auto next = std::find_if(
          line.begin() + static_cast<std::ptrdiff_t>(idx) + 1,
          line.begin() + static_cast<std::ptrdiff_t>(heard), [&](int pitch) {
            return pitch != line[idx] && std::abs(pitch - line[idx]) <= interval::kMajor3rd;
          });
      if (next != line.begin() + static_cast<std::ptrdiff_t>(heard))
        open += *next != line[idx] + 1 ? 1 : 0;
      else
        open += heard == end ? 1 : 0;
    }
  }
  return open;
}

int anchorTowardLine(int anchor, int previous) {
  if (previous < 0 || std::abs(previous - anchor) <= interval::kOctave / 2)
    return anchor;
  const int octave = previous > anchor ? interval::kOctave : -interval::kOctave;
  do {
    anchor += octave;
  } while (std::abs(previous - anchor) > interval::kOctave);
  return anchor;
}

PieceFigures::PieceFigures(std::uint32_t seed, SubjectCharacter character)
    : seed_(seed),
      first_draw_(static_cast<std::uint32_t>(character) << 28),
      next_draw_(first_draw_),
      mix_(kKindMixes[drawPiece(seed, character).mix]),
      return_percent_(kReturnPercents[drawPiece(seed, character).returns]) {}

std::uint32_t PieceFigures::draw(std::uint32_t count) {
  return seedChoice(seed_, SeedDecision::kLinearBarFigure, count, next_draw_++);
}

BarKind PieceFigures::drawKind() const {
  const std::uint32_t place = first_draw_ + 2 * static_cast<std::uint32_t>(leaps_.size());
  if (kind_ && seedChoice(seed_, SeedDecision::kLinearBarKind, 100u, place) < kKeepKindPercent)
    return *kind_;
  std::uint32_t total = 0;
  for (const std::uint8_t bars : mix_.bars)
    total += bars;
  std::uint32_t left = seedChoice(seed_, SeedDecision::kLinearBarKind, total, place + 1);
  std::size_t kind = 0;
  while (left >= mix_.bars[kind])
    left -= mix_.bars[kind++];
  return static_cast<BarKind>(kind);
}

HalfFigure PieceFigures::scaleHalf(bool narrow) {
  // Turns, thirds and breaks bring a run's turns, steps and leaps near those of Bach's runs.
  constexpr std::array<int, 6> kTurnCounts = {0, 1, 1, 2, 2, 3};
  constexpr std::uint32_t kThirdPercent = 60;
  constexpr std::uint32_t kBreakPercent = 11;
  constexpr std::uint32_t kTakenBackPercent = 80;
  int direction = draw(2) != 0 ? 1 : -1;
  std::array<bool, kHalfSlots> turns{};
  for (int left = kTurnCounts[draw(6)]; left > 0; --left)
    turns[1 + draw(6)] = true;
  const std::size_t third_at = chance(kThirdPercent) ? 1 + draw(7) : 0;
  const std::size_t break_at = !narrow && chance(kBreakPercent) ? 1 + draw(7) : 0;
  const bool taken_back = chance(kTakenBackPercent);
  HalfFigure half{};
  half[0] = degree(0);
  int place = 0;
  int move = 0;
  for (std::size_t slot = 1; slot < kHalfSlots; ++slot) {
    if (turns[slot])
      direction = -direction;
    if (slot == break_at)
      move = -direction * (5 + static_cast<int>(draw(3)));
    else if (break_at != 0 && slot == break_at + 1 && taken_back)
      move = -move + static_cast<int>(draw(3)) - 1;
    else
      move = direction * (slot == third_at ? 2 : 1);
    place += move;
    half[slot] = degree(place);
  }
  return half;
}

HalfFigure PieceFigures::returningHalf(bool narrow) {
  // The held tone leaves about an eighth of its places; the tones between lie near it.
  constexpr std::uint32_t kLeftOutPercent = 12;
  constexpr std::uint32_t kSameSidePercent = 45;
  constexpr std::array<int, 6> kDistances = {1, 1, 1, 2, 2, 3};
  constexpr int kFarMembers = 2;
  const std::size_t held_at = draw(2);
  int side = draw(2) != 0 ? 1 : -1;
  const int far = draw(2) != 0 ? kFarMembers : -kFarMembers;
  HalfFigure half{};
  for (std::size_t slot = 0; slot < kHalfSlots; ++slot) {
    if (slot % 2 == held_at && !(slot > 1 && chance(kLeftOutPercent)))
      continue;  // kHeld.
    if (!chance(kSameSidePercent))
      side = -side;
    half[slot] = !narrow && chance(mix_.far_member_percent) ? member(far)
                                                            : degree(side * kDistances[draw(6)]);
  }
  return half;
}

HalfFigure PieceFigures::brokenHalf(bool narrow) {
  // Wide moves and neighbour notes bring its leaps and steps near those of Bach's broken chords.
  constexpr std::uint32_t kWidePercent = 17;
  constexpr std::uint32_t kNeighbourPercent = 60;
  constexpr int kLowestMember = -2;
  constexpr int kHighestMember = 5;
  const auto inside = [](int place) { return place >= kLowestMember && place <= kHighestMember; };
  int direction = draw(3) != 0 ? 1 : -1;
  int place = direction > 0 ? 0 : 2 + static_cast<int>(draw(2));
  std::array<bool, kHalfSlots> turns{};
  for (std::uint32_t left = 2 + draw(2); left > 0; --left)
    turns[1 + draw(6)] = true;
  HalfFigure half{};
  half[0] = member(place);
  bool was_wide = false;
  for (std::size_t slot = 1; slot < kHalfSlots; ++slot) {
    if (turns[slot])
      direction = -direction;
    int size = 1;
    if (!narrow && !was_wide && chance(kWidePercent))
      size = draw(3) == 2 ? 3 : 2;
    if (!inside(place + direction * size))
      direction = -direction;
    if (!inside(place + direction * size))
      size = 1;
    was_wide = size > 1;
    place += direction * size;
    half[slot] = member(place);
  }
  // Up to two members give way to a neighbour of the member that follows.
  std::uint32_t neighbours = chance(kNeighbourPercent) ? 1u : 0u;
  neighbours += chance(kNeighbourPercent) ? 1u : 0u;
  for (std::uint32_t left = neighbours; left > 0; --left) {
    const std::size_t slot = 1 + draw(6);
    if (half[slot + 1].role == SlotRole::kMember) {
      half[slot] = {SlotRole::kNeighbour, half[slot + 1].step,
                    static_cast<std::int8_t>(draw(2) != 0 ? -1 : 1)};
    }
  }
  return half;
}

HalfFigure PieceFigures::mixedHalf(bool narrow) {
  // One wide move, mostly taken back, brings the leaps near those of Bach's mixed bars.
  constexpr std::uint32_t kWideMovePercent = 60;
  constexpr std::uint32_t kTakenBackPercent = 90;
  constexpr std::array<int, 7> kSmallMoves = {1, 1, 1, 1, 2, 2, 3};
  constexpr int kLowest = -7;
  constexpr int kHighest = 8;
  const std::size_t wide_at = !narrow && chance(kWideMovePercent) ? 1 + draw(7) : 0;
  const bool taken_back = chance(kTakenBackPercent);
  HalfFigure half{};
  half[0] = degree(0);
  int place = 0;
  int wide_move = 0;
  for (std::size_t slot = 1; slot < kHalfSlots;) {
    int move = 0;
    if (wide_move != 0 && taken_back) {
      move = -wide_move + static_cast<int>(draw(3)) - 1;
    } else {
      const int size = slot == wide_at ? 4 + static_cast<int>(draw(4)) : kSmallMoves[draw(7)];
      move = draw(2) != 0 ? size : -size;
    }
    if (place + move < kLowest || place + move > kHighest)
      continue;
    wide_move = slot == wide_at ? move : 0;
    place += move;
    half[slot++] = degree(place);
  }
  return half;
}

HalfFigure PieceFigures::makeHalf(BarKind kind, bool narrow) {
  switch (kind) {
    case BarKind::kScale:
      return scaleHalf(narrow);
    case BarKind::kReturningTone:
      return returningHalf(narrow);
    case BarKind::kBrokenChord:
      return brokenHalf(narrow);
    case BarKind::kMixed:
      break;
  }
  return mixedHalf(narrow);
}

HalfFigure PieceFigures::answerTo(const HalfFigure& first, Answer answer, BarKind kind,
                                  bool narrow) {
  if (answer == Answer::kSame)
    return first;
  if (answer == Answer::kMoved) {
    constexpr std::array<int, 4> kShifts = {1, -1, 2, -2};
    return shifted(first, kShifts[draw(4)]);
  }
  if (answer == Answer::kEarlier) {
    // `used` holds no figure twice, so skipping `first` leaves a uniform draw of the others.
    const std::vector<HalfFigure>& used = used_[static_cast<std::size_t>(kind)];
    const auto same = std::find(used.begin(), used.end(), first);
    const std::size_t others = used.size() - (same != used.end() ? 1 : 0);
    if (others > 0) {
      std::size_t pick = draw(static_cast<std::uint32_t>(others));
      if (pick >= static_cast<std::size_t>(same - used.begin()))
        ++pick;
      return used[pick];
    }
  }
  return makeHalf(kind, narrow);
}

void PieceFigures::remember(BarKind kind, const HalfFigure& half) {
  std::vector<HalfFigure>& used = used_[static_cast<std::size_t>(kind)];
  if (std::find(used.begin(), used.end(), half) == used.end())
    used.push_back(half);
}

std::optional<ChosenBar> PieceFigures::choose(const BarFrame& frame, const Judge& judge) {
  // One in nine candidates sits an octave lower, as far as the compass allows.
  constexpr std::uint32_t kLowDraws = 9;
  kind_ = drawKind();
  const BarKind kind = *kind_;
  const std::vector<HalfFigure>& used = used_[static_cast<std::size_t>(kind)];
  const int notes = static_cast<int>(line_.size());
  const bool narrow = atWideStepLimit(wide_steps_, notes);
  bool from_used = !used.empty() && draw(1000) < return_percent_ * kReturnGainTenths && !narrow;
  const std::uint32_t answer_draw = draw(kAnswerDraws);
  Answer answer = answer_draw < kAnswerSameBelow      ? Answer::kSame
                  : answer_draw < kAnswerMovedBelow   ? Answer::kMoved
                  : answer_draw < kAnswerEarlierBelow ? Answer::kEarlier
                                                      : Answer::kNew;
  if (narrow && answer == Answer::kEarlier)
    answer = Answer::kNew;

  std::optional<ChosenBar> fresh;
  std::array<HalfFigure, 2> fresh_halves{};
  int fresh_open = 0;
  std::optional<ChosenBar> stated;
  std::optional<ChosenBar> other_kind;
  std::array<HalfFigure, 2> stated_halves{};
  for (int attempt = 0; attempt < kRounds * kTriesPerRound + kRescueTries; ++attempt) {
    // The second round gives up the drawn answer, the third the returning first half.
    // The rescue gives up the register and, every other time, the kind.
    const bool toward_line = attempt >= kRounds * kTriesPerRound;
    if ((fresh && attempt % kTriesPerRound == 0) || (toward_line && (stated || other_kind)))
      break;
    if (attempt >= kTriesPerRound)
      answer = Answer::kNew;
    if (attempt >= 2 * kTriesPerRound)
      from_used = false;
    const BarKind made =
        toward_line && attempt % 2 != 0 ? static_cast<BarKind>(draw(kBarKindCount)) : kind;
    const HalfFigure first =
        from_used ? used[draw(static_cast<std::uint32_t>(used.size()))] : makeHalf(made, narrow);
    const HalfFigure second = answerTo(first, answer, made, narrow);
    const int drawn =
        frame.anchors[static_cast<std::size_t>(attempt / kTriesPerAnchor) % frame.anchors.size()];
    const int base = toward_line ? anchorTowardLine(drawn, frame.previous) : drawn;
    const int low = base - interval::kOctave;
    const bool may_drop = made == BarKind::kBrokenChord || made == BarKind::kReturningTone;
    const bool dropped = may_drop && draw(kLowDraws) == 0 && low >= frame.lowest_anchor;
    const int hung = dropped ? low : base;
    const ChosenBar bar = {realizeBar(first, second, hung, frame.chord, frame.mode),
                           hung < drawn && hung >= frame.register_low ? hung : drawn};
    const bool reads_as_kind = readBarKind(bar.pitches) == kind;
    if ((!reads_as_kind && other_kind) ||
        pastWideStepCap(wide_steps_ + stepsPastFifth(frame.previous, bar.pitches),
                        notes + static_cast<int>(kBarSlots)) ||
        !keepsLeapCaps(bar.pitches))
      continue;
    const BarVerdict verdict = judge(bar.pitches, bar.anchor);
    if (verdict == BarVerdict::kFresh && reads_as_kind) {
      const int open = leavesOpen(bar.pitches, frame.leading_pc);
      if (!fresh || (open < fresh_open && mayDisplace(fresh->pitches, bar.pitches, frame))) {
        fresh = bar;
        fresh_halves = {first, second};
        fresh_open = open;
      }
      if (fresh_open == 0)
        break;
    }
    if (verdict == BarVerdict::kFresh && !reads_as_kind) {
      other_kind = bar;
    } else if (verdict == BarVerdict::kStated && reads_as_kind && !stated) {
      stated = bar;
      stated_halves = {first, second};
    }
  }
  if (fresh) {
    for (const HalfFigure& half : fresh_halves)
      remember(kind, half);
    return fresh;
  }
  if (!stated)
    return other_kind;
  for (const HalfFigure& half : stated_halves)
    remember(kind, half);
  return stated;
}

void PieceFigures::append(int previous, const BarPitches& bar, int leading_pc) {
  leading_pcs_.push_back(leading_pc);
  wide_steps_ += stepsPastFifth(previous, bar);
  extendLine(bar);
}

void PieceFigures::extendLine(const BarPitches& bar) {
  line_.insert(line_.end(), bar.begin(), bar.end());
  leaps_.emplace_back();
  // The new bar can complete a figure the one before it began.
  for (std::size_t idx = leaps_.size() - std::min<std::size_t>(leaps_.size(), 2);
       idx < leaps_.size(); ++idx)
    leaps_[idx] = countLeaps(line_, idx);
}

int PieceFigures::leavesOpen(const BarPitches& bar, int leading_pc) {
  const std::size_t now = leading_pcs_.size();
  const std::size_t before = now == 0 ? 0 : now - 1;
  const int already = openLeadingTones(line_, leading_pcs_, before, now);
  line_.insert(line_.end(), bar.begin(), bar.end());
  leading_pcs_.push_back(leading_pc);
  const int open = openLeadingTones(line_, leading_pcs_, before, now) - already;
  leading_pcs_.pop_back();
  line_.resize(line_.size() - bar.size());
  return open;
}

bool PieceFigures::keepsLeapCaps(const BarPitches& bar) {
  const std::vector<LeapCounts> leaps = leaps_;
  const std::size_t notes = line_.size();
  extendLine(bar);
  int running = 0;
  for (const LeapCounts& counts : leaps_)
    running += counts.running;
  const bool keeps =
      (running - kMostStepsOverCap) * 100 <= static_cast<int>(line_.size()) * kRunningLeapPercent &&
      alternationWithinIdiom(leaps_, leaps.empty() ? 0 : leaps.size() - 1, leaps.size());
  leaps_ = leaps;
  line_.resize(notes);
  return keeps;
}

}  // namespace bach::composer::cello
