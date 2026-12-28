#ifndef BACH_COMPOSER_ARIA_BASS_RELIEF_H
#define BACH_COMPOSER_ARIA_BASS_RELIEF_H

/// @file
/// @brief Taking the leading tone out of an aria-bass bar where another voice already holds it.
///
/// The aria bass walks its bar chord whatever sounds above, so over a dominant it can strike the
/// leading tone under a voice that is holding it. The bar then takes another line over the same
/// root. The root stays on the first tone, the half bar and the last tone, and the rhythm and
/// the voices above stay as they are.

#include <array>
#include <cstdint>
#include <vector>

#include "composer/figuration.h"
#include "composer/material.h"

namespace bach::composer {

/// @brief The two voices over the aria bass, each in onset order and sounding one tone at a time.
using VoicesOverAriaBass = std::array<const std::vector<MaterialNote>*, 2>;

/// @brief Another line for one bar, and what it is chosen by, in order of weight.
struct AriaBassLine {
  int strokes = 0;                  ///< Leading tones still struck under a voice that holds one.
  unsigned kept_places = 0;         ///< Which tones strike them, one bit each, the first highest.
  int leaps = 0;                    ///< Moves wider than a step, into and out of the bar included.
  int changed = 0;                  ///< Tones that differ from the bar as written.
  std::vector<std::uint8_t> tones;  ///< One pitch a tone; a tone struck twice in a row is one.
};

/// @brief Every line one bar may take with fewer such strokes than it has; empty where it has none.
///
/// A line keeps to the bar's scale, from a fourth under the root, but not under C2, to a sixth
/// over it. It repeats no tone, never moves between the two sixths of the minor, leaps no wider
/// than a fifth, and states the root only where the bar did. A tone dissonant over the root is
/// entered and left by step. Against the voices above it adds no dissonance on a beat, none off
/// the beat by leap, no perfect motion from tone to tone, and no parallel or contrary one from
/// beat to beat. It has no more dissonances or fourths off the beat, and no more leaps, than the
/// bar as written.
///
/// @param above The finished voices over the bass.
/// @param bass The finished aria bass.
/// @param mode The piece's mode; the tonic is C.
/// @param bar A bar with a bass tone on either side.
std::vector<AriaBassLine> admittedAriaBassLines(const VoicesOverAriaBass& above,
                                                const std::vector<MaterialNote>& bass,
                                                detail::Mode mode, int bar);

/// @brief Rewrite each bar of [first_bar, end_bar) that admits a line with the fewest strokes,
///        then the fewest leaps, then the fewest changed tones. Where either of two strokes can
///        go, the earlier goes. Lines still alike take turns by bar. A bar that admits none stays
///        as it is.
void relieveStruckLeadingTones(const VoicesOverAriaBass& above, detail::Mode mode, int first_bar,
                               int end_bar, std::vector<MaterialNote>* bass);

}  // namespace bach::composer

#endif  // BACH_COMPOSER_ARIA_BASS_RELIEF_H
