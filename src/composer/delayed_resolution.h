#ifndef BACH_COMPOSER_DELAYED_RESOLUTION_H
#define BACH_COMPOSER_DELAYED_RESOLUTION_H

/// @file
/// @brief Holding a line's descending step over a strong beat as a declared suspension, and
///        leaving an installed suspension for the line it interrupts.
///
/// The helper decides whether one site is legal and rewrites its two notes. The builder
/// names the lines that may be held, the beats offered, and which admitted site is taken.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "composer/harmonic_plan.h"
#include "composer/material.h"
#include "composer/voice_plan.h"
#include "core/basic_types.h"
#include "core/pitch_utils.h"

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
///   - the resolution is dissonant with any voice, or is a leading tone another voice sounds at
///     the moment it arrives;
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

/// @brief Whether `pattern` shares any time with a suspension of `declared`. A hold taken
///        there could change the tone an earlier declaration is measured against.
bool overlapsDeclaredSuspension(const std::vector<SuspensionPattern>& declared,
                                const SuspensionPattern& pattern);

/// @brief Admit the delayed resolution one voice offers at a strong beat.
///
/// The site is the voice's step down onto `suspension_tick`, held for `delay`, or, where none is
/// named, a quarter where both notes allow it, else an eighth. It is refused when one replay span
/// does not contain it, an installed carrier sounds in it, readHeldTone does not find a suspension,
/// the held tone crosses another voice, or, with the arrival late, the motion into some onset ranks
/// worse against some voice than it did undelayed.
///
/// @param voice_plan Its spans bound what one replay can hold.
/// @param plan The harmony, its metre already stamped.
/// @param texture Every sounding voice's material.
/// @param held Index into `texture` of the voice offering the site.
/// @param suspension_tick The strong beat the preparation is held over.
/// @param[out] site The two notes and the pattern declaring them; untouched on refusal.
/// @param delay The one delay to read; 0 to let the two notes choose it.
/// @return True when the site is admitted; the material is left unchanged either way.
bool admitDelayedResolution(const VoicePlan& voice_plan, const HarmonicPlan& plan,
                            const std::vector<TextureVoice>& texture, std::size_t held,
                            Tick suspension_tick, DelayedResolutionSite* site, Tick delay = 0);

/// @brief Whether a line may rest a beat after its resolution, in the order callers offer it.
enum class RestOffer {
  kNone,     // No rest.
  kClean,    // A rest whose re-entry forms no perfect-motion fault.
  kBattuta,  // One that may also arrive on an octave by a fall in contrary motion.
  kHidden,   // One that may also arrive on a perfect interval by similar motion.
};

/// @brief Tones a line can reach within an octave of both the tones it is cut at.
struct SpliceBand {
  int low;
  int high;
};

inline SpliceBand spliceBand(int before, int after) {
  return {std::max(before, after) - interval::kOctave, std::min(before, after) + interval::kOctave};
}

/// @brief Whether no two voices form a perfect-motion fault from the entry of the preparation
///        to the resolution, the figure sounding in the held voice.
/// @param texture Every sounding voice's material, the held voice as authored.
/// @param held Index into `texture` of the suspended voice.
/// @param pattern The figure up to its resolution.
bool arrivesCleanly(const std::vector<TextureVoice>& texture, std::size_t held,
                    const SuspensionPattern& pattern);

/// @brief Whether a tone sounded by one line over [from_tick, to_tick) is uncrossed by the other
///        voices and free of a cross relation, a diminished fourth and a doubled leading tone
///        that rises in the other voice.
///
/// @param plan The harmony the melodic predicates read.
/// @param texture Every sounding voice's material around the tone.
/// @param line Index into `texture` of the line that sounds it.
/// @param pitch The tone.
/// @param from_tick Where it starts.
/// @param to_tick Where it stops.
bool soundsFreeOfOthers(const HarmonicPlan& plan, const std::vector<TextureVoice>& texture,
                        std::size_t line, std::uint8_t pitch, Tick from_tick, Tick to_tick);

/// @brief Whether `pitch` is the leading tone of the key at `tick`, over a dominant chord.
/// @param plan The harmony; the key and the chord are read at `tick`.
/// @param tick Where the tone is met.
/// @param pitch The tone.
bool isLeadingToneOverDominant(const HarmonicPlan& plan, Tick tick, int pitch);

/// @brief Whether every leading tone the line sounds over a dominant chord in
///        [from_tick, to_tick) goes on, without a rest, to the tonic a semitone above.
/// @param plan The harmony; the key and the chord are read where each tone is met.
/// @param line The line as it would ship, past `to_tick` too.
/// @param from_tick Where the reading starts.
/// @param to_tick Where it stops.
bool leadingTonesRise(const HarmonicPlan& plan, const TextureVoice& line, Tick from_tick,
                      Tick to_tick);

/// @brief Find a clean way on from an installed suspension for the line it interrupts.
///
/// The ways, in order of preference:
///   1. the resolution sounds until the first of the line's onsets that lies a step away,
///      from one beat after the resolution up to the line's first onset at two beats or later;
///   2. it sounds until the last of those onsets that is clean;
///   3. where `rest` offers it, it sounds one beat and the line rests one, re-entering on its
///      tone at two beats, struck there or held over it. The re-entry is read against every
///      tone heard before the rest. Callers offer it only after every design without a rest.
/// A way is clean when no motion up to that last onset forms a perfect-motion fault and the
/// line goes on by no forbidden interval and none wider than an octave. A held resolution must
/// also be a tone of the chord, consonant with every tone struck under it and free of the
/// other voices (soundsFreeOfOthers); the last goes for a resolution tone the line strikes again
/// too. A line that goes on earlier must neither stop nor cross before that last onset.
///
/// @param plan The harmony the melodic predicates read.
/// @param texture Every sounding voice's material around the figure as it would ship, the
///        suspended line as authored.
/// @param held Index into `texture` of the suspended voice.
/// @param rest Whether the third way is offered, and what its re-entry may form.
/// @param[in,out] pattern The figure; its release and resume ticks are written on success.
/// @param sung_through Whether a way on without a rest is also read as one line: it starts on no
///        tone off the beat that is dissonant over the bass, takes no forbidden interval up to the
///        line's onset at two beats, and leadingTonesRise holds before that onset, the
///        resolution included. Held into the line's last tone, that one is the caller's to answer.
/// @return False when no way is clean; the figure should not be installed then.
bool planResumption(const HarmonicPlan& plan, const std::vector<TextureVoice>& texture,
                    std::size_t held, RestOffer rest, SuspensionPattern* pattern,
                    bool sung_through = false);

}  // namespace bach::composer

#endif  // BACH_COMPOSER_DELAYED_RESOLUTION_H
