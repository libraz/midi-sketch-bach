#ifndef BACH_COMPOSER_LEADING_TONE_ARRIVAL_H
#define BACH_COMPOSER_LEADING_TONE_ARRIVAL_H

/// @file
/// @brief Taking a top line's leading tone to the tonic over a bar line, by writing the bar it
///        opens again in both upper voices.
///
/// The two voices choose their three quarters together: a top that opens on the tonic is only
/// half a chord, and the middle has to bring the third.

#include <array>
#include <optional>
#include <vector>

#include "composer/figuration.h"
#include "composer/material.h"
#include "core/basic_types.h"

namespace bach::composer {

/// @brief The lines around one bar of three quarters as they sound, each in order of onset.
///
/// The top reaches back over every bar whose turns count as the variation's own.
struct UpperBarLines {
  std::vector<MaterialNote> top;
  std::vector<MaterialNote> middle;
  std::vector<MaterialNote> ground;
};

/// @brief What the written bar has to keep to.
struct TonicArrivalLimits {
  detail::Mode mode = detail::Mode::Major;
  int floor = 0;      ///< The lowest tone either voice is offered.
  int ceiling = 127;  ///< The highest tone the manual sounds.
};

/// @brief The three quarters of a bar in both upper voices.
struct TonicArrival {
  std::array<int, 3> top{};
  std::array<int, 3> middle{};
};

/// @brief Choose the bar at `bar_tick` again so that the top's leading tone before it rises.
///
/// @param lines The lines as they sound, the bar after this one included; it is not changed.
/// @param bar_tick Head of a bar on the tonic chord, right after the leading tone.
/// @param limits The registers and the mode.
/// @return Nothing where either upper voice has other than three quarters, the tonic lies over the
///         ceiling, every offer reaches a perfect interval by a faulty motion, or the best one
///         opens the middle outside the tonic chord.
std::optional<TonicArrival> chooseTonicArrival(const UpperBarLines& lines, Tick bar_tick,
                                               const TonicArrivalLimits& limits);

}  // namespace bach::composer

#endif  // BACH_COMPOSER_LEADING_TONE_ARRIVAL_H
