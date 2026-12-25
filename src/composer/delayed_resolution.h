#ifndef BACH_COMPOSER_DELAYED_RESOLUTION_H
#define BACH_COMPOSER_DELAYED_RESOLUTION_H

/// @file
/// @brief Holding a line's descending step over a strong beat as a declared suspension.
///
/// The helper decides whether one site is legal and rewrites its two notes. The builder
/// names the lines that may be held, the beats offered, and which admitted site is taken.

#include <cstddef>
#include <cstdint>
#include <vector>

#include "composer/harmonic_plan.h"
#include "composer/material.h"
#include "composer/voice_plan.h"
#include "core/basic_types.h"

namespace bach::composer {

/// @brief One voice of the finished texture: every material part it sounds from.
///
/// Voice indices run from the highest line down; the crossing test relies on it.
struct TextureVoice {
  VoiceId voice = 0;
  std::vector<std::vector<MaterialNote>*> parts;
};

/// @brief A descending step onto a strong beat whose upper tone is held over that beat.
struct DelayedResolutionSite {
  MaterialNote* preparation = nullptr;
  MaterialNote* resolution = nullptr;
  SuspensionPattern pattern;
};

/// @brief Lengthen the preparation to the pattern's resolution tick and start the
///        resolution there, so the held tone is one material note.
void holdOverStrongBeat(const DelayedResolutionSite& site);

/// @brief A tone held over a strong beat and the step that follows it, as they would sound.
struct HeldToneFigure {
  Tick preparation_tick = 0;
  Tick suspension_tick = 0;
  Tick resolution_tick = 0;
  Tick end_tick = 0;  ///< End of the resolution.
  std::uint8_t held_pitch = 0;
  std::uint8_t resolution_pitch = 0;
};

/// @brief What a held tone is against the other voices.
enum class HeldToneReading {
  kIllegal,     ///< Dissonant on the beat, and not a suspension that may stand.
  kConsonant,   ///< Dissonant with no voice on the beat; no other clause is read.
  kSuspension,  ///< A suspension that satisfies every clause.
};

/// @brief Read a held tone against the finished texture, wherever its notes come from.
///
/// A tone dissonant on the beat is illegal when:
///   - no declared-suspension type holds against the lowest other voice;
///   - no other voice moves on the beat;
///   - at any point of the hold another voice doubles the held pitch class or sounds a cross
///     relation against it;
///   - the resolution is dissonant with any voice, or is a leading tone another voice doubles;
///   - the step it masks is a true parallel, or one stands around the figure.
/// A crossing is not read here: only a caller knows whether its lines are ordered.
///
/// @param plan The harmony, its metre already stamped.
/// @param texture Every sounding voice's material. The held voice is read from `figure`
///        within it, and from the texture only outside it.
/// @param held Index into `texture` of the voice holding the tone.
/// @param figure The figure as it would sound.
/// @param[out] type The suspension type; written only with kSuspension, may be null.
HeldToneReading readHeldTone(const HarmonicPlan& plan, const std::vector<TextureVoice>& texture,
                             std::size_t held, const HeldToneFigure& figure, SuspensionType* type);

/// @brief Admit the delayed resolution one voice offers at a strong beat.
///
/// The site is the voice's step down onto `suspension_tick`, held a quarter where both
/// notes allow it, else an eighth. It is refused when one replay span does not contain it,
/// an installed carrier sounds in it, readHeldTone does not find a suspension, the held tone
/// crosses another voice, or, with the arrival late, the motion into some onset ranks worse
/// against some voice than it did undelayed.
///
/// @param voice_plan Its spans bound what one replay can hold.
/// @param plan The harmony, its metre already stamped.
/// @param texture Every sounding voice's material.
/// @param held Index into `texture` of the voice offering the site.
/// @param suspension_tick The strong beat the preparation is held over.
/// @param[out] site The two notes and the pattern declaring them; untouched on refusal.
/// @return True when the site is admitted; the material is left unchanged either way.
bool admitDelayedResolution(const VoicePlan& voice_plan, const HarmonicPlan& plan,
                            const std::vector<TextureVoice>& texture, std::size_t held,
                            Tick suspension_tick, DelayedResolutionSite* site);

}  // namespace bach::composer

#endif  // BACH_COMPOSER_DELAYED_RESOLUTION_H
