#ifndef BACH_COMPOSER_MOTIF_OPS_H
#define BACH_COMPOSER_MOTIF_OPS_H

#include <cstddef>
#include <cstdint>
#include <vector>

#include "composer/material.h"
#include "core/basic_types.h"

namespace bach::composer::motif_ops {

// The five canonical episode-derivation operations Bach uses on a
// subject motif. Original is the identity (no transformation, used by
// "subject quotation" episode patches and by tests).
enum class EpisodeMotifTransform : std::uint8_t {
  Original = 0,
  Invert = 1,
  Retrograde = 2,
  Augment = 3,
  Diminish = 4,
};

// Diatonic inversion around `pivot` in `key`: each note's scale degree is
// mirrored about the pivot's degree and spelled in the key's plain scale
// (minor reads as the natural minor), so the inverted line stays in the key, as
// the fugue's inverted entries do. A chromatic note mirrors the degree it
// inflects. Pitches are clamped to [0, 127]; start_tick and duration are
// unchanged.
std::vector<MaterialNote> invertMelody(const std::vector<MaterialNote>& notes, std::uint8_t pivot,
                                       const KeyContext& key);

// Reverse the order of notes, preserving rhythmic structure (durations
// and inter-note gaps appear in reverse). The result starts at
// `start_tick`.
std::vector<MaterialNote> retrogradeMelody(const std::vector<MaterialNote>& notes, Tick start_tick);

// Multiply each note's offset-from-start and duration by `factor`. The
// result starts at `start_tick`. Factor <= 0 is treated as 1 (identity).
std::vector<MaterialNote> augmentDuration(const std::vector<MaterialNote>& notes, Tick start_tick,
                                          int factor = 2);

// Divide each note's offset-from-start and duration by `factor`.
// Duration is clamped to a minimum of 1 tick so no zero-length notes
// are produced. Factor <= 0 is treated as 1 (identity).
std::vector<MaterialNote> diminishDuration(const std::vector<MaterialNote>& notes, Tick start_tick,
                                           int factor = 2);

// Move `count` notes from index `first` by whole octaves (negative = down). Every
// interval class of the line is kept; pitches are clamped to [0, 127]. A range
// past the end moves the notes that exist.
std::vector<MaterialNote> displaceOctave(const std::vector<MaterialNote>& notes, std::size_t first,
                                         std::size_t count, int octaves);

// Composite: dispatch to one of the four ops by name (Original returns
// the input notes verbatim, re-anchored at `target_start_tick`).
// `key` and `invert_pivot` are used only for Invert. `factor` is used only for
// Augment / Diminish.
std::vector<MaterialNote> applyTransform(const std::vector<MaterialNote>& source,
                                         EpisodeMotifTransform transform, Tick target_start_tick,
                                         const KeyContext& key, std::uint8_t invert_pivot = 60,
                                         int factor = 2);

// Identity transform that re-anchors the source notes to `start_tick`.
// Pulled out so applyTransform(Original) and the test harness can call
// the same helper.
std::vector<MaterialNote> reanchorMelody(const std::vector<MaterialNote>& notes, Tick start_tick);

}  // namespace bach::composer::motif_ops

#endif  // BACH_COMPOSER_MOTIF_OPS_H
