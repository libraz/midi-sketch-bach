// Bar figures of the solo cello prelude, made per piece: half-bar figures of four kinds,
// drawn from the piece's own mix and returned to at the piece's own share.
//
// Deterministic: a piece's figures follow from (seed, character) and the bars asked for so
// far. The form builder supplies the anchors and judges each candidate against the line.

#ifndef BACH_COMPOSER_CELLO_FIGURES_H
#define BACH_COMPOSER_CELLO_FIGURES_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

#include "composer/figuration.h"
#include "core/basic_types.h"

namespace bach::composer::cello {

inline constexpr std::size_t kHalfSlots = 8;
inline constexpr std::size_t kBarSlots = 2 * kHalfSlots;

/// @brief Sixteen sixteenth-note pitches.
using BarPitches = std::array<int, kBarSlots>;

enum class BarKind : std::uint8_t { kScale, kReturningTone, kBrokenChord, kMixed };
inline constexpr std::size_t kBarKindCount = 4;

/// @brief Read which kind of figure a sixteenth bar sounds: a tone returned to under a
///        moving one, a run, a broken chord, or a mixture. First match in that order.
BarKind readBarKind(const BarPitches& bar);

/// @brief Proportions one piece takes its bar kinds in.
struct KindMix {
  std::array<std::uint8_t, kBarKindCount> bars;  ///< Weights in BarKind order.
  std::uint8_t far_member_percent;               ///< Wide tones beside a returning one.
};

/// Bars of each kind in the preludes of BWV 1007 to 1012, with the share of wide members
/// that brings a returning-tone bar's double leaps near Bach's in rows of that sort.
inline constexpr std::array<KindMix, 6> kKindMixes = {{
    {{8, 23, 1, 10}, 48},
    {{18, 5, 19, 15}, 26},
    {{22, 46, 5, 10}, 48},
    {{9, 13, 66, 2}, 20},
    {{14, 4, 2, 6}, 30},
    {{15, 18, 43, 28}, 24},
}};

/// First halves of a bar already heard earlier in the piece, percent, in five Bach preludes.
inline constexpr std::array<std::uint8_t, 5> kReturnPercents = {10, 28, 43, 47, 59};

/// @brief What a piece draws once: indices into kKindMixes and kReturnPercents.
struct PieceDraw {
  std::size_t mix = 0;
  std::size_t returns = 0;
};

/// @brief Draw a piece's mix and return share, each without repetition over a block of
///        seeds and shifted by the character, so no two characters share either at a seed.
PieceDraw drawPiece(std::uint32_t seed, SubjectCharacter character);

/// Role of one slot of a half-bar figure, read against the bar's anchor.
enum class SlotRole : std::uint8_t {
  kHeld,       ///< The anchor itself, unmoved when the figure is shifted.
  kDegree,     ///< `step` scale degrees from the anchor.
  kMember,     ///< `step` chord members from the anchor.
  kNeighbour,  ///< The scale step `side` beside the chord member at `step`.
};

struct FigureSlot {
  SlotRole role = SlotRole::kHeld;
  std::int8_t step = 0;
  std::int8_t side = 0;

  bool operator==(const FigureSlot& other) const {
    return role == other.role && step == other.step && side == other.side;
  }
};

using HalfFigure = std::array<FigureSlot, kHalfSlots>;

/// @brief Sound two half figures from an anchor over a bar's chord.
BarPitches realizeBar(const HalfFigure& first, const HalfFigure& second, int anchor,
                      const detail::ChordSpec& chord, detail::Mode mode);

/// @brief Number of steps wider than a fifth from `previous` (-1: none) through the bar.
int stepsPastFifth(int previous, const BarPitches& bar);

/// @brief Whether a line has reached the share of steps past a fifth from which its next
///        figures take no wide move.
bool atWideStepLimit(int wide_steps, int notes);

/// @brief Whether a line holds more steps past a fifth than any choice may bring it to.
bool pastWideStepCap(int wide_steps, int notes);

/// Leaps (a major sixth or wider) of one bar, by the figure they stand in.
struct LeapCounts {
  int alternating = 0;  ///< Inside a swing of at least three skips between two near-still tones.
  int running = 0;      ///< Neither that nor a single note out and back.
};

/// @brief Count the leaps landing in bar `bar` of a line of sixteenths.
LeapCounts countLeaps(const std::vector<int>& line, std::size_t bar);

/// @brief Whether every stretch of bars that meets bars `first` to `last` alternates less
///        than Bach's densest.
bool alternationWithinIdiom(const std::vector<LeapCounts>& bars, std::size_t first,
                            std::size_t last);

/// @brief Count the leading tones of bars `first` to `last` that their own strand leaves open.
///
/// The strand's next tone is the first within a major third, repeats skipped, before the bar
/// after next. A leading tone is open when that is not the tonic a semitone above, or when
/// there is none; one the line has not yet gone far enough to answer is not counted.
/// @param line Sixteenths, sixteen to the bar.
/// @param leading_pcs By bar, the pitch class the harmony makes a leading tone, or -1.
int openLeadingTones(const std::vector<int>& line, const std::vector<int>& leading_pcs,
                     std::size_t first, std::size_t last);

/// How a candidate bar stands against the line composed so far.
enum class BarVerdict : std::uint8_t { kRefused, kStated, kFresh };

/// @brief Where a bar is hung.
struct BarFrame {
  std::array<int, 3> anchors;  ///< Chord tones to open on, in order of preference.
  detail::ChordSpec chord;
  detail::Mode mode;
  int lowest_anchor;  ///< An anchor dropped an octave stays at or above this.
  int register_low;   ///< Lowest anchor the next bar may voice-lead from.
  int previous;       ///< Last pitch of the bar before, or -1.
  int leading_pc;     ///< Pitch class the bar's harmony makes a leading tone, or -1.
};

/// @brief `anchor` moved by the octaves that bring it within a written leap of the line's last
///        pitch (-1: none); unmoved when it already lies within a tritone.
int anchorTowardLine(int anchor, int previous);

struct ChosenBar {
  BarPitches pitches{};
  int anchor = 0;  ///< Where the next bar voice-leads from.
};

/// @brief The figures of one piece: its draws and the half figures it has used.
class PieceFigures {
 public:
  /// Judges a bar's pitches, given the anchor the next bar would voice-lead from.
  using Judge = std::function<BarVerdict(const BarPitches&, int anchor)>;

  PieceFigures(std::uint32_t seed, SubjectCharacter character);

  /// @brief Choose the next bar.
  ///
  /// Returns a candidate that reads as the drawn kind, keeps the caps on wide steps and on
  /// leaps and is judged fresh; else one judged stated; else a fresh one of another kind.
  /// Of the fresh ones of a round, the first gives way to one that leaves fewer leading tones
  /// open, unless that one drops the leading tone or brings more leaps in a row. Anchors move
  /// toward the line, and other kinds are drawn, only once every candidate on the frame's own has
  /// failed.
  /// @return The bar, or nullopt when every candidate was refused or passed a cap.
  std::optional<ChosenBar> choose(const BarFrame& frame, const Judge& judge);

  /// @brief Record the bar the line took, whether chosen here or not.
  void append(int previous, const BarPitches& bar, int leading_pc);

 private:
  enum class Answer : std::uint8_t { kSame, kMoved, kEarlier, kNew };

  /// Next number of the piece's stream, below `count`. At most one draw() or chance() per
  /// expression, unless the language orders the operands: every compiler must read one order.
  std::uint32_t draw(std::uint32_t count);
  bool chance(std::uint32_t percent) { return draw(100) < percent; }
  /// The next bar's kind, by its place in the piece: how many figures earlier bars tried does
  /// not move it.
  BarKind drawKind() const;
  HalfFigure makeHalf(BarKind kind, bool narrow);
  HalfFigure scaleHalf(bool narrow);
  HalfFigure returningHalf(bool narrow);
  HalfFigure brokenHalf(bool narrow);
  HalfFigure mixedHalf(bool narrow);
  HalfFigure answerTo(const HalfFigure& first, Answer answer, BarKind kind, bool narrow);
  void remember(BarKind kind, const HalfFigure& half);
  void extendLine(const BarPitches& bar);
  bool keepsLeapCaps(const BarPitches& bar);
  int leavesOpen(const BarPitches& bar, int leading_pc);

  std::uint32_t seed_;
  std::uint32_t first_draw_;  ///< Where the character's own stretch of every stream begins.
  std::uint32_t next_draw_;
  const KindMix& mix_;
  std::uint32_t return_percent_;
  std::optional<BarKind> kind_;
  std::array<std::vector<HalfFigure>, kBarKindCount> used_;
  std::vector<int> line_;
  std::vector<LeapCounts> leaps_;  ///< By bar of `line_`.
  std::vector<int> leading_pcs_;   ///< By bar of `line_`.
  int wide_steps_ = 0;
};

}  // namespace bach::composer::cello

#endif  // BACH_COMPOSER_CELLO_FIGURES_H
