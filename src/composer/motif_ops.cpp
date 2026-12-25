#include "composer/motif_ops.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>

#include "composer/figuration.h"
#include "core/pitch_utils.h"

namespace bach::composer::motif_ops {

namespace {

inline std::uint8_t clampPitch(int p) {
  if (p < 0)
    return 0;
  if (p > 127)
    return 127;
  return static_cast<std::uint8_t>(p);
}

}  // namespace

std::vector<MaterialNote> invertMelody(const std::vector<MaterialNote>& notes, std::uint8_t pivot,
                                       const KeyContext& key) {
  const detail::Mode mode = key.is_minor ? detail::Mode::Minor : detail::Mode::Major;
  const int axis = detail::diatonicLetter(pivot, key.tonic_pc, mode);
  std::vector<MaterialNote> out;
  out.reserve(notes.size());
  for (const auto& n : notes) {
    MaterialNote m = n;
    const int mirrored = 2 * axis - detail::diatonicLetter(n.pitch, key.tonic_pc, mode);
    m.pitch = clampPitch(detail::letterPitch(mirrored, key.tonic_pc, mode));
    out.push_back(m);
  }
  return out;
}

std::vector<MaterialNote> retrogradeMelody(const std::vector<MaterialNote>& notes,
                                           Tick start_tick) {
  if (notes.empty())
    return {};
  const std::size_t count = notes.size();
  const Tick original_start = notes.front().start_tick;
  // (offset_from_start, duration) per note, reversed below.
  std::vector<Tick> offsets(count);
  std::vector<Tick> durations(count);
  for (std::size_t i = 0; i < count; ++i) {
    offsets[i] = notes[i].start_tick - original_start;
    durations[i] = notes[i].duration;
  }
  std::vector<Tick> gaps;
  gaps.reserve(count > 0 ? count - 1 : 0);
  for (std::size_t i = 0; i + 1 < count; ++i) {
    const Tick end_cur = offsets[i] + durations[i];
    const Tick start_next = offsets[i + 1];
    gaps.push_back(start_next >= end_cur ? start_next - end_cur : 0);
  }
  std::vector<MaterialNote> out(count);
  Tick cursor = start_tick;
  for (std::size_t i = 0; i < count; ++i) {
    const std::size_t src = count - 1 - i;
    out[i] = notes[src];
    out[i].start_tick = cursor;
    cursor += notes[src].duration;
    if (i + 1 < count) {
      const std::size_t gap_idx = count - 2 - i;
      cursor += gaps[gap_idx];
    }
  }
  return out;
}

std::vector<MaterialNote> augmentDuration(const std::vector<MaterialNote>& notes, Tick start_tick,
                                          int factor) {
  if (notes.empty())
    return {};
  if (factor <= 0)
    factor = 1;
  const Tick original_start = notes.front().start_tick;
  std::vector<MaterialNote> out;
  out.reserve(notes.size());
  for (const auto& n : notes) {
    MaterialNote m = n;
    const Tick offset = n.start_tick - original_start;
    m.start_tick = start_tick + offset * static_cast<Tick>(factor);
    m.duration = n.duration * static_cast<Tick>(factor);
    out.push_back(m);
  }
  return out;
}

std::vector<MaterialNote> diminishDuration(const std::vector<MaterialNote>& notes, Tick start_tick,
                                           int factor) {
  if (notes.empty())
    return {};
  if (factor <= 0)
    factor = 1;
  const Tick original_start = notes.front().start_tick;
  const Tick ufactor = static_cast<Tick>(factor);
  std::vector<MaterialNote> out;
  out.reserve(notes.size());
  for (const auto& n : notes) {
    MaterialNote m = n;
    const Tick offset = n.start_tick - original_start;
    m.start_tick = start_tick + offset / ufactor;
    m.duration = std::max(n.duration / ufactor, static_cast<Tick>(1));
    out.push_back(m);
  }
  return out;
}

std::vector<MaterialNote> reanchorMelody(const std::vector<MaterialNote>& notes, Tick start_tick) {
  if (notes.empty())
    return {};
  const Tick original_start = notes.front().start_tick;
  std::vector<MaterialNote> out;
  out.reserve(notes.size());
  for (const auto& n : notes) {
    MaterialNote m = n;
    m.start_tick = start_tick + (n.start_tick - original_start);
    out.push_back(m);
  }
  return out;
}

std::vector<MaterialNote> displaceOctave(const std::vector<MaterialNote>& notes, std::size_t first,
                                         std::size_t count, int octaves) {
  std::vector<MaterialNote> out = notes;
  for (std::size_t idx = first; idx < out.size() && idx - first < count; ++idx)
    out[idx].pitch = clampPitch(static_cast<int>(out[idx].pitch) + octaves * interval::kOctave);
  return out;
}

std::vector<MaterialNote> applyTransform(const std::vector<MaterialNote>& source,
                                         EpisodeMotifTransform transform, Tick target_start_tick,
                                         const KeyContext& key, std::uint8_t invert_pivot,
                                         int factor) {
  switch (transform) {
    case EpisodeMotifTransform::Original:
      return reanchorMelody(source, target_start_tick);
    case EpisodeMotifTransform::Invert: {
      // Invert first (preserves source timing), then re-anchor.
      auto inverted = invertMelody(source, invert_pivot, key);
      return reanchorMelody(inverted, target_start_tick);
    }
    case EpisodeMotifTransform::Retrograde:
      return retrogradeMelody(source, target_start_tick);
    case EpisodeMotifTransform::Augment:
      return augmentDuration(source, target_start_tick, factor);
    case EpisodeMotifTransform::Diminish:
      return diminishDuration(source, target_start_tick, factor);
  }
  return {};
}

}  // namespace bach::composer::motif_ops
