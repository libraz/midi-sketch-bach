#ifndef BACH_COMPOSER_ARC_H
#define BACH_COMPOSER_ARC_H

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace bach::composer {

// Macro-form stage a single arc cycle belongs to. The order Establish ->
// Develop -> Climax -> Resolve is the seed-independent "meaning axis": the
// climax is a design value, never searched for.
enum class ArcStage : std::uint8_t { Establish, Develop, Climax, Resolve };

// Design-value snapshot for one arc cycle. The upcoming per-form fixture
// builders read these to shape figure density, register, and dynamics across
// the piece without consulting any RNG.
struct ArcPoint {
  ArcStage stage;
  // Rhythmic activity tier: 0 = quarter, 1 = eighth, 2 = sixteenth, 3 = peak.
  std::uint8_t density_tier;
  // Semitone offset applied to figure centers (rises into the climax, returns
  // to 0 by the final resolve cycle).
  std::int8_t register_shift;
  // Dynamic tier: 0 = soft, 1 = medium, 2 = forte, 3 = peak.
  std::uint8_t velocity_tier;
  // True on exactly the climax cycle(s) of the curve.
  bool is_climax;
};

/**
 * @brief Resolve the deterministic arc design-values for one cycle.
 * @param cycle_index Zero-based index of the cycle, in [0, cycle_count).
 * @param cycle_count Total number of cycles in the piece (>= 1).
 * @return The ArcPoint for the requested cycle.
 * @note Pure function of its arguments: no RNG, identical output every call.
 *       Establish spans roughly the first quarter, Develop rises toward the
 *       climax placed at ~75-85% of the span, and Resolve falls back at the
 *       end. Sensible for cycle_count from 1 up to ~32.
 */
ArcPoint arcPoint(std::size_t cycle_index, std::size_t cycle_count);

// Semitones under a voice band's ceiling held back for the high point: a free line
// reaches the ceiling itself only once the arc has lifted half the way to its climax.
constexpr int kRegisterReserve = 3;

/**
 * @brief Highest pitch a free line may take in one arc cycle.
 * @param point The cycle's design values.
 * @param band_ceiling The voice band's ceiling.
 * @return The ceiling less the part of kRegisterReserve the cycle's register lift
 *         has not opened: closed at a lift of 0, fully open from a lift of 6 (half
 *         the climax lift of 12) on.
 */
inline int reachCeiling(const ArcPoint& point, int band_ceiling) {
  const int lift = std::max(0, static_cast<int>(point.register_shift));
  const int open = std::min(kRegisterReserve, lift * kRegisterReserve / 6);
  return band_ceiling - kRegisterReserve + open;
}

}  // namespace bach::composer

#endif  // BACH_COMPOSER_ARC_H
