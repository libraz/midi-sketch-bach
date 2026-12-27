#ifndef BACH_COMPOSER_COUNTERSUBJECT_LINE_H
#define BACH_COMPOSER_COUNTERSUBJECT_LINE_H

/// @file
/// @brief Last pass over a finished countersubject, run before any later voice is written
///        against it. No later pass spells the line again.
///
/// Three faults only show once the line's figures are laid out: an augmented second between the
/// lowered sixth and the raised seventh, a tone doubling the statement's rising leading tone, and
/// a raised sixth beside another voice's lowered one that does not step up. Each is removed by
/// moving one tone, the last two by moving a neighbour with it where one does not serve, and only
/// where no other class of fault gets worse; otherwise the line stands as written. In major, one
/// doubling not struck together with the leading tone is left standing over each. A doubling also
/// stands where moving it would leave a bass not yet written no clean chord tone at a bar head.
///
/// In a minor piece the line's own leading tones are then brought to their tonic, under the same
/// condition. Where no line serves, one with two neighbouring leaps of a fifth or wider may.

#include <vector>

#include "composer/leading_tone_exits.h"
#include "composer/material.h"
#include "composer/texture_helpers.h"
#include "core/basic_types.h"

namespace bach::composer {

/// @brief What a countersubject is judged against.
struct CountersubjectSetting {
  const std::vector<MaterialNote>* source = nullptr;  // the statement the line accompanies.
  VoiceId voice = 0;                                  // the line's own voice.
  const ThemeToneRegistry* registry = nullptr;        // every voice written, the source included.
  const HarmonicPlan* harmony = nullptr;              // nullptr: the home key, no chord known.
  detail::Mode mode = detail::Mode::Major;            // read only without a plan.
  bool source_is_lowest = false;                      // a fourth above it is then a dissonance.
  bool move_doublings = true;                         // false breaks augmented seconds only.
  LeadingToneExits* exits = nullptr;                  // nullptr: its leading tones stand as drawn.
};

/// @brief Move tones of `line` off augmented seconds, doubled leading tones and unrisen sixths.
///
/// The lower tone of the second is raised first, then the upper lowered, then another tone tried. A
/// tone never leaves the range the line already spans, and leaves the chord only when nothing
/// inside it serves.
///
/// @param setting Statement, voices and harmony the line sounds with.
/// @param line Time-ordered countersubject, modified in place.
/// @return Number of tones moved, the leading tones' exits apart.
int settleCountersubjectLine(const CountersubjectSetting& setting, std::vector<MaterialNote>& line);

}  // namespace bach::composer

#endif  // BACH_COMPOSER_COUNTERSUBJECT_LINE_H
