#ifndef BACH_COMPOSER_LEADING_TONE_EXITS_H
#define BACH_COMPOSER_LEADING_TONE_EXITS_H

/// @file
/// @brief Bringing a minor key's leading tones to their tonic in the voices beside a statement.
///
/// The countersubject is answered first, while it is written (countersubject_line). Once every
/// voice stands, this pass clears the figuration of what a moved countersubject left beside and
/// after it, then answers the figuration's own leading tones. No tone moves where another class of
/// fault would get worse.

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

#include "composer/material.h"
#include "core/basic_types.h"

namespace bach::composer {

struct HarnessFixture;

/// @brief A stretch of one voice.
struct VoiceStretch {
  Tick start = 0;
  Tick end = 0;
  VoiceId voice = 0;
};

/// @brief What the countersubjects of one piece share about the exits of their leading tones.
struct LeadingToneExits {
  std::uint32_t seed = 0;           ///< Draws among lines that serve a leading tone equally.
  std::vector<VoiceStretch> moved;  ///< Lines an exit moved, and their restatements.
};

/// @brief A tone of a voice as it sounds once every line is written.
struct FinishedTone {
  Tick start = 0;
  Tick end = 0;
  int pitch = 0;
  MaterialNote* figure = nullptr;  ///< The figuration note sounding it, null for any other tone.
  bool movable = false;            ///< A figuration tone no declaration or cure holds in place.
};

/// @brief The tones of each voice in onset order.
using FinishedLines = std::array<std::vector<FinishedTone>, 3>;

/// @brief Read every voice as it sounds: the figuration note by note, any other tone from
///        `sounding`, where a repeated pitch reads as one tone.
///
/// @param out Piece whose figuration the tones point into.
/// @param from First tick read.
/// @param sounding Pitch of a voice at a tick outside its figuration, negative where it rests.
FinishedLines readFinishedLines(HarnessFixture& out, Tick from,
                                const std::function<int(VoiceId, Tick)>& sounding);

/// @brief Clear the figuration beside moved lines and bring its leading tones to their tonic.
///
/// Acts in a minor piece only, on movable figuration tones no declared suspension sounds with.
///
/// @param out Piece whose plan and spans the lines belong to; its figuration is re-pitched.
/// @param band_lo Lowest tone of each voice.
/// @param band_hi Highest tone of each voice.
/// @param lines Every voice of the piece, re-pitched with the figuration.
/// @param moved Lines an exit has moved.
void settleFigurationExits(const HarnessFixture& out, const std::array<int, 3>& band_lo,
                           const std::array<int, 3>& band_hi, FinishedLines& lines,
                           const std::vector<VoiceStretch>& moved);

}  // namespace bach::composer

#endif  // BACH_COMPOSER_LEADING_TONE_EXITS_H
