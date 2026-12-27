#include "composer/texture_helpers.h"

#include <algorithm>

#include "composer/bar_material.h"
#include "composer/chord_voicing.h"
#include "composer/countersubject_line.h"
#include "composer/leading_tone_exits.h"
#include "composer/material_pair_guard.h"
#include "composer/minor_material.h"
#include "composer/rule_helpers.h"
#include "core/pitch_utils.h"

namespace bach::composer {

int octaveOffsetForBand(const std::array<std::uint8_t, 16>& subject, int base_semis, int voice,
                        const std::array<int, 3>& band_lo, const std::array<int, 3>& band_hi) {
  if (voice < 0 || voice >= static_cast<int>(band_lo.size())) {
    return 0;
  }
  int lo = 127;
  int hi = 0;
  for (std::uint8_t pitch : subject) {
    lo = std::min(lo, static_cast<int>(pitch) + base_semis);
    hi = std::max(hi, static_cast<int>(pitch) + base_semis);
  }
  int offset = 0;
  while (hi + offset > band_hi[static_cast<std::size_t>(voice)]) {
    offset -= 12;
  }
  while (lo + offset < band_lo[static_cast<std::size_t>(voice)] &&
         hi + offset + 12 <= band_hi[static_cast<std::size_t>(voice)]) {
    offset += 12;
  }
  return offset;
}

int nearestOctaveOffsetForBand(const std::array<std::uint8_t, 16>& line, int voice,
                               const std::array<int, 3>& band_lo,
                               const std::array<int, 3>& band_hi) {
  const int offset = octaveOffsetForBand(line, /*base_semis=*/0, voice, band_lo, band_hi);
  if (voice <= 0 || voice >= static_cast<int>(band_lo.size())) {
    return offset;
  }
  const auto [lowest, highest] = std::minmax_element(line.begin(), line.end());
  const int raised_top = static_cast<int>(*highest) + offset + 12;
  const int below = band_lo[static_cast<std::size_t>(voice)] - (static_cast<int>(*lowest) + offset);
  const int above = raised_top - band_hi[static_cast<std::size_t>(voice)];
  const bool clears_voice_above = raised_top <= band_lo[static_cast<std::size_t>(voice) - 1];
  return below > 0 && above < below && clears_voice_above ? offset + 12 : offset;
}

bool shouldUseTonalAnswer(const std::array<std::uint8_t, 16>& subject, std::uint8_t tonic_pc) {
  const std::uint8_t tonic = static_cast<std::uint8_t>(tonic_pc % 12);
  const std::uint8_t dominant = static_cast<std::uint8_t>((tonic + 7) % 12);
  const std::uint8_t first = static_cast<std::uint8_t>(subject[0] % 12);
  if (first == dominant) {
    return true;
  }
  if (first != tonic) {
    return false;
  }
  for (int i = 1; i < 4; ++i) {
    if (subject[static_cast<std::size_t>(i)] % 12 == dominant) {
      return true;
    }
  }
  return false;
}

std::vector<detail::ChordSpec> buildRepeatingChordPlan(int total_bars, detail::Mode mode,
                                                       int harmony_index) {
  const auto& patterns =
      mode == detail::Mode::Minor ? detail::kHarmonyPatternsMinor : detail::kHarmonyPatterns;
  std::vector<detail::ChordSpec> plan;
  plan.reserve(static_cast<std::size_t>(total_bars));
  for (int bar = 0; bar < total_bars; ++bar) {
    const auto& pattern = patterns[static_cast<std::size_t>((harmony_index + bar / 4) % 4)];
    plan.push_back(pattern[static_cast<std::size_t>(bar % 4)]);
  }
  return plan;
}

void markDominantSevenths(std::vector<detail::ChordSpec>& plan,
                          const std::vector<int>& triad_only_bars, detail::Mode mode, bool cyclic) {
  const std::size_t last = cyclic ? plan.size() : (plan.empty() ? 0 : plan.size() - 1);
  for (std::size_t bar = 0; bar < last; ++bar) {
    if (plan[bar].minor)
      continue;
    if (std::find(triad_only_bars.begin(), triad_only_bars.end(), static_cast<int>(bar)) !=
        triad_only_bars.end())
      continue;
    const std::size_t next = (bar + 1) % plan.size();
    const int resolution = (plan[bar].root_pc + 5) % 12;
    if (plan[next].root_pc % 12 != resolution)
      continue;
    if (!detail::inScale(detail::chordSeventhPc(plan[bar]), mode))
      continue;
    plan[bar].seventh = true;
  }
}

bool installSuspensionCarrier(Material& material, VoicePlan& voice_plan,
                              const SuspensionPattern& pattern) {
  if (pattern.preparation_tick >= pattern.suspension_tick ||
      pattern.suspension_tick >= pattern.resolution_tick ||
      pattern.resolution_tick >= pattern.release_tick || pattern.release_tick > pattern.resume_tick)
    return false;
  const Tick carrier_end = pattern.resume_tick;
  std::size_t containing = voice_plan.spans.size();
  SpanId next_id = 0;
  for (std::size_t i = 0; i < voice_plan.spans.size(); ++i) {
    const Span& span = voice_plan.spans[i];
    if (span.id != kInvalidSpanId)
      next_id = std::max(next_id, static_cast<SpanId>(span.id + 1));
    if (span.voice == pattern.voice && span.start_tick <= pattern.preparation_tick &&
        span.end_tick >= carrier_end && span.intent != VoiceIntent::SuspensionCarrier) {
      containing = i;
    }
  }
  if (containing == voice_plan.spans.size())
    return false;

  const Span original = voice_plan.spans[containing];
  std::vector<Span> replacement;
  replacement.reserve(3);
  if (original.start_tick < pattern.preparation_tick) {
    Span before = original;
    before.end_tick = pattern.preparation_tick;
    replacement.push_back(before);
  }
  Span suspension = original;
  suspension.id = replacement.empty() ? original.id : next_id++;
  suspension.start_tick = pattern.preparation_tick;
  suspension.end_tick = carrier_end;
  suspension.intent = VoiceIntent::SuspensionCarrier;
  replacement.push_back(suspension);
  if (carrier_end < original.end_tick) {
    Span after = original;
    after.id = next_id++;
    after.start_tick = carrier_end;
    replacement.push_back(after);
  }

  voice_plan.spans.erase(voice_plan.spans.begin() + static_cast<std::ptrdiff_t>(containing));
  voice_plan.spans.insert(voice_plan.spans.begin() + static_cast<std::ptrdiff_t>(containing),
                          replacement.begin(), replacement.end());
  material.suspension_patterns.push_back(pattern);
  return true;
}

int soundingMaterialPitch(const std::vector<MaterialNote>& notes, Tick tick) {
  int pitch = -1;
  Tick latest = 0;
  bool found = false;
  for (const auto& note : notes) {
    if (tick < note.start_tick || tick >= note.start_tick + note.duration)
      continue;
    if (!found || note.start_tick >= latest) {
      found = true;
      latest = note.start_tick;
      pitch = static_cast<int>(note.pitch);
    }
  }
  return pitch;
}

std::vector<MaterialNote> carriedTones(const std::vector<SuspensionPattern>& figures) {
  std::vector<MaterialNote> tones;
  for (const SuspensionPattern& figure : figures) {
    tones.push_back(materialNote(figure.preparation_tick,
                                 figure.resolution_tick - figure.preparation_tick,
                                 static_cast<int>(figure.suspension_pitch)));
    tones.push_back(materialNote(figure.resolution_tick,
                                 figure.release_tick - figure.resolution_tick,
                                 static_cast<int>(figure.resolution_pitch)));
  }
  return tones;
}

int soundingTopPitch(const std::vector<MaterialNote>& carried,
                     const std::vector<MaterialNote>& figuration, Tick tick) {
  const int pitch = soundingMaterialPitch(carried, tick);
  return pitch >= 0 ? pitch : soundingMaterialPitch(figuration, tick);
}

bool designUpperSuspension(SuspensionType type, Tick preparation_tick, Tick suspension_tick,
                           Tick resolution_tick, VoiceId voice, std::uint8_t bass_at_preparation,
                           std::uint8_t bass_at_suspension, std::uint8_t bass_at_resolution,
                           std::uint8_t upper_at_preparation, std::uint8_t upper_at_suspension,
                           std::uint8_t upper_at_resolution, int band_lo, int band_hi,
                           detail::Mode mode, SuspensionPattern* pattern,
                           const detail::ChordSpec* resolution_chord,
                           const detail::ChordSpec* preparation_chord,
                           bool allow_prepared_seventh) {
  if (pattern == nullptr || type == SuspensionType::Sus2_3 || preparation_tick >= suspension_tick ||
      suspension_tick >= resolution_tick || bass_at_preparation == 0 || bass_at_suspension == 0 ||
      bass_at_resolution == 0 || upper_at_preparation == 0 || upper_at_suspension == 0 ||
      upper_at_resolution == 0 || bass_at_preparation > 127 || bass_at_suspension > 127 ||
      bass_at_resolution > 127 || upper_at_preparation > 127 || upper_at_suspension > 127 ||
      upper_at_resolution > 127)
    return false;
  auto intervalClass = [](int upper, int bass) { return ((upper - bass) % 12 + 12) % 12; };
  for (int suspended = band_hi; suspended >= band_lo; --suspended) {
    if (!detail::inScale(suspended, mode, resolution_chord) ||
        (preparation_chord != nullptr && !detail::inScale(suspended, mode, preparation_chord)))
      continue;
    const bool prepared_seventh =
        allow_prepared_seventh && preparation_chord != nullptr &&
        ((suspended % 12) + 12) % 12 ==
            detail::chordSeventhPc(
                detail::ChordSpec{preparation_chord->root_pc, preparation_chord->minor, true});
    if (!prepared_seventh && !rule_helpers::isConsonantAboveBass(
                                 static_cast<std::uint8_t>(suspended), bass_at_preparation))
      continue;
    if (!isConsonantPair(suspended, upper_at_preparation) ||
        !isConsonantPair(suspended, upper_at_suspension))
      continue;
    for (int step = 1; step <= 2; ++step) {
      const int resolution = suspended - step;
      if (resolution < band_lo || !detail::inScale(resolution, mode, resolution_chord))
        continue;
      if (!isConsonantPair(resolution, upper_at_resolution))
        continue;
      const int sus_ic = intervalClass(suspended, bass_at_suspension);
      const int res_ic = intervalClass(resolution, bass_at_resolution);
      bool matches = false;
      switch (type) {
        case SuspensionType::Sus4_3:
          matches = sus_ic == 5 && (res_ic == 3 || res_ic == 4);
          break;
        case SuspensionType::Sus7_6:
          matches = (sus_ic == 10 || sus_ic == 11) && (res_ic == 8 || res_ic == 9);
          break;
        case SuspensionType::Sus9_8:
          matches = (sus_ic == 1 || sus_ic == 2) && res_ic == 0;
          break;
        case SuspensionType::Sus2_3:
          break;
      }
      if (!matches)
        continue;
      pattern->type = type;
      pattern->preparation_tick = preparation_tick;
      pattern->suspension_tick = suspension_tick;
      pattern->resolution_tick = resolution_tick;
      pattern->preparation_pitch = static_cast<std::uint8_t>(suspended);
      pattern->suspension_pitch = static_cast<std::uint8_t>(suspended);
      pattern->resolution_pitch = static_cast<std::uint8_t>(resolution);
      pattern->voice = voice;
      return true;
    }
  }
  return false;
}

void ThemeToneRegistry::index(std::size_t idx) {
  const ThemeTone& tone = tones_[idx];
  if (tone.voice >= voices_.size())
    voices_.resize(static_cast<std::size_t>(tone.voice) + 1);
  VoiceTones& line = voices_[tone.voice];
  line.longest = std::max(line.longest, tone.duration);
  const auto place = std::upper_bound(
      line.by_onset.begin(), line.by_onset.end(), idx, [&](std::size_t added, std::size_t placed) {
        return tones_[added].tick < tones_[placed].tick ||
               (tones_[added].tick == tones_[placed].tick && added < placed);
      });
  line.by_onset.insert(place, idx);
}

const ThemeToneRegistry::VoiceTones* ThemeToneRegistry::tonesOf(VoiceId voice) const {
  return voice < voices_.size() ? &voices_[voice] : nullptr;
}

std::size_t ThemeToneRegistry::firstFrom(const VoiceTones& line, Tick tick) const {
  const auto place =
      std::lower_bound(line.by_onset.begin(), line.by_onset.end(), tick,
                       [&](std::size_t idx, Tick from) { return tones_[idx].tick < from; });
  return static_cast<std::size_t>(place - line.by_onset.begin());
}

const ThemeToneRegistry::ThemeTone* ThemeToneRegistry::lastBefore(const VoiceTones& line,
                                                                  Tick tick) const {
  const std::size_t end = firstFrom(line, tick);
  if (end == 0)
    return nullptr;
  return &tones_[line.by_onset[firstFrom(line, tones_[line.by_onset[end - 1]].tick)]];
}

void ThemeToneRegistry::record(Tick tick, VoiceId voice, int pitch, Tick duration) {
  tones_.push_back(ThemeTone{tick, duration, voice, pitch});
  index(tones_.size() - 1);
}

void ThemeToneRegistry::replaceTone(VoiceId voice, Tick tick, const std::vector<NoteEvent>& tones) {
  const VoiceTones* line = tonesOf(voice);
  if (line == nullptr || tones.empty())
    return;
  const std::size_t place = firstFrom(*line, tick);
  if (place == line->by_onset.size() || tones_[line->by_onset[place]].tick != tick)
    return;
  const std::size_t struck = line->by_onset[place];
  std::vector<std::size_t>& by_onset = voices_[voice].by_onset;
  by_onset.erase(by_onset.begin() + static_cast<std::ptrdiff_t>(place));
  tones_[struck] = ThemeTone{tones.front().start_tick, tones.front().duration, voice,
                             static_cast<int>(tones.front().pitch)};
  index(struck);
  for (std::size_t idx = 1; idx < tones.size(); ++idx)
    record(tones[idx].start_tick, voice, static_cast<int>(tones[idx].pitch), tones[idx].duration);
}

int ThemeToneRegistry::soundingPitchInVoice(VoiceId voice, Tick tick) const {
  const VoiceTones* line = tonesOf(voice);
  if (line == nullptr)
    return -1;
  const ThemeTone* latest = nullptr;
  std::size_t pos = firstFrom(*line, tick);
  while (pos < line->by_onset.size() && tones_[line->by_onset[pos]].tick == tick)
    ++pos;
  while (pos-- > 0) {
    const ThemeTone& tone = tones_[line->by_onset[pos]];
    if (tick - tone.tick >= line->longest || (latest != nullptr && tone.tick != latest->tick))
      break;
    if (tick - tone.tick < tone.duration)
      latest = &tone;  // on a shared onset the first recorded is met last.
  }
  return latest == nullptr ? -1 : latest->pitch;
}

int ThemeToneRegistry::onsetPitchBefore(VoiceId voice, Tick tick) const {
  const VoiceTones* line = tonesOf(voice);
  const ThemeTone* last = line == nullptr ? nullptr : lastBefore(*line, tick);
  return last == nullptr ? -1 : last->pitch;
}

void ThemeToneRegistry::pitchRangeDuring(VoiceId voice, Tick start, Tick end, int& out_lowest,
                                         int& out_highest) const {
  out_lowest = -1;
  out_highest = -1;
  const VoiceTones* line = tonesOf(voice);
  if (line == nullptr)
    return;
  for (std::size_t pos = firstFrom(*line, end); pos-- > 0;) {
    const ThemeTone& tone = tones_[line->by_onset[pos]];
    if (tone.tick + line->longest <= start)
      break;
    if (tone.tick + tone.duration <= start)
      continue;
    out_lowest = out_lowest < 0 ? tone.pitch : std::min(out_lowest, tone.pitch);
    out_highest = std::max(out_highest, tone.pitch);
  }
}

void ThemeToneRegistry::pitchRangeAt(Tick tick, VoiceId first, VoiceId end, int& out_lowest,
                                     int& out_highest) const {
  out_lowest = -1;
  out_highest = -1;
  for (VoiceId voice = first; voice < end; ++voice) {
    int lowest = -1;
    int highest = -1;
    pitchRangeDuring(voice, tick, tick + 1, lowest, highest);
    if (lowest < 0)
      continue;
    out_lowest = out_lowest < 0 ? lowest : std::min(out_lowest, lowest);
    out_highest = std::max(out_highest, highest);
  }
}

void ThemeToneRegistry::concurrentThemePitches(Tick tick, VoiceId voice,
                                               std::vector<int>& out_pitches) const {
  // Collected as indices first: the pitches are handed out in the order they were recorded.
  out_pitches.clear();
  for (std::size_t other = 0; other < voices_.size(); ++other) {
    if (other == voice)
      continue;
    const VoiceTones& line = voices_[other];
    std::size_t pos = firstFrom(line, tick);
    while (pos < line.by_onset.size() && tones_[line.by_onset[pos]].tick == tick)
      ++pos;
    while (pos-- > 0) {
      const ThemeTone& tone = tones_[line.by_onset[pos]];
      if (tick - tone.tick >= line.longest)
        break;
      if (tick - tone.tick < tone.duration)
        out_pitches.push_back(static_cast<int>(line.by_onset[pos]));
    }
  }
  std::sort(out_pitches.begin(), out_pitches.end());
  for (int& entry : out_pitches)
    entry = tones_[static_cast<std::size_t>(entry)].pitch;
}

void ThemeToneRegistry::concurrentMotions(Tick prev_tick, Tick tick, VoiceId voice,
                                          VoiceId num_voices,
                                          std::vector<ConcurrentMotion>& out_motions) const {
  out_motions.clear();
  for (VoiceId other = 0; other < num_voices; ++other) {
    if (other == voice) {
      continue;
    }
    const int curr = soundingPitchInVoice(other, tick);
    if (curr < 0) {
      continue;
    }
    // A wrapped prev_tick (tick < kSixteenth) matches no tone and reads as -1.
    const int prev = soundingPitchInVoice(other, prev_tick);
    out_motions.push_back(ConcurrentMotion{other, prev, curr});
  }
}

void ThemeToneRegistry::arrivalMotions(Tick tick, VoiceId voice, VoiceId num_voices,
                                       std::vector<ConcurrentMotion>& out_motions) const {
  concurrentMotions(tick - kSixteenth, tick, voice, num_voices, out_motions);
}

void ThemeToneRegistry::motionsIntoOnset(Tick tick, VoiceId voice, VoiceId num_voices,
                                         std::vector<ConcurrentMotion>& out_motions) const {
  // A wrapped tick - 1 (tick == 0) matches no tone and reads as -1.
  concurrentMotions(tick - 1, tick, voice, num_voices, out_motions);
}

void ThemeToneRegistry::hearAcrossRests(Tick tick, Tick longest_rest,
                                        std::vector<ConcurrentMotion>& motions) const {
  for (ConcurrentMotion& motion : motions) {
    if (motion.prev >= 0)
      continue;
    int lowest = -1;
    int highest = -1;
    pitchRangeDuring(motion.voice, tick - std::min(tick, longest_rest), tick, lowest, highest);
    if (highest >= 0)
      motion.prev = onsetPitchBefore(motion.voice, tick);
  }
}

void ThemeToneRegistry::tonesHeardAgainst(Tick onset, Tick duration, VoiceId voice,
                                          VoiceId num_voices,
                                          std::vector<HeardTone>& out_heard) const {
  out_heard.clear();
  const VoiceTones* own_line = tonesOf(voice);
  const ThemeTone* own = own_line == nullptr ? nullptr : lastBefore(*own_line, onset);
  for (VoiceId other = 0; other < num_voices; ++other) {
    const VoiceTones* line = other == voice ? nullptr : tonesOf(other);
    if (line == nullptr)
      continue;
    // Collected as indices first: the tones are handed out in the order they were recorded.
    const std::size_t begin = out_heard.size();
    const auto hear = [&](std::size_t idx) {
      out_heard.push_back(HeardTone{static_cast<int>(idx), /*judged_at=*/0});
    };
    const std::size_t first = firstFrom(*line, onset);
    for (std::size_t pos = first; pos < line->by_onset.size(); ++pos) {
      if (tones_[line->by_onset[pos]].tick > onset + duration)
        break;
      hear(line->by_onset[pos]);
    }
    const ThemeTone* last = lastBefore(*line, onset);
    const bool last_released = last != nullptr && last->tick + last->duration <= onset;
    if (last_released && (own == nullptr || own->tick <= last->tick))
      hear(static_cast<std::size_t>(last - tones_.data()));
    for (std::size_t pos = first; pos-- > 0;) {
      const ThemeTone& tone = tones_[line->by_onset[pos]];
      if (tone.tick + line->longest <= onset)
        break;
      if (tone.tick + tone.duration > onset)
        hear(line->by_onset[pos]);
    }
    std::sort(
        out_heard.begin() + static_cast<std::ptrdiff_t>(begin), out_heard.end(),
        [](const HeardTone& left, const HeardTone& right) { return left.pitch < right.pitch; });
    for (std::size_t slot = begin; slot < out_heard.size(); ++slot) {
      const ThemeTone& tone = tones_[static_cast<std::size_t>(out_heard[slot].pitch)];
      out_heard[slot] = HeardTone{tone.pitch, std::max(tone.tick, onset)};
    }
  }
}

bool formsCrossRelation(int pitch, const std::vector<HeardTone>& heard, const HarmonicPlan& plan) {
  return std::any_of(heard.begin(), heard.end(), [&](const HeardTone& tone) {
    const KeyContext key = localKeyAt(plan, tone.judged_at);
    return rule_helpers::isCrossRelationPc(static_cast<std::uint8_t>(pitch % 12),
                                           static_cast<std::uint8_t>(tone.pitch % 12), key.tonic_pc,
                                           key.is_minor);
  });
}

bool isAwkwardLeap(int from, int onto) {
  const int leap = std::abs(onto - from);
  return leap == 6 || leap == 10 || leap == 11 || leap > 12;
}

void appendScoredCountersubject(const std::vector<MaterialNote>& source, VoiceId voice, Tick start,
                                Tick end, int band_lo, int band_hi, detail::Mode mode,
                                std::vector<MaterialNote>& destination, ThemeToneRegistry& registry,
                                const HarmonicPlan* harmony, bool avoid_battuta,
                                bool source_is_lowest, LeadingToneExits* exits) {
  struct Anchor {
    Tick tick = 0;
    Tick duration = 0;
    int pitch = 0;
  };
  // The key the line is spelled in at a tick: the plan's local key and chord,
  // plus the source tone sounding there, so the line never inflects a letter
  // the entry it accompanies spells the other way.
  struct Spelling {
    int tonic_pc = 0;
    detail::Mode mode = detail::Mode::Major;
    detail::PcMask chord_pcs = 0;
  };
  const auto spelling_at = [&](Tick tick) {
    Spelling spelling;
    spelling.mode = mode;
    if (harmony != nullptr) {
      const rule_helpers::KeyContext key = rule_helpers::keyAt(*harmony, tick);
      spelling.tonic_pc = key.tonic_pc;
      spelling.mode = key.is_minor ? detail::Mode::Minor : detail::Mode::Major;
      spelling.chord_pcs = rule_helpers::chordPcsAt(*harmony, tick);
    }
    spelling.chord_pcs = detail::withSoundingTone(
        spelling.chord_pcs, soundingMaterialPitch(source, tick), spelling.tonic_pc, spelling.mode);
    return spelling;
  };
  // Whatever key the plan declares, the line never sounds the other inflection
  // of a letter the source tone is spelling at that moment.
  const auto in_scale_at = [&](int pitch, Tick tick) {
    const Spelling spelling = spelling_at(tick);
    const int sounding = soundingMaterialPitch(source, tick);
    const auto letter = [&](int midi) {
      return detail::diatonicLetter(midi % 12 + 60, spelling.tonic_pc, spelling.mode) % 7;
    };
    if (sounding >= 0 && sounding % 12 != pitch % 12 && letter(sounding) == letter(pitch))
      return false;
    return detail::inSpelledScale(pitch, spelling.tonic_pc, spelling.mode, spelling.chord_pcs);
  };
  const auto walk_at = [&](int pitch, int steps, Tick tick) {
    const Spelling spelling = spelling_at(tick);
    for (int step = 0; step < std::abs(steps); ++step)
      pitch = detail::spelledScaleStep(pitch, steps, spelling.tonic_pc, spelling.mode,
                                       spelling.chord_pcs);
    return pitch;
  };

  const int center = (band_lo + band_hi) / 2;
  std::vector<Anchor> anchors;
  int previous_counter = -1;
  int previous_source = -1;
  int repeat_run = 1;
  for (const MaterialNote& note : source) {
    if (note.start_tick < start || note.start_tick >= end) {
      continue;
    }
    const int source_pitch = static_cast<int>(note.pitch);
    const int source_direction =
        previous_source < 0
            ? 0
            : (source_pitch > previous_source ? 1 : (source_pitch < previous_source ? -1 : 0));
    const int target = previous_counter < 0 ? center : previous_counter;
    int best_pitch = -1;
    int best_score = 1 << 30;
    for (int pitch = band_lo; pitch <= band_hi; ++pitch) {
      if (!in_scale_at(pitch, note.start_tick)) {
        continue;
      }
      const bool consonant = isConsonantIc(pitch - source_pitch);
      const int counter_direction =
          previous_counter < 0
              ? 0
              : (pitch > previous_counter ? 1 : (pitch < previous_counter ? -1 : 0));
      const bool similar = source_direction != 0 && counter_direction == source_direction;
      const int interval_class = std::abs(pitch - source_pitch) % 12;
      const bool perfect_arrival = interval_class == 0 || interval_class == 7;
      const bool repeats_previous = pitch == previous_counter;
      int score = std::abs(pitch - target);
      if (!consonant) {
        score += 10000;
      }
      // A fourth is consonant between upper voices and a dissonance over the
      // bass. When nothing sounds under the source, the source IS the bass, so
      // the fourth this line would leave above it is a second inversion the ear
      // waits on. Ranked at half the dissonance charge: enough that any
      // consonance in the band wins, not so much that the line leaps out of its
      // own shape when the band offers none.
      if (source_is_lowest && interval_class == 5) {
        score += 5000;
      }
      if (similar && perfect_arrival) {
        score += 4000;
      } else if (similar) {
        score += 200;
      }
      // Ottava battuta: contrary motion into an octave the pair was not on,
      // this line leaping DOWN into it. Charged in the same units as the
      // melodic distance above rather than as a veto -- the alternative is a
      // WIDER leap in the same direction, and a term large enough to always win
      // would buy the arrival at any leap at all. A third's worth of extra
      // distance is the price the line pays; past that the battuta is the
      // better note.
      if (avoid_battuta && formsBattuta(previous_counter, pitch, previous_source, source_pitch)) {
        score += 4;
      }
      if (repeats_previous && source_direction != 0) {
        score += 300;
      }
      if (repeats_previous && repeat_run >= 4) {
        score += 100000;
      }
      if (score < best_score) {
        best_score = score;
        best_pitch = pitch;
      }
    }
    const int pitch = best_pitch >= 0 ? best_pitch : std::clamp(target, band_lo, band_hi);
    repeat_run = pitch == previous_counter ? repeat_run + 1 : 1;
    anchors.push_back({note.start_tick, note.duration, pitch});
    previous_counter = pitch;
    previous_source = source_pitch;
  }

  // Span seam. The repair below returns its argument untouched while there is no
  // emitted predecessor, so with the line started at -1 the one anchor left
  // unjudged is the span's FIRST -- and that is the seam arrival, the onset where
  // this voice and the entry it accompanies both move at once. Seeded from what
  // this voice sounds a sixteenth before the span, the motion the pass could
  // never see becomes the first one it judges.
  int previous_emitted = -1;
  constexpr Tick kSeamLookback = kTicksPerBeat / 4;  // one sixteenth.
  if (start >= kSeamLookback) {
    const int seam_pitch = registry.soundingPitchInVoice(voice, start - kSeamLookback);
    if (seam_pitch >= 0) {
      previous_emitted = seam_pitch;
    }
  }
  // Realization-time repair, and the only place in this function that reads the
  // tone actually emitted. Pass 1 scores one anchor per source note, so a beat
  // realized as four sixteenths hands the next anchor a predecessor the scorer
  // never saw -- the pair that ships is not the pair that was judged, and a
  // sixteenth returning from an arpeggio can leap into an octave the anchor it
  // was derived from approached by step.
  //
  // The faults are ranked, never pooled: a candidate that sounds a true
  // parallel is refused however clean it is of anything else, the contrary
  // repeat of a perfect class only chooses among the parallel-free candidates,
  // and the battuta among those clear of both. A repair never takes a tone that
  // ranks worse than the one it replaces, so when nothing ranks better the
  // proposed tone stands.
  // `onto` is the tone after, read where the line follows one an exit has moved.
  auto refineAgainstEmitted = [&](int proposed, Tick tick, int onto = -1) {
    if (previous_emitted < 0)
      return proposed;
    // The other voices are read at the union onset just before this one, not at
    // this line's own previous attack: under a held counter tone the entry may
    // move several times, and only its last tone is paired with the arrival.
    std::vector<ConcurrentMotion> motions;
    unionOnsetMotions(registry, tick, voice, /*num_voices=*/3, motions);
    const auto fault_rank = [&](int candidate) {
      switch (worstPairFault(previous_emitted, candidate, motions)) {
        case PairFault::kStrict:
          return 3;
        case PairFault::kAntiParallel:
          return 2;
        case PairFault::kBattuta:
          return 1;
        case PairFault::kHidden:
        case PairFault::kNone:
          break;
      }
      return 0;
    };
    const int proposed_rank = fault_rank(proposed);
    if (proposed_rank == 0)
      return proposed;

    std::vector<int> sounding;
    registry.concurrentThemePitches(tick, voice, sounding);
    const auto consonant_here = [&](int candidate) {
      return std::all_of(sounding.begin(), sounding.end(),
                         [&](int other) { return isConsonantIc(candidate - other); });
    };
    // Cleanest rank first, nearest first within it, so a repair moves the line
    // as little as the fault allows.
    for (int accept = 0; accept < proposed_rank; ++accept) {
      for (int degrees = 1; degrees <= 4; ++degrees) {
        std::array<int, 2> nearest{walk_at(proposed, degrees, tick),
                                   walk_at(proposed, -degrees, tick)};
        if (onto >= 0 && isAwkwardLeap(nearest[0], onto) && !isAwkwardLeap(nearest[1], onto))
          std::swap(nearest[0], nearest[1]);
        for (const int candidate : nearest) {
          if (candidate < band_lo || candidate > band_hi || fault_rank(candidate) > accept)
            continue;
          if (consonant_here(candidate))
            return candidate;
        }
      }
    }
    if (proposed_rank < 3)
      return proposed;
    // No consonant repair exists for a true parallel: a passing dissonance or
    // holding the previous tone is the smaller fault.
    MaterialPairChooser chooser(previous_emitted, motions);
    chooser.offer(proposed, 0);
    for (int degrees = 1; degrees <= 4; ++degrees) {
      for (int candidate : {walk_at(proposed, degrees, tick), walk_at(proposed, -degrees, tick)}) {
        if (candidate >= band_lo && candidate <= band_hi)
          chooser.offer(candidate, (consonant_here(candidate) ? 0 : 8) + degrees);
      }
    }
    chooser.offer(previous_emitted, consonant_here(previous_emitted) ? 5 : 13);
    return chooser.best();
  };

  const bool follows_moved_line =
      exits != nullptr &&
      std::any_of(exits->moved.begin(), exits->moved.end(), [&](const VoiceStretch& moved) {
        return moved.voice == voice && moved.end == start;
      });
  std::vector<MaterialNote> line;
  for (std::size_t index = 0; index < anchors.size(); ++index) {
    const Anchor& anchor = anchors[index];
    const bool has_next = index + 1 < anchors.size();
    const int figure = static_cast<int>((anchor.tick / kTicksPerBeat) % 3);
    if (anchor.duration != kTicksPerBeat || !has_next || figure == 0) {
      const bool follows_exit = index == 0 && has_next && follows_moved_line;
      const int pitch = refineAgainstEmitted(anchor.pitch, anchor.tick,
                                             follows_exit ? anchors[index + 1].pitch : -1);
      line.push_back({anchor.tick, anchor.duration, static_cast<std::uint8_t>(pitch)});
      previous_emitted = pitch;
      continue;
    }

    const Tick sixteenth = kTicksPerBeat / 4;
    std::array<int, 4> pitches{anchor.pitch, anchor.pitch, anchor.pitch, anchor.pitch};
    // A run needs somewhere to run to. Three sixteenths fill the beat, so the
    // next anchor has to stand at least three scale steps off for the walk to
    // arrive on it; nearer than that the walk reaches its target inside the beat
    // and can only fill the rest by turning back onto the tone it just left -- a
    // beat of a-b-a-b, which is a shake rather than a line, and the shape a
    // stepwise counter-line would take on almost every beat. Where the run has
    // no room the beat states the chord instead, which is the same figure the
    // rotation already offers and needs no shape of its own.
    const int run_target = anchors[index + 1].pitch;
    const int toward = run_target >= anchor.pitch ? 1 : -1;
    const int reach = walk_at(anchor.pitch, 3 * toward, anchor.tick);
    const bool has_room = toward > 0 ? run_target >= reach : run_target <= reach;
    if (figure == 1) {
      if (has_room) {
        int current = anchor.pitch;
        for (int slot = 1; slot < 4; ++slot) {
          current = walk_at(current, toward, anchor.tick + static_cast<Tick>(slot) * sixteenth);
          pitches[static_cast<std::size_t>(slot)] = std::clamp(current, band_lo, band_hi);
        }
      } else {
        // No room to run: the beat takes its neighbour on the far side from the
        // next anchor, returns, and steps toward it -- the ordinary
        // written-out neighbour figure. It leaves moving toward what follows
        // instead of away from it, and it is the only stepwise filling of this
        // beat that does not raise the contrary repeat: a beat of leaps here
        // arrives on perfect intervals against the entry it accompanies, and a
        // beat that crosses over its own tone reaches them by contrary motion.
        const int away = walk_at(anchor.pitch, -toward, anchor.tick + sixteenth);
        const int into = walk_at(anchor.pitch, toward, anchor.tick + 3 * sixteenth);
        pitches = {anchor.pitch, std::clamp(away, band_lo, band_hi), anchor.pitch,
                   std::clamp(into, band_lo, band_hi)};
      }
    } else {
      const int direction = anchor.pitch + 7 <= band_hi ? 1 : -1;
      const int third = walk_at(anchor.pitch, 2 * direction, anchor.tick + sixteenth);
      const int fifth = walk_at(anchor.pitch, 4 * direction, anchor.tick + 2 * sixteenth);
      pitches = {anchor.pitch, third, fifth, third};
    }
    for (int slot = 0; slot < 4; ++slot) {
      const Tick tick = anchor.tick + static_cast<Tick>(slot) * sixteenth;
      const int pitch = refineAgainstEmitted(
          std::clamp(pitches[static_cast<std::size_t>(slot)], band_lo, band_hi), tick);
      line.push_back({tick, sixteenth, static_cast<std::uint8_t>(pitch)});
      previous_emitted = pitch;
    }
  }

  CountersubjectSetting setting;
  setting.source = &source;
  setting.voice = voice;
  setting.registry = &registry;
  setting.harmony = harmony;
  setting.mode = mode;
  setting.source_is_lowest = source_is_lowest;
  setting.exits = exits;
  const std::size_t moved_before = exits != nullptr ? exits->moved.size() : 0;
  settleCountersubjectLine(setting, line);
  // The voice may rest before the bar line its line runs to.
  for (std::size_t index = moved_before; exits != nullptr && index < exits->moved.size(); ++index)
    exits->moved[index].end = end;
  for (const MaterialNote& note : line) {
    destination.push_back(note);
    registry.record(note.start_tick, voice, static_cast<int>(note.pitch), note.duration);
  }
}

bool formsStrictPerfectParallel(int line_prev, int cand, int other_prev, int other_curr) {
  return isStrictParallelPerfect(line_prev, cand, other_prev, other_curr);
}

bool formsPerfectParallel(int line_prev, int cand, int other_prev, int other_curr) {
  if (line_prev < 0 || other_prev < 0 || other_curr < 0) {
    return false;  // need both voices' two onsets to judge motion.
  }
  if (cand >= other_curr)
    return isForbiddenPerfectMotion(line_prev, cand, other_prev, other_curr);
  return isForbiddenPerfectMotion(other_prev, other_curr, line_prev, cand);
}

bool formsAntiParallelPerfect(int line_prev, int cand, int other_prev, int other_curr) {
  if (line_prev < 0 || other_prev < 0 || other_curr < 0) {
    return false;  // need both voices' two onsets to judge motion.
  }
  // The predicate is symmetric in its two pairs, so this ordering matches the
  // sibling helpers rather than affecting the answer.
  if (cand >= other_curr)
    return isAntiParallelPerfectMotion(line_prev, cand, other_prev, other_curr);
  return isAntiParallelPerfectMotion(other_prev, other_curr, line_prev, cand);
}

bool formsBattuta(int line_prev, int cand, int other_prev, int other_curr) {
  if (line_prev < 0 || other_prev < 0 || other_curr < 0) {
    return false;  // need both voices' two onsets to judge motion.
  }
  // At an exact unison pitch names no upper line and the validator reads the pair in voice
  // order, which this predicate is not given, so either reading counts.
  if (cand == other_curr) {
    return isBattutaMotion(line_prev, cand, other_prev, other_curr) ||
           isBattutaMotion(other_prev, other_curr, line_prev, cand);
  }
  if (cand > other_curr)
    return isBattutaMotion(line_prev, cand, other_prev, other_curr);
  return isBattutaMotion(other_prev, other_curr, line_prev, cand);
}

int perfectMotionRank(int line_prev, int cand, int other_prev, int other_curr) {
  if (formsStrictPerfectParallel(line_prev, cand, other_prev, other_curr))
    return kMotionRankParallel;
  if (formsPerfectParallel(line_prev, cand, other_prev, other_curr))
    return kMotionRankHidden;
  if (formsAntiParallelPerfect(line_prev, cand, other_prev, other_curr))
    return kMotionRankAntiParallel;
  if (formsBattuta(line_prev, cand, other_prev, other_curr))
    return kMotionRankBattuta;
  return kMotionRankClean;
}

int worstPerfectMotionRank(int line_prev, int cand, const std::vector<ConcurrentMotion>& motions) {
  int worst = kMotionRankClean;
  for (const ConcurrentMotion& motion : motions) {
    worst = std::max(worst, perfectMotionRank(line_prev, cand, motion.prev, motion.curr));
    if (worst == kMotionRankParallel)
      break;
  }
  return worst;
}

int bestArrivalRankIntoPitchClass(int tone, int arrival_pc, int band_lo, int band_hi,
                                  const std::vector<ConcurrentMotion>& motions) {
  int best = -1;
  for (int pitch = band_lo; pitch <= band_hi; ++pitch) {
    if (((pitch - arrival_pc) % 12 + 12) % 12 != 0)
      continue;
    const int rank = worstPerfectMotionRank(tone, pitch, motions);
    best = best < 0 ? rank : std::min(best, rank);
  }
  return best < 0 ? kMotionRankClean : best;
}

bool isAugmentedStep(int from, int to, const HarmonicPlan& plan, Tick onset) {
  if (std::abs(to - from) % 12 == 6)
    return true;
  const KeyContext key = localKeyAt(plan, onset);
  return detail::isAugmentedSecondClass(from, to, key.tonic_pc,
                                        key.is_minor ? detail::Mode::Minor : detail::Mode::Major);
}

std::vector<int> lineRankFromLastTone(int last_tone, Tick onset, int band_lo, int band_hi,
                                      const std::vector<ConcurrentMotion>& motions,
                                      const HarmonicPlan& plan) {
  std::vector<int> ranks;
  if (last_tone < 0)
    return ranks;
  const auto against_any = [&](int cand, bool (*forms)(int, int, int, int)) {
    return std::any_of(motions.begin(), motions.end(), [&](const ConcurrentMotion& motion) {
      return forms(last_tone, cand, motion.prev, motion.curr);
    });
  };
  // formsPerfectParallel reads the line as the upper one at a unison; the other may be.
  const auto meets_by_leap = [](int line_prev, int cand, int other_prev, int other_curr) {
    return cand == other_curr && line_prev >= 0 && other_prev >= 0 &&
           isForbiddenPerfectMotion(other_prev, other_curr, line_prev, cand);
  };
  for (int pitch = band_lo; pitch <= band_hi; ++pitch) {
    int rank = 0;
    if (against_any(pitch, formsPerfectParallel) || against_any(pitch, meets_by_leap))
      rank = 3;
    else if (against_any(pitch, formsBattuta))
      rank = 1;
    else if (against_any(pitch, formsAntiParallelPerfect))
      rank = 2;
    if (isAugmentedStep(last_tone, pitch, plan, onset))
      rank += 4;
    ranks.push_back(rank);
  }
  return ranks;
}

namespace {

/// @brief Whether one dominant, minor, half-diminished, major or diminished seventh chord holds
///        every tone of `sounding`.
bool fitsSeventhChord(detail::PcMask sounding) {
  constexpr int kChords[][4] = {
      {0, 4, 7, 10}, {0, 3, 7, 10}, {0, 3, 6, 10}, {0, 4, 7, 11}, {0, 3, 6, 9}};
  for (int root = 0; root < 12; ++root) {
    for (const auto& chord : kChords) {
      detail::PcMask held = 0;
      for (const int step : chord)
        held = static_cast<detail::PcMask>(held | detail::pcBit(root + step));
      if ((sounding & ~held) == 0)
        return true;
    }
  }
  return false;
}

}  // namespace

bool strikesOutsideChord(int cand, int line_prev, const ConcurrentMotion* first,
                         const ConcurrentMotion* last) {
  if (cand == line_prev)
    return false;
  int lowest = cand;
  detail::PcMask sounding = detail::pcBit(cand);
  for (const ConcurrentMotion* motion = first; motion != last; ++motion) {
    if (motion->curr < 0)
      continue;
    lowest = std::min(lowest, motion->curr);
    sounding = static_cast<detail::PcMask>(sounding | detail::pcBit(motion->curr));
  }
  const bool strikes = std::any_of(first, last, [&](const ConcurrentMotion& motion) {
    return motion.curr >= 0 && motion.prev != motion.curr &&
           (cand == lowest || motion.curr == lowest) && !isConsonantIc(cand - motion.curr);
  });
  return strikes && !fitsSeventhChord(sounding);
}

bool chordKeepsSpelling(const HarmonicPlan& plan, Tick tick, int pitch, int bent,
                        const KeyContext& key) {
  const ChordEvent* chord = rule_helpers::chordAt(plan, tick);
  if (chord == nullptr) {
    return false;
  }
  std::size_t tone_count = 0;
  const auto tones = chordPitchClasses(*chord, &tone_count);
  const int pitch_class = ((pitch % 12) + 12) % 12;
  const int bent_class = ((bent % 12) + 12) % 12;
  for (std::size_t tone = 0; tone < tone_count; ++tone) {
    if (tones[tone] == pitch_class) {
      return true;  // the tone IS the harmony; its spelling outranks the scale.
    }
    if (tones[tone] == bent_class) {
      return false;  // the bend lands ON the harmony, which is where it belongs.
    }
  }
  for (std::size_t tone = 0; tone < tone_count; ++tone) {
    const int tone_class = tones[tone];
    if (inKey(tone_class, key)) {
      continue;
    }
    const int distance = ((tone_class - bent_class) % 12 + 12) % 12;
    if (distance == 1 || distance == 11) {
      return true;  // bending here would clash with the chord's own foreign tone.
    }
  }
  return false;
}

int consonantChordTone(const detail::ChordSpec& chord, int voice, int band_lo, int band_hi,
                       int target, const std::vector<int>& theme_pitches, int line_prev,
                       const std::vector<ConcurrentMotion>& motions, detail::Mode mode,
                       bool downbeat, const std::vector<int>& window_pitches,
                       bool parallel_free_over_consonant, bool sustained_bass,
                       const std::vector<int>& line_rank) {
  const int third = chord.minor ? 3 : 4;
  const int triad_pc[3] = {chord.root_pc % 12, (chord.root_pc + third) % 12,
                           (chord.root_pc + 7) % 12};
  const int seventh_pc = chord.seventh ? detail::chordSeventhPc(chord) : -1;
  auto is_triad = [&](int midi) {
    const int pcl = ((midi % 12) + 12) % 12;
    return pcl == triad_pc[0] || pcl == triad_pc[1] || pcl == triad_pc[2];
  };
  // Chord membership including the seventh. A bar head is the only onset held to
  // the chord, so a seventh chord that could not offer its seventh there would
  // sound as the plain triad it is not.
  auto is_chord_tone = [&](int midi) {
    const int pcl = ((midi % 12) + 12) % 12;
    return is_triad(midi) || pcl == seventh_pc;
  };
  // The seventh is a single dissonant tone with one obligation -- to fall by
  // step -- so two voices holding it would have to resolve in parallel. When an
  // earlier voice already sounds it, this voice takes another chord tone.
  bool seventh_taken = false;
  if (seventh_pc >= 0) {
    for (int theme : theme_pitches)
      seventh_taken = seventh_taken || (((theme % 12) + 12) % 12) == seventh_pc;
    for (const ConcurrentMotion& motion : motions) {
      if (motion.curr >= 0)
        seventh_taken = seventh_taken || (((motion.curr % 12) + 12) % 12) == seventh_pc;
    }
  }
  auto is_anchor_tone = [&](int midi) {
    const int pcl = ((midi % 12) + 12) % 12;
    if (seventh_taken && pcl == seventh_pc)
      return false;
    return downbeat ? is_chord_tone(midi)
                    : (is_chord_tone(midi) || detail::inScale(midi, mode, &chord));
  };
  auto is_parallel = [&](int cand) {
    for (const ConcurrentMotion& motion : motions) {
      if (formsPerfectParallel(line_prev, cand, motion.prev, motion.curr)) {
        return true;
      }
    }
    return false;
  };
  auto is_battuta = [&](int cand) {
    for (const ConcurrentMotion& motion : motions) {
      if (formsBattuta(line_prev, cand, motion.prev, motion.curr)) {
        return true;
      }
    }
    return false;
  };
  auto is_anti_parallel = [&](int cand) {
    for (const ConcurrentMotion& motion : motions) {
      if (formsAntiParallelPerfect(line_prev, cand, motion.prev, motion.curr)) {
        return true;
      }
    }
    return false;
  };
  // Voice-ordering window: a lower-indexed voice sounds higher (V0 highest).
  // The anchor must stay at or below every concurrent lower-index voice and at
  // or above every concurrent higher-index voice, so the per-tick order
  // V0 >= V1 >= V2 holds even when a verbatim entry briefly leaves its own band
  // (e.g. a wide stretto follower) -- the band filter alone cannot guarantee it.
  int order_ceiling = band_hi;
  int order_floor = band_lo;
  for (const ConcurrentMotion& motion : motions) {
    if (motion.curr < 0) {
      continue;
    }
    if (motion.voice < voice) {
      order_ceiling = std::min(order_ceiling, motion.curr);  // stay below it.
    } else if (motion.voice > voice) {
      order_floor = std::max(order_floor, motion.curr);  // stay above it.
    }
  }
  // Four nested preferences. Within each tier, fewer mid-window clashes win
  // first (a sustained anchor should not be struck against by a mid-beat
  // dissonance from an already-placed faster line), then "nearest target".
  // The tier key packs (window clashes, distance) so onset consonance still
  // dominates and an empty window reproduces the previous nearest-wins order.
  // Parallel-freedom outranks consonance: when every consonant tone is
  // parallel-tied (earlier-placed verbatim or ornament lines can pin the
  // vertical that way), a mildly dissonant parallel-free tone -- including an
  // oblique repeat of the previous pitch -- beats a parallel fifth/octave,
  // the cardinal prohibition. The one exception: a parallel-free tone that
  // strikes ic 1/6/11 against a sounding theme tone is excluded from the
  // escape tier, so a consonant-but-parallel tone wins over a wrong-note
  // clash with the foreground line.
  int consonant_free = -1;  // consonant, parallel-free AND battuta-free (best).
  int consonant_free_key = 1 << 20;
  // Consonant and parallel-free, but arriving at an octave by a downward leap
  // against a rising voice. Its own tier, immediately below the fully clean one
  // and above everything that tolerates a parallel: a battuta is a real fault
  // worth stepping off when a clean tone exists, but a far milder one than the
  // parallel fifth/octave the lower tiers accept, so it must never be dodged at
  // that price. When no candidate is a battuta this tier stays empty and the
  // whole selection is unchanged.
  int consonant_battuta = -1;
  int consonant_battuta_key = 1 << 20;
  // Consonant, free of every same-direction perfect, but sounding a perfect
  // interval its pair was ALREADY on, reached the other way round. Its own tier
  // BELOW the battuta, which is the one place in this selector where a milder-
  // sounding fault outranks a harsher-sounding one. The reference corpus is
  // what decides it: measured as overshoot scaled by the spread each class
  // occupies in the corpus, the contrary repeat costs several times what the
  // battuta does, because the works themselves write it far more sparingly.
  // Without this tier the contrary repeat is invisible here and rides in the
  // fully clean tier, which is how a beat anchor comes to answer a rising line
  // by leaping down onto the octave it just left.
  //
  // Every onset ranks the contrary repeat, but what an onset will PAY to avoid
  // one depends on where it falls, so the tier sits on a different rung of the
  // chain below.
  //
  // On the downbeat it sits BELOW the parallel-free escape, and that placement
  // is what makes it reach anything. A bar head is the only onset this selector
  // holds to the chord: three pitch classes, and a sounding theme tone routinely
  // leaves exactly one of them consonant, so the contrary repeat is not one
  // candidate among several -- it is the whole consonant set, and a tier above
  // the escape would return it every time. Below the escape the anchor takes the
  // diatonic tone that brushes the theme instead. That is a real trade and it is
  // paid in the dissonance the corpus counterpoint model has no component for,
  // so it was measured on its own terms: over the whole sweep the share of beat
  // onsets carrying a sounding second, seventh or tritone moves by less than a
  // fifth of a percentage point, against a contrary column that falls by well
  // over half.
  //
  // Off the downbeat it sits ABOVE the escape instead. The whole scale is
  // admissible there, so demoting the contrary repeat below a clean tone costs
  // nothing when one exists and the tier is pure gain; but letting it fall past
  // the escape would send an anchor off the chord for a fault that only ever
  // arises when the chord is already spent -- and an anchor is the register the
  // bars after it start from, so that displacement surfaces later as bar heads
  // with no playable chord tone left.
  int consonant_anti = -1;
  int consonant_anti_key = 1 << 20;
  int free_any = -1;  // parallel-free, mildest clash profile (second).
  int free_any_key = 1 << 30;
  int consonant_any = -1;  // consonant, parallel allowed (third).
  int consonant_any_key = 1 << 20;
  int fallback = -1;  // least dissonant (last resort).
  int fallback_score = 1 << 24;
  // Only apply the ordering window when it leaves a non-empty range; a degenerate
  // window (a concurrent voice already outside this band's order) falls back to
  // the band so a candidate always exists.
  const bool order_window_usable = order_floor <= order_ceiling;
  // Lowest pitch any already-placed voice sounds at this onset. A candidate
  // below it is the bass of the vertical, which is the only position where the
  // perfect fourth counts as a dissonance; above it the fourth is a consonance
  // and nothing here changes.
  constexpr int kAbovePitchRange = 128;
  int lowest_placed = kAbovePitchRange;
  for (int theme : theme_pitches) {
    lowest_placed = std::min(lowest_placed, theme);
  }
  for (const ConcurrentMotion& motion : motions) {
    if (motion.curr >= 0) {
      lowest_placed = std::min(lowest_placed, motion.curr);
    }
  }
  for (int pitch = band_lo; pitch <= band_hi; ++pitch) {
    if (!is_anchor_tone(pitch)) {
      continue;
    }
    if (order_window_usable && (pitch < order_floor || pitch > order_ceiling)) {
      continue;  // would cross a concurrent voice; never admissible.
    }
    int clashes = 0;
    int weighted_clashes = 0;     // sharp ic 1/6/11 clashes count double.
    bool sharp_vs_theme = false;  // strikes ic 1/6/11 against a theme tone.
    // True when this candidate would sound below every already-placed voice, so
    // the intervals it forms are bass intervals rather than upper-voice ones.
    const bool is_bass = pitch < lowest_placed;
    // Whether the candidate leaves a fourth above itself while it is the bass --
    // an unresolved second inversion. Not a clash: a clash moves the candidate
    // between preference tiers, and the tiers here rank parallel-freedom, which
    // must not be traded for an inversion. It rides in the ordering key instead,
    // so a bass free of the fourth beats one that carries it whenever both are
    // otherwise equally admissible, and the fourth is still written where the
    // chord and the voice order leave nothing else -- which is how a passing or
    // cadential six-four survives.
    bool bass_fourth = false;
    auto add_clash = [&](int sounding, bool is_theme) {
      // Detected before the tests below, both of which would wave it through:
      // the interval class is consonant, and the pair that spells it -- the
      // chord's fifth under its root -- is two tones of the same chord.
      if (is_bass && isConsonantIc(pitch - sounding) &&
          !rule_helpers::isConsonantAboveBass(static_cast<std::uint8_t>(sounding),
                                              static_cast<std::uint8_t>(pitch))) {
        bass_fourth = true;
        return;
      }
      if (isConsonantIc(pitch - sounding)) {
        return;
      }
      // Two tones of the SAME chord state the harmony; they do not clash within
      // it. On a plain triad every such pair is already consonant, so this is
      // inert there and reachable only under a declared seventh, where the pair
      // it admits is the tritone between third and seventh -- the interval that
      // defines a dominant. Judging that pair by interval class alone is what
      // made the selector unable to place the sonority it was asked for.
      if (is_chord_tone(pitch) && is_chord_tone(sounding)) {
        return;
      }
      const int ic = std::abs(pitch - sounding) % 12;
      ++clashes;
      const bool sharp = (ic == 1 || ic == 6 || ic == 11);
      weighted_clashes += sharp ? 2 : 1;
      if (sharp && is_theme) {
        sharp_vs_theme = true;
      }
    };
    for (int theme : theme_pitches) {
      add_clash(theme, /*is_theme=*/true);
    }
    // Also stay consonant against every earlier voice sounding at this onset
    // (not just the theme): an off-downbeat diatonic anchor would otherwise be
    // free to clash with another figuration voice on the beat grid.
    for (const ConcurrentMotion& motion : motions) {
      if (motion.curr >= 0) {
        add_clash(motion.curr, /*is_theme=*/false);
      }
    }
    // The second inversion the onset test above refuses can just as well arrive
    // a beat later: this tone is still sounding when the voices above it attack
    // again, so a bass ranked against its onset alone is ranked against a
    // fraction of what it actually supports. What carries over unchanged is that
    // the fourth is a dissonance in one position only -- lying under SOME voice
    // is not being the bass, and above a lower voice the fourth is a consonance
    // like any other -- so the reading needs the candidate to be lowest at the
    // onset and to stay lowest for as long as it holds.
    bool bass_through_window = sustained_bass && is_bass;
    for (int sounding : window_pitches) {
      bass_through_window = bass_through_window && pitch < sounding;
    }
    int window_clashes = 0;
    for (int sounding : window_pitches) {
      if (bass_through_window && isConsonantIc(pitch - sounding) &&
          !rule_helpers::isConsonantAboveBass(static_cast<std::uint8_t>(sounding),
                                              static_cast<std::uint8_t>(pitch))) {
        bass_fourth = true;
      }
      if (!isConsonantIc(pitch - sounding) && !(is_chord_tone(pitch) && is_chord_tone(sounding))) {
        ++window_clashes;
      }
    }
    const int dist = std::abs(pitch - target);
    // Distance stays below 128 (one MIDI band), so a 128 stride keeps the
    // (window clashes, distance) order strictly lexicographic. A candidate
    // farther than a fifth from the running pitch is demoted below every
    // near candidate regardless of its clash count: an anchor lurching a
    // sixth or more is audibly worse than tolerating a mid-window passing
    // clash near the line (the bass otherwise flees to a clash-free tone a
    // tenth away whenever a faster upper line brushes the near candidates).
    // The second inversion sits between the two: worse than a passing clash
    // inside the window, better than that lurch -- the fourth is one interval
    // the ear resolves against the harmony, while a sixth-wide jump rewrites
    // the line.
    // Admissibility -- consonance, parallels, voice order -- is unaffected.
    const int far_stride = (dist > 7) ? (1 << 13) : 0;
    // The caller's line rank leads the key, so it orders a tier without leaving it. A fourth over
    // the sounding bass is a dissonance by position and leads that rank; the rank's faults are
    // motions.
    const int rank = line_rank.empty() ? 0 : line_rank[static_cast<std::size_t>(pitch - band_lo)];
    const int bass_rung = bass_fourth ? (line_rank.empty() ? (1 << 12) : (1 << 18)) : 0;
    const int key = bass_rung + (rank << 14) + far_stride + window_clashes * 128 + dist;
    if (clashes == 0) {
      if (key < consonant_any_key) {
        consonant_any_key = key;
        consonant_any = pitch;
      }
      if (!is_parallel(pitch)) {
        if (is_battuta(pitch)) {
          if (key < consonant_battuta_key) {
            consonant_battuta_key = key;
            consonant_battuta = pitch;
          }
        } else if (is_anti_parallel(pitch)) {
          if (key < consonant_anti_key) {
            consonant_anti_key = key;
            consonant_anti = pitch;
          }
        } else if (key < consonant_free_key) {
          consonant_free_key = key;
          consonant_free = pitch;
        }
      }
    } else if (!is_parallel(pitch) && !sharp_vs_theme) {
      // Weighted clashes dominate the packed (window clashes, distance) key so
      // the mildest clash profile wins, nearest-target breaking ties. A
      // candidate that strikes ic 1/6/11 against a sounding THEME tone never
      // enters this tier: the theme is the foreground line, so a quarter-long
      // m2/M7/tritone against it is more audible than the perfect-interval
      // parallel this tier exists to dodge -- such a candidate may only
      // survive as the last-resort fallback.
      const int free_key = weighted_clashes * (1 << 19) + key;
      if (free_key < free_any_key) {
        free_any_key = free_key;
        free_any = pitch;
      }
    }
    // The clash stride must dominate the packed key even with the far-anchor
    // demotion, the second-inversion rung and the line rank folded in (key < 1<<19), so the
    // last resort still minimizes dissonance first and distance second.
    //
    // Between tones that tie on dissonance it takes the one free of a perfect
    // parallel. Every tier above this one refuses a parallel outright, so an
    // onset that reaches here has none of them available -- and nothing further
    // down the chain re-examines the choice. A last resort blind to the cardinal
    // prohibition is therefore the one path by which an exhausted onset ships a
    // parallel fifth or octave it had an equally dissonant alternative to.
    const int score = clashes * (1 << 21) + (is_parallel(pitch) ? (1 << 19) : 0) + key;
    if (score < fallback_score) {
      fallback_score = score;
      fallback = pitch;
    }
  }
  if (consonant_free >= 0) {
    return consonant_free;
  }
  if (consonant_battuta >= 0) {
    return consonant_battuta;
  }
  if (!downbeat && consonant_anti >= 0) {
    return consonant_anti;
  }
  // Tier order between "parallel-free but clashing" and "consonant but
  // parallel" is a per-form contract: fugue-family figuration prefers the
  // parallel-free escape (a parallel fifth/octave is the cardinal
  // prohibition), while ground-variation forms hold every beat onset
  // mutually consonant over the held ground and keep consonance first.
  if (parallel_free_over_consonant && free_any >= 0) {
    return free_any;
  }
  if (consonant_anti >= 0) {
    return consonant_anti;
  }
  if (consonant_any >= 0) {
    return consonant_any;
  }
  if (free_any >= 0) {
    return free_any;
  }
  return fallback >= 0 ? fallback : std::clamp(target, band_lo, band_hi);
}

StrettoOverlapProfile strettoOverlapProfile(const std::array<std::uint8_t, 16>& leader_pat,
                                            int leader_total,
                                            const std::array<std::uint8_t, 16>& follower_pat,
                                            int follower_total,
                                            const std::array<Tick, 16>& leader_rhythm,
                                            const std::array<Tick, 16>& follower_rhythm,
                                            int delay_bars, int window_bars) {
  constexpr Tick kSlotTick = kTicksPerBeat / 4;  // sixteenth grid.
  constexpr Tick kSustainLimit = kTicksPerBeat;  // a quarter note.
  constexpr int kStrettoPatternNotes = 16;
  const int total_slots = static_cast<int>(barToTick(window_bars) / kSlotTick);
  std::vector<int> leader(static_cast<std::size_t>(total_slots), -1);
  std::vector<int> follower(static_cast<std::size_t>(total_slots), -1);
  auto lay = [&](std::vector<int>& line, const std::array<std::uint8_t, 16>& pat, int total,
                 const std::array<Tick, 16>& rhythm, Tick start) {
    Tick cursor = start;
    for (int note = 0; note < kStrettoPatternNotes; ++note) {
      const Tick dur = rhythm[static_cast<std::size_t>(note)];
      for (Tick t = cursor; t < cursor + dur; t += kSlotTick) {
        const int slot = static_cast<int>(t / kSlotTick);
        if (slot >= total_slots) {
          return;  // the follower is truncated at the leader's end.
        }
        line[static_cast<std::size_t>(slot)] =
            static_cast<int>(pat[static_cast<std::size_t>(note)]) + total;
      }
      cursor += dur;
    }
  };
  lay(leader, leader_pat, leader_total, leader_rhythm, 0);
  lay(follower, follower_pat, follower_total, follower_rhythm, barToTick(delay_bars));
  StrettoOverlapProfile profile;
  const int sustain_limit = static_cast<int>(kSustainLimit / kSlotTick);
  int run = 0;
  int prev_leader = -1;
  int prev_follower = -1;
  for (int slot = 0; slot < total_slots; ++slot) {
    const int lead = leader[static_cast<std::size_t>(slot)];
    const int foll = follower[static_cast<std::size_t>(slot)];
    bool sharp = false;
    if (lead >= 0 && foll >= 0) {
      profile.overlap_slots += 1;
      const int ic = std::abs(lead - foll) % 12;
      sharp = (ic == 1 || ic == 6 || ic == 11);
      if (sharp || ic == 2 || ic == 10) {
        profile.broad_sharp_slots += 1;
      }
      if (formsStrictPerfectParallel(prev_leader, lead, prev_follower, foll)) {
        profile.parallel_perfects += 1;
      }
    }
    prev_leader = lead;
    prev_follower = foll;
    run = sharp ? run + 1 : 0;
    if (run >= sustain_limit) {
      profile.sustains_sharp = true;
    }
  }
  return profile;
}

void appendCadentialLanding(std::vector<MaterialNote>& line, Tick penult_bar_start,
                            Tick ticks_per_bar, int prefinal, int final_pitch, detail::Mode mode,
                            int band_lo, const detail::ChordSpec* downbeat_chord,
                            bool prefer_descending, int lift_ceiling, std::uint8_t ts_numerator) {
  const Tick eighth = duration::kEighthNote;
  // The approach sounds over the closing dominant, so it walks that chord's
  // spelling: the minor run reaches the leading tone through the raised 6th.
  constexpr detail::ChordSpec kDominant{7, false};
  const Tick prefinal_tick =
      ts_numerator == 3 ? ticks_per_bar / static_cast<Tick>(3) : ticks_per_bar / 2;
  const int run_len = static_cast<int>(prefinal_tick / eighth);  // 4 in 4/4, 2 in 3/4.

  if (lift_ceiling > 0) {
    // The formula's register is the caller's design value, but the line it
    // interrupts may be running an octave higher (a climax block compressing
    // against the keyboard ceiling). When the last figuration pitch before
    // the landing sits more than a major sixth above the approach run's entry
    // tone, re-octave the whole formula upward: pitch classes are preserved,
    // so consonance against the other voices is unchanged, and the close
    // connects from the line instead of falling off a registral cliff. The
    // lift never carries the trill's upper neighbour (+2 over the trill site)
    // or the final tone past the keyboard ceiling.
    int last_pitch = -1;
    Tick last_tick = 0;
    for (const MaterialNote& note : line) {
      if (note.start_tick < penult_bar_start && (last_pitch < 0 || note.start_tick >= last_tick)) {
        last_tick = note.start_tick;
        last_pitch = note.pitch;
      }
    }
    if (last_pitch >= 0) {
      const int run_entry = detail::scaleDown(prefinal, run_len, mode, &kDominant);
      const int gap_plain = std::abs(last_pitch - run_entry);
      const int gap_lifted = std::abs(last_pitch - (run_entry + 12));
      if (gap_plain > 9 && gap_lifted < gap_plain && prefinal + 14 <= lift_ceiling &&
          final_pitch + 12 <= lift_ceiling) {
        prefinal += 12;
        final_pitch += 12;
      }
    }
  }

  // Drop everything from the penultimate bar on; the landing replaces it.
  line.erase(
      std::remove_if(line.begin(), line.end(),
                     [&](const MaterialNote& note) { return note.start_tick >= penult_bar_start; }),
      line.end());

  // Approach run INTO the pre-final tone. Ascending by preference; when the
  // ascent would dip below the band floor (a narrow band whose tonic hugs the
  // floor), the run flips to a descent from above instead.
  std::vector<int> run(static_cast<std::size_t>(run_len));
  for (int idx = 0; idx < run_len; ++idx)
    run[static_cast<std::size_t>(idx)] =
        detail::scaleDown(prefinal, run_len - idx, mode, &kDominant);
  if (prefer_descending || run.front() < band_lo) {
    // Descending run from above: e.g. F E D C -> B.
    for (int idx = 0; idx < run_len; ++idx)
      run[static_cast<std::size_t>(idx)] =
          detail::scaleUp(prefinal, run_len - idx, mode, &kDominant);
  }
  if (downbeat_chord != nullptr) {
    // Snap the downbeat eighth to the nearest chord tone (the figuration
    // downbeat rule reads the bar-head onset).
    const int third = downbeat_chord->minor ? 3 : 4;
    const int triad_pc[3] = {downbeat_chord->root_pc % 12, (downbeat_chord->root_pc + third) % 12,
                             (downbeat_chord->root_pc + 7) % 12};
    auto is_triad = [&](int midi) {
      const int pcl = ((midi % 12) + 12) % 12;
      return pcl == triad_pc[0] || pcl == triad_pc[1] || pcl == triad_pc[2];
    };
    int snapped = run.front();
    for (int delta = 0; delta <= 6; ++delta) {
      if (is_triad(run.front() + delta)) {
        snapped = run.front() + delta;
        break;
      }
      if (is_triad(run.front() - delta)) {
        snapped = run.front() - delta;
        break;
      }
    }
    run.front() = snapped;
  }

  for (int idx = 0; idx < run_len; ++idx) {
    MaterialNote note;
    note.start_tick = penult_bar_start + static_cast<Tick>(idx) * eighth;
    note.duration = eighth;
    note.pitch = static_cast<std::uint8_t>(std::clamp(run[static_cast<std::size_t>(idx)], 0, 127));
    line.push_back(note);
  }

  // Held pre-final tone from the cadence's structural beat (the trill site).
  MaterialNote held;
  held.start_tick = penult_bar_start + prefinal_tick;
  held.duration = ticks_per_bar - prefinal_tick;
  held.pitch = static_cast<std::uint8_t>(std::clamp(prefinal, 0, 127));
  line.push_back(held);

  // Full-bar final tone (the held resolution).
  MaterialNote last;
  last.start_tick = penult_bar_start + ticks_per_bar;
  last.duration = ticks_per_bar;
  last.pitch = static_cast<std::uint8_t>(std::clamp(final_pitch, 0, 127));
  line.push_back(last);
}

bool closeMiddleVoiceOnCadence(std::vector<MaterialNote>& notes,
                               const std::vector<MaterialNote>& final_variation,
                               Tick final_bar_tick, Tick approach_tick, Tick final_duration,
                               int coda_support, int coda_dominant, int coda_tonic,
                               bool major_close, int fallback_previous) {
  int previous = -1;
  for (const MaterialNote& note : notes) {
    if (note.start_tick < approach_tick)
      previous = static_cast<int>(note.pitch);
  }
  if (previous < 0)
    previous = fallback_previous;
  if (previous < 0)
    return false;  // the line carries no middle voice to land.
  notes.erase(
      std::remove_if(notes.begin(), notes.end(),
                     [&](const MaterialNote& note) { return note.start_tick >= approach_tick; }),
      notes.end());
  for (MaterialNote& note : notes) {
    if (note.start_tick + note.duration > approach_tick)
      note.duration = approach_tick - note.start_tick;
  }

  int variation_prev = -1;
  for (const MaterialNote& note : final_variation) {
    if (note.start_tick < approach_tick)
      variation_prev = static_cast<int>(note.pitch);
  }
  const int variation_approach = soundingMaterialPitch(final_variation, approach_tick);
  const int variation_head = soundingMaterialPitch(final_variation, final_bar_tick);
  int variation_final = 128;
  for (const MaterialNote& note : final_variation) {
    if (note.start_tick >= final_bar_tick)
      variation_final = std::min(variation_final, static_cast<int>(note.pitch));
  }

  const auto pick = [](const int(&chord_pcs)[3], int floor_excl, int ceiling_incl, int line_prev,
                       const std::vector<int>& against, int other_prev, int other_curr,
                       int bass_prev, int bass_curr) {
    int best = -1;
    int best_key = 1 << 24;
    for (int idx = 0; idx < 3; ++idx) {
      for (int cand = line_prev - 12; cand <= line_prev + 12; ++cand) {
        if (cand <= floor_excl || cand > ceiling_incl || cand % 12 != chord_pcs[idx])
          continue;
        int key = std::abs(cand - line_prev) + idx * (1 << 6);
        // A tritone leap is as unvocal an approach as a doubled tone.
        if (std::abs(cand - line_prev) % 12 == interval::kTritone)
          key += 1 << 8;
        for (const int other : against) {
          if (other >= 0 && !isConsonantIc(cand - other))
            key += 1 << 12;
          // A tone the variation already sounds is not the one the chord lacks.
          if (other >= 0 && (cand - other) % 12 == 0)
            key += 1 << 8;
        }
        if (formsStrictPerfectParallel(line_prev, cand, other_prev, other_curr) ||
            formsStrictPerfectParallel(line_prev, cand, bass_prev, bass_curr))
          key += 1 << 18;
        else if (formsPerfectParallel(line_prev, cand, other_prev, other_curr) ||
                 formsPerfectParallel(line_prev, cand, bass_prev, bass_curr))
          key += 1 << 10;
        if (key < best_key) {
          best_key = key;
          best = cand;
        }
      }
    }
    return best;
  };

  // The dominant, third first: the outer pair takes the root and the fifth
  // between them, so the leading tone is the tone the chord is still missing.
  // Under the variation's closing tone as well, so the closing third is not
  // reached by a leap down from above it.
  // The approach tone holds until the final bar, so it must stay under every
  // variation tone sounding over that sustain, not only the one it starts under.
  static constexpr int kDominantPcs[3] = {11, 2, 7};
  int approach_ceiling =
      std::min(variation_approach >= 0 ? variation_approach : 127, variation_final);
  for (const MaterialNote& note : final_variation) {
    if (note.start_tick < final_bar_tick && note.start_tick + note.duration > approach_tick)
      approach_ceiling = std::min(approach_ceiling, static_cast<int>(note.pitch));
  }
  const int approach_pitch =
      pick(kDominantPcs, coda_dominant, approach_ceiling, previous, {variation_approach},
           variation_prev, variation_approach, coda_support, coda_dominant);
  if (approach_pitch < 0)
    return false;
  MaterialNote approach;
  approach.start_tick = approach_tick;
  approach.duration = final_bar_tick - approach_tick;
  approach.pitch = static_cast<std::uint8_t>(approach_pitch);
  notes.push_back(approach);

  // The closing triad, third first for the same reason: the variation lands on
  // the tonic over a tonic bass, so the third is what makes the chord a triad.
  const int tonic_pcs[3] = {major_close ? 4 : 3, 7, 0};
  const int final_pitch =
      pick(tonic_pcs, coda_tonic, variation_final <= 127 ? variation_final : 127, approach_pitch,
           {variation_head, variation_final}, variation_approach, variation_head, coda_dominant,
           coda_tonic);
  if (final_pitch < 0)
    return false;
  MaterialNote last;
  last.start_tick = final_bar_tick;
  last.duration = final_duration;
  last.pitch = static_cast<std::uint8_t>(final_pitch);
  notes.push_back(last);
  return true;
}

void appendCadentialSixFourLanding(std::vector<MaterialNote>& line, Tick penult_bar_start,
                                   Tick ticks_per_bar, int tonic, int leading_tone) {
  line.erase(
      std::remove_if(line.begin(), line.end(),
                     [&](const MaterialNote& note) { return note.start_tick >= penult_bar_start; }),
      line.end());
  const Tick resolution = kTicksPerBeat;
  MaterialNote six_four;
  six_four.start_tick = penult_bar_start;
  six_four.duration = resolution;
  six_four.pitch = static_cast<std::uint8_t>(std::clamp(tonic, 0, 127));
  line.push_back(six_four);
  MaterialNote dominant;
  dominant.start_tick = penult_bar_start + resolution;
  dominant.duration = ticks_per_bar - resolution;
  dominant.pitch = static_cast<std::uint8_t>(std::clamp(leading_tone, 0, 127));
  line.push_back(dominant);
  MaterialNote final_tonic;
  final_tonic.start_tick = penult_bar_start + ticks_per_bar;
  final_tonic.duration = ticks_per_bar;
  final_tonic.pitch = static_cast<std::uint8_t>(std::clamp(tonic, 0, 127));
  line.push_back(final_tonic);
}

void appendCompactCadentialLanding(std::vector<MaterialNote>& line, Tick final_bar_start,
                                   Tick ticks_per_bar, int prefinal, int final_pitch,
                                   std::uint8_t ts_numerator) {
  line.erase(
      std::remove_if(line.begin(), line.end(),
                     [&](const MaterialNote& note) { return note.start_tick >= final_bar_start; }),
      line.end());
  // Four-four cadences turn on beat three, retaining the historic half-bar
  // split. In triple metre, the dominant/trill occupies beat one only and
  // resolves on the real second beat, not the 3/2-beat arithmetic midpoint.
  const Tick resolution_tick =
      ts_numerator == 3 ? ticks_per_bar / static_cast<Tick>(3) : ticks_per_bar / 2;
  MaterialNote held;
  held.start_tick = final_bar_start;
  held.duration = resolution_tick;
  held.pitch = static_cast<std::uint8_t>(std::clamp(prefinal, 0, 127));
  line.push_back(held);
  MaterialNote last;
  last.start_tick = final_bar_start + resolution_tick;
  last.duration = ticks_per_bar - resolution_tick;
  last.pitch = static_cast<std::uint8_t>(std::clamp(final_pitch, 0, 127));
  line.push_back(last);
}

}  // namespace bach::composer
