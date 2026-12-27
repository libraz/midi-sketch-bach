#ifndef BACH_COMPOSER_FORM_FUGUE_H
#define BACH_COMPOSER_FORM_FUGUE_H

/// @file
/// @brief Layout rules the fugue-family builders share, and the fugue section
///        every builder that states one assembles through.

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "composer/figuration.h"
#include "composer/form_builders.h"
#include "composer/harness_fixture.h"
#include "composer/leading_tone_exits.h"
#include "composer/span.h"
#include "composer/texture_helpers.h"
#include "composer/validation.h"
#include "core/basic_types.h"

namespace bach::composer {

/// @brief Bars a related-key approach (V/X -> X) occupies before its entry.
constexpr int kRelatedKeyApproachBars = 2;

/// @brief Shortest fugue section that carries a three-entry exposition and its coda.
constexpr int kMinFugueSectionBars = 20;

/// @brief Whether an entry may be prepared by a related-key approach.
///
/// The approach is written over the bars in front of the entry, so it is
/// admitted only where those bars lie past the exposition: an exposition's
/// bars hold its own statements in the home key, and an approach written over
/// them would replace material already emitted there.
///
/// @param entry_bar First bar of the entry the approach prepares.
/// @param exposition_end_bar First bar after the exposition.
bool relatedKeyApproachClearsExposition(int entry_bar, int exposition_end_bar);

/// @brief Episode 7-6 suspensions per 1000 episode bars drawn for a piece: one reference
///        fugue's own rate, without replacement over each block of 26 seeds.
int episodeChainRate(std::uint32_t seed);

/// @brief How many of a piece's `episodes` host a suspension chain: its rate's share, none for
///        a rate of 0 and at least one for any other.
int episodeChainHosts(std::uint32_t seed, int episodes);

/// @brief Whether episode `episode` of `episodes` is one of those, spread evenly from a drawn
///        phase.
bool episodeHostsChain(std::uint32_t seed, int episode, int episodes);

/// @brief One episode stride drawn to host a suspension chain.
struct EpisodeChainSite {
  Tick bar_a = 0;                  ///< First bar of the stride (A); the chain sits over A -> B.
  std::size_t template_index = 0;  ///< The stride's SequenceTemplate.
  /// Episode figuration section per voice, or -1 where that voice rests.
  std::array<int, 3> section_index = {-1, -1, -1};
  detail::ChordSpec chord_b{0, false};      ///< Plan chord of the stride's second bar (B).
  detail::Mode mode = detail::Mode::Major;  ///< Home mode of the section.
};

/// @brief A figuration bar whose head was set off its chord, as the wave writes it on the chord.
struct OnChordBar {
  FigurationSection section;
  WaveVetoStats off_chord_stats;  ///< The counters after the bar was built off its chord.
  WaveVetoStats on_chord_stats;   ///< The same counters after it was built on it instead.
};

/// @brief Accumulator every builder that states a fugue section writes into.
///
/// Span ids and the next-id counter are shared, so sections concatenated into
/// one fixture keep unique ids.
struct FugueAssembly {
  HarnessFixture* out = nullptr;
  SpanId* next_id = nullptr;
  /// Every already-placed note (thematic statements and figuration), so a line
  /// built later in the deterministic voice order reads what every earlier
  /// voice sounds at a tick: the figuration anchor picks a tone consonant with
  /// the concurrent theme tone and avoids parallel fifths and octaves against it.
  ThemeToneRegistry theme_tones;
  /// Episode strides drawn to host a suspension chain, in build order.
  std::vector<EpisodeChainSite> chain_sites = {};
  /// Each figuration bar whose head was set off its chord, as the wave writes it on the chord.
  std::vector<OnChordBar> on_chord_bars = {};
  /// Exits the countersubjects take from their leading tones, shared over the piece.
  LeadingToneExits exits = {};
};

/// @brief Position of a form among the forms that attach a fugue section.
///
/// The section's seed-driven layout reads the request seed advanced by one
/// subject period per ordinal, so two forms with equal section lengths never
/// state the same fugue at one seed.
///
/// @param form The requested form.
/// @return 1 for ToccataAndFugue, 2 for FantasiaAndFugue, 0 for every other form.
int fugueSectionOrdinal(FormType form);

/// @brief Append a three-voice fugue: exposition, entry/episode cycles on the
///        corpus interval table, coda.
///
/// Emits its own harmony, key areas and spans for bars
/// [first_bar, first_bar + bars); the home key is C in req.mode.
///
/// @param asm_ctx Assembly the section is written into.
/// @param first_bar First bar of the section in the piece.
/// @param bars Section length; at least kMinFugueSectionBars for a three-entry exposition.
/// @param req Resolved request; its form selects the section's seed rotation.
void appendFugueSection(FugueAssembly& asm_ctx, int first_bar, int bars,
                        const ResolvedRequest& req);

/// @brief Settle the free lines against the statements: local-key spelling,
///        theme inflections, handoffs, seams, parallels, unsupported
///        sevenths, suspensions and the lowest line's sevenths at bar heads.
///
/// @param asm_ctx Assembly whose free lines and harmony are settled in place.
/// @param first_bar Material and chords starting before this bar are left as
///        their builder wrote them.
void settleFugueSection(FugueAssembly& asm_ctx, int first_bar);

}  // namespace bach::composer

#endif  // BACH_COMPOSER_FORM_FUGUE_H
