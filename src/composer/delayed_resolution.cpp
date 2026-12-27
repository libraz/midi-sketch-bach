#include "composer/delayed_resolution.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <utility>

#include "composer/material_pair_guard.h"
#include "composer/rule_helpers.h"
#include "composer/span.h"
#include "composer/suspension_declaration.h"
#include "composer/texture_helpers.h"
#include "composer/voice_intent.h"
#include "core/pitch_utils.h"

namespace bach::composer {

namespace {

int soundingTexturePitch(const TextureVoice& line, Tick tick) {
  for (const std::vector<MaterialNote>* part : line.parts) {
    const int pitch = soundingMaterialPitch(*part, tick);
    if (pitch >= 0)
      return pitch;
  }
  return -1;
}

// Perfect-motion rank by arrival tick, clean arrivals omitted.
using MotionFaults = std::map<Tick, int>;

void collectOnsets(const TextureVoice& voice, Tick from_tick, Tick to_tick,
                   std::vector<Tick>* onsets) {
  for (const std::vector<MaterialNote>* part : voice.parts) {
    for (const MaterialNote& note : *part) {
      if (note.start_tick >= from_tick && note.start_tick <= to_tick)
        onsets->push_back(note.start_tick);
    }
  }
}

/// @brief Rank the perfect motion a line forms with another voice into each of `onsets`,
///        the pairing the counterpoint audit reads.
template <typename LinePitchAt>
MotionFaults motionFaultsByTick(const LinePitchAt& line_pitch_at, const TextureVoice& other,
                                std::vector<Tick> onsets) {
  std::sort(onsets.begin(), onsets.end());
  onsets.erase(std::unique(onsets.begin(), onsets.end()), onsets.end());
  MotionFaults faults;
  int prev_line = -1;
  int prev_other = -1;
  for (const Tick tick : onsets) {
    const int line_now = line_pitch_at(tick);
    const int other_now = soundingTexturePitch(other, tick);
    const int rank = line_now < 0 || other_now < 0
                         ? kMotionRankClean
                         : perfectMotionRank(prev_line, line_now, prev_other, other_now);
    if (rank != kMotionRankClean)
      faults[tick] = rank;
    prev_line = line_now;
    prev_other = other_now;
  }
  return faults;
}

/// @brief The line's faults around the figure as its notes stand.
MotionFaults writtenFaults(const TextureVoice& line, const TextureVoice& other,
                           const HeldToneFigure& figure) {
  std::vector<Tick> onsets;
  collectOnsets(line, figure.preparation_tick, figure.end_tick, &onsets);
  collectOnsets(other, figure.preparation_tick, figure.end_tick, &onsets);
  return motionFaultsByTick([&](Tick tick) { return soundingTexturePitch(line, tick); }, other,
                            std::move(onsets));
}

/// @brief The line's faults around the figure with the tone held.
MotionFaults heldFaults(const TextureVoice& line, const TextureVoice& other,
                        const HeldToneFigure& figure) {
  std::vector<Tick> onsets = {figure.preparation_tick, figure.resolution_tick};
  collectOnsets(line, figure.end_tick, figure.end_tick, &onsets);
  collectOnsets(other, figure.preparation_tick, figure.end_tick, &onsets);
  const auto line_pitch_at = [&](Tick tick) {
    if (tick >= figure.end_tick)
      return soundingTexturePitch(line, tick);
    return static_cast<int>(tick < figure.resolution_tick ? figure.held_pitch
                                                          : figure.resolution_pitch);
  };
  return motionFaultsByTick(line_pitch_at, other, std::move(onsets));
}

/// @brief Whether any note of a voice sounding in [from_tick, to_tick) satisfies `matches`.
template <typename Matches>
bool soundsAny(const TextureVoice& line, Tick from_tick, Tick to_tick, const Matches& matches) {
  for (const std::vector<MaterialNote>* part : line.parts) {
    for (const MaterialNote& note : *part) {
      if (note.start_tick < to_tick && note.start_tick + note.duration > from_tick &&
          matches(note.pitch))
        return true;
    }
  }
  return false;
}

/// @brief Whether `voice` strikes a tone of class `leading_pc` sounding in the range and
///        leaves it by a semitone upward, as a leading tone does.
bool soundsRisingLeadingTone(const TextureVoice& voice, std::uint8_t leading_pc, Tick from_tick,
                             Tick to_tick) {
  for (const std::vector<MaterialNote>* part : voice.parts) {
    for (const MaterialNote& note : *part) {
      const Tick note_end = note.start_tick + note.duration;
      if (note.start_tick >= to_tick || note_end <= from_tick || note.pitch % 12 != leading_pc)
        continue;
      const MaterialNote* next = nullptr;
      for (const std::vector<MaterialNote>* other_part : voice.parts) {
        for (const MaterialNote& later : *other_part) {
          if (later.start_tick >= note_end && later.pitch != note.pitch &&
              (next == nullptr || later.start_tick < next->start_tick))
            next = &later;
        }
      }
      if (next != nullptr && next->pitch == note.pitch + 1)
        return true;
    }
  }
  return false;
}

}  // namespace

bool overlapsDeclaredSuspension(const std::vector<SuspensionPattern>& declared,
                                const SuspensionPattern& pattern) {
  return std::any_of(declared.begin(), declared.end(), [&](const SuspensionPattern& earlier) {
    return pattern.preparation_tick < earlier.resolution_tick &&
           earlier.preparation_tick < pattern.resolution_tick;
  });
}

void holdOverStrongBeat(const DelayedResolutionSite& site) {
  const Tick hold = site.pattern.resolution_tick - site.pattern.suspension_tick;
  site.preparation->duration += hold;
  site.resolution->start_tick += hold;
  site.resolution->duration -= hold;
}

HeldToneReading readHeldTone(const HarmonicPlan& plan, const std::vector<TextureVoice>& texture,
                             std::size_t held, const HeldToneFigure& figure, SuspensionType* type) {
  const TextureVoice& line = texture[held];
  const std::uint8_t held_pitch = figure.held_pitch;
  const std::uint8_t resolved_pitch = figure.resolution_pitch;
  const Tick suspension_tick = figure.suspension_tick;
  const Tick resolution_tick = figure.resolution_tick;
  const auto lowest_other_at = [&](Tick tick) {
    int lowest = -1;
    for (std::size_t idx = 0; idx < texture.size(); ++idx) {
      const int pitch = idx == held ? -1 : soundingTexturePitch(texture[idx], tick);
      if (pitch >= 0 && (lowest < 0 || pitch < lowest))
        lowest = pitch;
    }
    return lowest;
  };
  DeclaredSuspensionReading reading;
  reading.preparation_tick = figure.preparation_tick;
  reading.suspension_tick = suspension_tick;
  reading.resolution_tick = resolution_tick;
  reading.held_pitch = static_cast<int>(held_pitch);
  reading.resolution_pitch = static_cast<int>(resolved_pitch);
  reading.lowest_other_at_preparation = lowest_other_at(figure.preparation_tick);
  reading.lowest_other_at_suspension = lowest_other_at(suspension_tick);
  reading.lowest_other_at_resolution = lowest_other_at(resolution_tick);

  // The lowest sounding tone with `pitch` in the held voice; a silent texture leaves `pitch`.
  const auto bass_under = [](int pitch, int lowest_other) {
    return static_cast<std::uint8_t>(lowest_other < 0 ? pitch : std::min(pitch, lowest_other));
  };
  const auto consonant_with_all = [&](std::uint8_t pitch, Tick tick, int lowest_other) {
    for (std::size_t idx = 0; idx < texture.size(); ++idx) {
      const int other = idx == held ? -1 : soundingTexturePitch(texture[idx], tick);
      if (other >= 0 &&
          !rule_helpers::isBassSensitiveConsonance(pitch, static_cast<std::uint8_t>(other),
                                                   bass_under(pitch, lowest_other)))
        return false;
    }
    return true;
  };
  if (consonant_with_all(held_pitch, suspension_tick, reading.lowest_other_at_suspension))
    return HeldToneReading::kConsonant;
  SuspensionType held_type = SuspensionType::Sus4_3;
  if (!classifyDeclaredSuspension(plan, reading, &held_type) ||
      !consonant_with_all(resolved_pitch, resolution_tick, reading.lowest_other_at_resolution))
    return HeldToneReading::kIllegal;

  const KeyContext key = localKeyAt(plan, suspension_tick);
  bool another_moves = false;
  for (std::size_t idx = 0; idx < texture.size(); ++idx) {
    if (idx == held)
      continue;
    const TextureVoice& other = texture[idx];
    const int before_beat = soundingTexturePitch(other, suspension_tick - 1);
    const int at_beat = soundingTexturePitch(other, suspension_tick);
    another_moves = another_moves || (at_beat >= 0 && at_beat != before_beat);
    if (rule_helpers::isLeadingTone(resolved_pitch, plan) &&
        soundsAny(other, resolution_tick, resolution_tick + 1,
                  [&](std::uint8_t pitch) { return pitch % 12 == resolved_pitch % 12; }))
      return HeldToneReading::kIllegal;
    // The step the suspension masks is itself no true parallel with this voice.
    if (isStrictParallelPerfect(reading.held_pitch, reading.resolution_pitch, before_beat,
                                soundingTexturePitch(other, resolution_tick)))
      return HeldToneReading::kIllegal;
    if (soundsAny(other, suspension_tick, resolution_tick,
                  [&](std::uint8_t pitch) { return pitch % 12 == held_pitch % 12; }))
      return HeldToneReading::kIllegal;
    if (soundsAny(other, suspension_tick, resolution_tick, [&](std::uint8_t pitch) {
          return rule_helpers::isCrossRelationPc(held_pitch, pitch, key.tonic_pc, key.is_minor);
        }))
      return HeldToneReading::kIllegal;
    for (const auto& [tick, rank] : heldFaults(line, other, figure)) {
      if (rank == kMotionRankParallel)
        return HeldToneReading::kIllegal;
    }
  }
  if (!another_moves)
    return HeldToneReading::kIllegal;
  if (type != nullptr)
    *type = held_type;
  return HeldToneReading::kSuspension;
}

bool admitDelayedResolution(const VoicePlan& voice_plan, const HarmonicPlan& plan,
                            const std::vector<TextureVoice>& texture, std::size_t held,
                            Tick suspension_tick, DelayedResolutionSite* site, Tick delay) {
  const TextureVoice& line = texture[held];
  // A resolution already delayed at an earlier beat may prepare this one.
  MaterialNote* preparation = nullptr;
  MaterialNote* resolution = nullptr;
  for (std::vector<MaterialNote>* part : line.parts) {
    MaterialNote* ending = nullptr;
    MaterialNote* starting = nullptr;
    for (MaterialNote& note : *part) {
      if (note.start_tick + note.duration == suspension_tick)
        ending = &note;
      if (note.start_tick == suspension_tick)
        starting = &note;
    }
    if (ending != nullptr && starting != nullptr) {
      preparation = ending;
      resolution = starting;
    }
  }
  if (preparation == nullptr)
    return false;
  const auto fits = [&](Tick value) {
    return value <= preparation->duration && value < resolution->duration;
  };
  // Unless one is named, the longest hold the preparation can carry and the resolution outlasts.
  const Tick hold = delay != 0 ? delay : fits(kTicksPerBeat) ? kTicksPerBeat : kTicksPerBeat / 2;
  if (!fits(hold))
    return false;
  const Tick preparation_tick = preparation->start_tick;
  const Tick resolution_tick = suspension_tick + hold;
  const Tick figure_end = resolution->start_tick + resolution->duration;

  // One replay span holds the whole figure, and no installed carrier sounds in it.
  bool contained = false;
  for (const Span& span : voice_plan.spans) {
    if (span.intent == VoiceIntent::SuspensionCarrier) {
      if (span.start_tick < figure_end && span.end_tick > preparation_tick)
        return false;
      continue;
    }
    contained = contained || (span.voice == line.voice && span.start_tick <= preparation_tick &&
                              span.end_tick >= figure_end);
  }
  if (!contained)
    return false;

  HeldToneFigure figure;
  figure.preparation_tick = preparation_tick;
  figure.suspension_tick = suspension_tick;
  figure.resolution_tick = resolution_tick;
  figure.end_tick = figure_end;
  figure.held_pitch = preparation->pitch;
  figure.resolution_pitch = resolution->pitch;
  SuspensionType type = SuspensionType::Sus4_3;
  if (readHeldTone(plan, texture, held, figure, &type) != HeldToneReading::kSuspension)
    return false;
  for (std::size_t idx = 0; idx < texture.size(); ++idx) {
    if (idx == held)
      continue;
    const TextureVoice& other = texture[idx];
    // A lower voice index is the higher line.
    if (soundsAny(other, suspension_tick, resolution_tick, [&](std::uint8_t pitch) {
          return other.voice < line.voice ? pitch < figure.held_pitch : pitch > figure.held_pitch;
        }))
      return false;
    const MotionFaults undelayed = writtenFaults(line, other, figure);
    for (const auto& [tick, rank] : heldFaults(line, other, figure)) {
      const auto prior = undelayed.find(tick);
      if (prior == undelayed.end() || rank > prior->second)
        return false;
    }
  }

  site->preparation = preparation;
  site->resolution = resolution;
  site->pattern = SuspensionPattern{};
  site->pattern.type = type;
  site->pattern.preparation_tick = preparation_tick;
  site->pattern.suspension_tick = suspension_tick;
  site->pattern.resolution_tick = resolution_tick;
  site->pattern.preparation_pitch = preparation->pitch;
  site->pattern.suspension_pitch = preparation->pitch;
  site->pattern.resolution_pitch = resolution->pitch;
  site->pattern.voice = line.voice;
  return true;
}

bool arrivesCleanly(const std::vector<TextureVoice>& texture, std::size_t held,
                    const SuspensionPattern& pattern) {
  std::vector<Tick> onsets = {pattern.preparation_tick, pattern.resolution_tick};
  for (std::size_t idx = 0; idx < texture.size(); ++idx) {
    if (idx != held)
      collectOnsets(texture[idx], pattern.preparation_tick, pattern.resolution_tick, &onsets);
  }
  const auto pitch_at = [&](std::size_t idx, Tick tick) {
    if (idx != held || tick < pattern.preparation_tick)
      return soundingTexturePitch(texture[idx], tick);
    return static_cast<int>(tick < pattern.resolution_tick ? pattern.suspension_pitch
                                                           : pattern.resolution_pitch);
  };
  for (const Tick tick : onsets) {
    if (tick == 0)
      continue;
    for (std::size_t upper = 0; upper < texture.size(); ++upper) {
      for (std::size_t lower = upper + 1; lower < texture.size(); ++lower) {
        const int upper_now = pitch_at(upper, tick);
        const int lower_now = pitch_at(lower, tick);
        if (upper_now >= 0 && lower_now >= 0 &&
            perfectMotionRank(pitch_at(upper, tick - 1), upper_now, pitch_at(lower, tick - 1),
                              lower_now) != kMotionRankClean)
          return false;
      }
    }
  }
  return true;
}

bool soundsFreeOfOthers(const HarmonicPlan& plan, const std::vector<TextureVoice>& texture,
                        std::size_t line, std::uint8_t pitch, Tick from_tick, Tick to_tick) {
  const KeyContext key = localKeyAt(plan, from_tick);
  const bool leading_tone = rule_helpers::isLeadingTone(pitch, plan);
  // The leading tone against the minor third: four semitones, spelled as a diminished fourth.
  const auto misspelled = [&](std::uint8_t other) {
    const int above_tonic = (other - key.tonic_pc + 12) % 12;
    const int pitch_above = (pitch - key.tonic_pc + 12) % 12;
    return key.is_minor &&
           ((above_tonic == interval::kMajor7th && pitch_above == interval::kMinor3rd) ||
            (above_tonic == interval::kMinor3rd && pitch_above == interval::kMajor7th));
  };
  for (std::size_t idx = 0; idx < texture.size(); ++idx) {
    if (idx == line)
      continue;
    const TextureVoice& voice = texture[idx];
    if (soundsAny(voice, from_tick, to_tick,
                  [&](std::uint8_t other) {
                    return misspelled(other) ||
                           rule_helpers::isCrossRelationPc(pitch, other, key.tonic_pc,
                                                           key.is_minor) ||
                           (voice.voice < texture[line].voice ? other < pitch : other > pitch);
                  }) ||
        (leading_tone && soundsRisingLeadingTone(voice, pitch % 12, from_tick, to_tick)))
      return false;
  }
  return true;
}

/// The tone of `line` sounding at `tick`; null where it is silent.
const MaterialNote* toneAt(const TextureVoice& line, Tick tick) {
  const MaterialNote* tone = nullptr;
  for (const std::vector<MaterialNote>* part : line.parts) {
    for (const MaterialNote& note : *part) {
      if (tone == nullptr && note.start_tick <= tick && note.start_tick + note.duration > tick)
        tone = &note;
    }
  }
  return tone;
}

bool isLeadingToneOverDominant(const HarmonicPlan& plan, Tick tick, int pitch) {
  const int tonic_pc = localKeyAt(plan, tick).tonic_pc;
  const detail::PcMask dominant = detail::pcBit(tonic_pc + interval::kPerfect5th) |
                                  detail::pcBit(tonic_pc + interval::kMajor7th) |
                                  detail::pcBit(tonic_pc + interval::kMajor2nd);
  return (pitch - tonic_pc + 12) % 12 == interval::kMajor7th &&
         (rule_helpers::chordPcsAt(plan, tick) & dominant) == dominant;
}

bool leadingTonesRise(const HarmonicPlan& plan, const TextureVoice& line, Tick from_tick,
                      Tick to_tick) {
  Tick tick = from_tick;
  while (tick < to_tick) {
    const MaterialNote* tone = toneAt(line, tick);
    if (tone == nullptr)
      return true;
    const Tick note_end = tone->start_tick + tone->duration;
    if (isLeadingToneOverDominant(plan, tick, tone->pitch) &&
        soundingTexturePitch(line, note_end) != tone->pitch + 1)
      return false;
    tick = note_end;
  }
  return true;
}

bool planResumption(const HarmonicPlan& plan, const std::vector<TextureVoice>& texture,
                    std::size_t held, RestOffer rest, SuspensionPattern* pattern,
                    bool sung_through) {
  const TextureVoice& line = texture[held];
  const std::uint8_t resolved_pitch = pattern->resolution_pitch;
  const Tick next_beat = pattern->resolution_tick + kTicksPerBeat;
  const Tick two_beats = next_beat + kTicksPerBeat;
  // The line's own onsets from one beat after the resolution up to its first at two or later.
  std::vector<Tick> onsets;
  collectOnsets(line, next_beat, two_beats + kTicksPerBar, &onsets);
  std::sort(onsets.begin(), onsets.end());
  const auto last = std::lower_bound(onsets.begin(), onsets.end(), two_beats);
  if (last == onsets.end())
    return false;
  const Tick latest = *last;
  const bool line_ends = last + 1 == onsets.end();
  onsets.erase(last + 1, onsets.end());

  const auto singable = [&](Tick onset) {
    const int pitch = soundingTexturePitch(line, onset);
    return std::abs(pitch - static_cast<int>(resolved_pitch)) <= interval::kOctave &&
           !rule_helpers::isForbiddenMelodicLeap(resolved_pitch, static_cast<std::uint8_t>(pitch),
                                                 plan, pattern->resolution_tick, onset);
  };
  // Whether the resolution tone, held or struck again, sounds free of the others up to `until`.
  const auto spelled_cleanly = [&](Tick until) {
    return soundsFreeOfOthers(plan, texture, held, resolved_pitch, next_beat, until);
  };
  const auto holds_cleanly = [&](Tick until) {
    if (!spelled_cleanly(until))
      return false;
    // Read on every beat and at every tone another voice strikes under the hold.
    std::vector<Tick> struck;
    for (Tick tick = next_beat; tick < until; tick += kTicksPerBeat)
      struck.push_back(tick);
    for (std::size_t idx = 0; idx < texture.size() && next_beat < until; ++idx) {
      if (idx != held)
        collectOnsets(texture[idx], next_beat, until - 1, &struck);
    }
    for (const Tick tick : struck) {
      const detail::PcMask chord = rule_helpers::chordPcsAt(plan, tick);
      if (chord != 0 && (chord & detail::pcBit(resolved_pitch % 12)) == 0)
        return false;
      int bass = static_cast<int>(resolved_pitch);
      for (std::size_t idx = 0; idx < texture.size(); ++idx) {
        const int pitch = idx == held ? -1 : soundingTexturePitch(texture[idx], tick);
        bass = pitch >= 0 ? std::min(bass, pitch) : bass;
      }
      for (std::size_t idx = 0; idx < texture.size(); ++idx) {
        const int pitch = idx == held ? -1 : soundingTexturePitch(texture[idx], tick);
        if (pitch >= 0 &&
            !rule_helpers::isBassSensitiveConsonance(
                resolved_pitch, static_cast<std::uint8_t>(pitch), static_cast<std::uint8_t>(bass)))
          return false;
      }
    }
    return true;
  };
  const auto moves_cleanly = [&](Tick onset) {
    HeldToneFigure figure;
    figure.preparation_tick = pattern->preparation_tick;
    figure.suspension_tick = pattern->suspension_tick;
    figure.resolution_tick = pattern->resolution_tick;
    figure.end_tick = onset;
    figure.held_pitch = pattern->suspension_pitch;
    figure.resolution_pitch = resolved_pitch;
    HeldToneFigure uncovered;
    uncovered.preparation_tick = onset;
    uncovered.end_tick = latest;
    for (std::size_t idx = 0; idx < texture.size(); ++idx) {
      if (idx == held)
        continue;
      const MotionFaults into_resumption = heldFaults(line, texture[idx], figure);
      if (into_resumption.lower_bound(next_beat) != into_resumption.end() ||
          !writtenFaults(line, texture[idx], uncovered).empty())
        return false;
    }
    return true;
  };

  // A resolution tone struck again before the last onset is read as the hold it replaces.
  const auto repeats_cleanly = [&](Tick onset) {
    const MaterialNote* tone = toneAt(line, onset);
    return onset >= latest || tone == nullptr || tone->pitch != resolved_pitch ||
           spelled_cleanly(std::min(tone->start_tick + tone->duration, latest));
  };

  // From `onset` to its first onset at two beats or later the line neither stops nor crosses.
  const auto carries_on = [&](Tick onset) {
    Tick tick = onset;
    while (tick < latest) {
      const MaterialNote* tone = toneAt(line, tick);
      if (tone == nullptr)
        return false;
      const Tick note_end = tone->start_tick + tone->duration;
      for (std::size_t idx = 0; idx < texture.size(); ++idx) {
        const TextureVoice& other = texture[idx];
        if (idx != held &&
            soundsAny(other, tick, std::min(note_end, latest), [&](std::uint8_t other_pitch) {
              return other.voice < line.voice ? other_pitch < tone->pitch
                                              : other_pitch > tone->pitch;
            }))
          return false;
      }
      tick = note_end;
    }
    return true;
  };

  // Whether the way on from `onset` reads as one line from the resolution to the last onset.
  const auto reads_as_a_line = [&](Tick onset) {
    if (onset % kTicksPerBeat != 0) {
      const auto pitch = static_cast<std::uint8_t>(soundingTexturePitch(line, onset));
      int bass = -1;
      for (std::size_t idx = 0; idx < texture.size(); ++idx) {
        const int other = idx == held ? -1 : soundingTexturePitch(texture[idx], onset);
        if (other >= 0 && (bass < 0 || other < bass))
          bass = other;
      }
      if (bass >= 0 && !rule_helpers::isConsonantAboveBass(pitch, static_cast<std::uint8_t>(bass)))
        return false;
    }
    if (!(onset == latest && line_ends) &&
        isLeadingToneOverDominant(plan, pattern->resolution_tick, resolved_pitch) &&
        soundingTexturePitch(line, onset) != resolved_pitch + 1)
      return false;
    auto before = resolved_pitch;
    for (auto next = std::lower_bound(onsets.begin(), onsets.end(), onset); next != onsets.end();
         ++next) {
      const auto pitch = static_cast<std::uint8_t>(soundingTexturePitch(line, *next));
      if (std::abs(pitch - before) > interval::kOctave ||
          rule_helpers::isForbiddenMelodicLeap(before, pitch, plan, pattern->resolution_tick,
                                               *next))
        return false;
      before = pitch;
    }
    return leadingTonesRise(plan, line, onset, two_beats);
  };

  Tick release_tick = 0;
  for (const Tick onset : onsets) {
    if (!carries_on(onset) || !singable(onset) || !holds_cleanly(onset) ||
        !repeats_cleanly(onset) || !moves_cleanly(onset) ||
        (sung_through && !reads_as_a_line(onset)))
      continue;
    release_tick = onset;
    const int step = std::abs(soundingTexturePitch(line, onset) - static_cast<int>(resolved_pitch));
    if (step == 1 || step == 2)
      break;
  }
  if (release_tick != 0) {
    pattern->release_tick = release_tick;
    pattern->resume_tick = release_tick;
    return true;
  }

  const int reentry = soundingTexturePitch(line, two_beats);
  if (rest == RestOffer::kNone || reentry < 0 || !singable(two_beats))
    return false;
  const int worst_rank = rest == RestOffer::kHidden    ? kMotionRankHidden
                         : rest == RestOffer::kBattuta ? kMotionRankBattuta
                                                       : kMotionRankClean;
  for (std::size_t idx = 0; idx < texture.size(); ++idx) {
    if (idx == held)
      continue;
    const int other_now = soundingTexturePitch(texture[idx], two_beats);
    for (const Tick heard : {pattern->resolution_tick, next_beat - 1, two_beats - 1}) {
      if (perfectMotionRank(static_cast<int>(resolved_pitch), reentry,
                            soundingTexturePitch(texture[idx], heard), other_now) > worst_rank)
        return false;
    }
  }
  pattern->release_tick = next_beat;
  pattern->resume_tick = two_beats;
  return true;
}

}  // namespace bach::composer
