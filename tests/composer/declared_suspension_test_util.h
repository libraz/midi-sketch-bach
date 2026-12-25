#ifndef BACH_TESTS_COMPOSER_DECLARED_SUSPENSION_TEST_UTIL_H
#define BACH_TESTS_COMPOSER_DECLARED_SUSPENSION_TEST_UTIL_H

// Which sounding tones are declared suspensions that hold, read from the composed notes as
// the Validator reads them. A beat-consonance test excuses a dissonant pair only through
// one of these tones, never the whole beat.

#include <algorithm>
#include <vector>

#include "composer/harmonic_plan.h"
#include "composer/material.h"
#include "composer/suspension_declaration.h"
#include "composer/voice_onset_index.h"
#include "core/basic_types.h"

namespace bach::composer::test {

/// The declared-suspension reading of `pattern` over the pitches `index` sounds.
inline DeclaredSuspensionReading declaredReading(const VoiceOnsetIndex& index,
                                                 const SuspensionPattern& pattern) {
  const auto lowest_other = [&](Tick at) {
    return lowestOtherSoundingPitch(
        index.activeVoices(), pattern.voice, at,
        [&](VoiceId other, Tick tick) { return index.pitchAt(other, tick); });
  };
  DeclaredSuspensionReading reading;
  reading.preparation_tick = pattern.preparation_tick;
  reading.suspension_tick = pattern.suspension_tick;
  reading.resolution_tick = pattern.resolution_tick;
  reading.held_pitch = index.pitchAt(pattern.voice, pattern.suspension_tick);
  reading.resolution_pitch = index.pitchAt(pattern.voice, pattern.resolution_tick);
  reading.lowest_other_at_preparation = lowest_other(pattern.preparation_tick);
  reading.lowest_other_at_suspension = lowest_other(pattern.suspension_tick);
  reading.lowest_other_at_resolution = lowest_other(pattern.resolution_tick);
  return reading;
}

/// The patterns whose declared pitches sound and whose rules all hold over `notes`.
inline std::vector<SuspensionPattern> holdingSuspensions(
    const HarmonicPlan& plan, const std::vector<NoteEvent>& notes,
    const std::vector<SuspensionPattern>& patterns) {
  const VoiceOnsetIndex index(notes);
  std::vector<SuspensionPattern> holding;
  for (const SuspensionPattern& pattern : patterns) {
    const DeclaredSuspensionReading reading = declaredReading(index, pattern);
    if (pattern.preparation_pitch == pattern.suspension_pitch &&
        index.pitchAt(pattern.voice, pattern.preparation_tick) == pattern.preparation_pitch &&
        reading.held_pitch == pattern.suspension_pitch &&
        reading.resolution_pitch == pattern.resolution_pitch &&
        declaredSuspensionHolds(plan, reading, pattern.type))
      holding.push_back(pattern);
  }
  return holding;
}

/// True when `note` is the suspended tone of a pattern of `holding` at `tick`.
inline bool isSuspendedTone(const std::vector<SuspensionPattern>& holding, const NoteEvent& note,
                            Tick tick) {
  return std::any_of(holding.begin(), holding.end(), [&](const SuspensionPattern& pattern) {
    return pattern.voice == note.voice && pattern.suspension_pitch == note.pitch &&
           pattern.suspension_tick <= tick && tick < pattern.resolution_tick;
  });
}

}  // namespace bach::composer::test

#endif  // BACH_TESTS_COMPOSER_DECLARED_SUSPENSION_TEST_UTIL_H
