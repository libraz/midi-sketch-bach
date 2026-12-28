#ifndef BACH_COMPOSER_ORNAMENT_PASS_H
#define BACH_COMPOSER_ORNAMENT_PASS_H

#include <cstdint>
#include <vector>

#include "composer/composer.h"
#include "composer/figuration.h"
#include "composer/harmonic_plan.h"
#include "composer/harness_fixture.h"
#include "composer/material.h"
#include "core/basic_types.h"

namespace bach::composer {

// Deterministic ornament post-pass for the composer subsystem.
//
// OPT-IN ONLY. This pass is NOT part of Composer::run and is NOT wired into
// any builder. The closure harness pins byte-identical Composer::run output,
// so ornamentation must be a separate step applied by callers AFTER run().
// Calling Composer::run alone reproduces the pinned outputs exactly.
//
// The pass is a pure function of its inputs (ComposeResult + OrnamentParams):
// every placement choice is derived from (seed, bar, voice) hashes, never from
// an RNG, so applyOrnamentPass(result, params, suspensions) is reproducible.
//
// Musical contract (port of the legacy ornament rules, composer-adapted):
//   * Candidate notes: duration >= a quarter note, not in `exempt_voices`,
//     not the lowest-sounding voice at their onset (the bass stays clean;
//     a single-voice piece has no bass, so the guard is multi-voice only),
//     not the voice's final attack (the resolution tone always sounds plain),
//     and the pitch must have a diatonic upper neighbour in `mode`.
//   * Inside the cadence window (the last two bars) only the TOP sounding
//     line is ornamented: simultaneous trills in two voices clash at the
//     alternation level.
//   * The cadential trill lands on the penultimate bar's cadential landing:
//     its longest top-line tone of a quarter or longer, on whichever beat it
//     starts (ties go to the later onset), for EVERY character (bypassing the
//     placement gate). A long one whose opening a guard refuses tries the
//     other opening.
//   * Interior section cadences (section_cadence_ticks) close an inner section
//     -- a fugue exposition, a toccata's free section -- and behave like the
//     final cadence: the bar's landing, chosen the same way, takes a short
//     trill while the lower voices stay plain. Bars at or past the final
//     cadence window are dropped (the final window wins).
//   * A trill starts on the upper auxiliary (Baroque standard; at a cadence
//     the upper tone is the 4-3 suspension over the dominant), alternates
//     upper/main, and ends main -> lower neighbour -> main (the Nachschlag
//     always turns from the main tone).
//   * Long trills (>= half note) open with a held upper-neighbour
//     appoggiatura (appuy, max(span/4, eighth) capped at a half note) before
//     the alternation; long CADENCE trills deterministically alternate
//     between that appuy opening and the von-unten doppelt-cadence opening
//     (a lower -> main two-note prefix), keyed by the placement hash.
//   * Trill pacing follows tempo: 32nd-note alternation at bpm <= 100,
//     16th-note alternation above. Long trills (longer than a quarter) always
//     pace at sixteenths -- a stately alternation, not a buzz.
//   * Beyond the trill the pass carries the Explication vocabulary --
//     mordent (main-lower-main), appoggiatura (the upper neighbour leans for
//     half the note's value, two thirds when dotted, then resolves), turn
//     (upper-main-lower in 32nds, then the held main tone), and slide (two
//     rising 32nds from the diatonic third below). Which figure decorates
//     which site class is the character's design table:
//       Severe   : boundary -> appoggiatura; interior -> nothing (its only
//                  interior trill is the section-cadence site above).
//       Noble    : boundary -> appoggiatura on a matched approach (falling-
//                  third gap / stepwise descent), turn otherwise; interior ->
//                  turn on half-or-longer tones (no interior trill outside
//                  the section-cadence site).
//       Restless : boundary -> short trill (quarter-or-longer tones) /
//                  mordent (shorter); interior -> downbeat mordent.
//       Playful  : boundary -> slide under a rising-leap approach / turn
//                  (long tones) / mordent (quarters and eighths); interior -> inner trill
//                  on strong-beat quarter-or-longer tones every other bar,
//                  slide under leap arrivals, downbeat quarter mordent.
//     Approach-matched figures carry their own placement-hash quantile gate;
//     design-value figures run through the generic deterministic gate.
//     Placement priority on a contested note: cadential trill > appoggiatura
//     > turn > slide > mordent.
//   * The ornament subdivides ONLY the original note's [start, start+dur)
//     span: total piece duration never changes, and no ornament tone leaves
//     the original note's diatonic neighbourhood or crosses above the
//     next-higher voice's concurrent pitch.
//   * No tone a figure adds forms a perfect-motion fault or a cross relation with
//     another voice, heard across a rest shorter than two bars as well as without
//     one. An auxiliary that would contradict an inflection another voice sounds
//     takes that inflection where a step of the figure still reaches it; any other
//     such figure is not placed.
//
// Density (number of ornaments placed) is driven by the character's
// ornament_density (CharacterProfile) scaled by instrument:
//   density 0 -> the mandatory cadence trill plus one boundary figure per
//                8 bars (appoggiatura; mordent for Restless and Playful).
//   density 1+ -> + the character's boundary and interior vocabulary above;
//                every density-0 site stays a site, so density never removes
//                one.
// Instrument scaling: Harpsichord +1 (cap 2); Violin/Cello/Guitar -1 (min 0);
// Organ/Piano unchanged.
// Per-form exceptions (wired by the product callers):
//   * skeleton_exempt_voices -- the embellished cantus firmus (BWV 659 type).
//     Bar-head onsets are the immutable skeleton and always stay plain; only
//     within-bar tones of a quarter or longer may carry a turn (short trill
//     for Restless). Severe keeps the WHOLE line plain (the Orgelbuechlein
//     subtype), so both chorale subtypes are selected by character.
//   * aria_end_tick -- the Goldberg opening aria is an ornament showcase:
//     long tones starting before this tick take an appoggiatura or turn for
//     every character, one density tier above their normal grammar.
//   * Pedal-solo mordent -- the clean-bass guard is lifted ONLY while no
//     other voice sounds at the onset: a solo pedal entry may take a downbeat
//     mordent (the organ-toccata idiom); the bass under ensemble texture
//     stays plain as before.
//   * Climax uplift -- inside [climax_start_tick, climax_end_tick) the
//     ornament density rises one tier (cap 2) and the generic placement gate
//     opens more often, so decoration intensifies exactly where the macro
//     energy arc peaks: resolveFixtureOrnamentContext opens the window on
//     macroArcClimaxTick, the tick the registration peak uses.
//     climax_end_tick == 0 disables the window.
//   * tonic_arrival_ticks -- bar heads the form wrote again for a rising leading
//     tone: no figure opens on a ninth or fourth over the bass there, and the
//     lower auxiliary of the tonic is that leading tone. At the next bar head a
//     trill the voice would leap into on such a tone opens on its written one.
//   * aimed_trill_ticks -- tones whose cadence trill the form led its line into:
//     a step down into it does not turn the opening its placement hash gives.
struct OrnamentParams {
  SubjectCharacter character = SubjectCharacter::Severe;  // density via CharacterProfile.
  InstrumentType instrument = InstrumentType::Organ;      // density scaling, compass.
  Key tonic = Key::C;                                     // output key the compass is read in.
  detail::Mode mode = detail::Mode::Major;                // scale for neighbour tones.
  std::uint32_t seed = 0;                                 // deterministic placement.
  Tick ticks_per_bar = kTicksPerBar;                      // meter (3/4 forms pass 1440).
  std::uint8_t ts_numerator = 4;                          // actual beat grid for strong-beat sites.
  MeterProfile meter_profile = MeterProfile::StandardTriple;
  const HarmonicPlan* harmonic_plan = nullptr;                // non-owning local tonal context.
  const std::vector<PedalPointDecl>* pedal_points = nullptr;  // non-owning declared pedals.
  std::uint16_t bpm = 72;                       // trill pacing (32nds <= 100 < 16ths).
  std::vector<VoiceId> exempt_voices;           // ground carriers: never ornamented.
  std::vector<VoiceId> skeleton_exempt_voices;  // CF: bar heads immutable, body free.
  Tick aria_end_tick = 0;                       // Goldberg aria uplift (0 = none).
  Tick climax_start_tick = 0;                   // climax uplift window start.
  Tick climax_end_tick = 0;                     // window end, exclusive (0 = none).
  std::vector<Tick> section_cadence_ticks;      // interior section-cadence bar starts (0 = none).
  std::vector<Tick> tonic_arrival_ticks;        // heads where a leading tone now rises, in order.
  std::vector<Tick> aimed_trill_ticks;          // trills a step into them does not turn, in order.
};

/**
 * @brief Fill the fixture-derived half of an OrnamentParams.
 *
 * Meter, harmonic context, the voices a form exempts from decoration, the
 * Goldberg aria window, the interior section cadences and the climax window are
 * all properties of the built fixture rather than of the caller's surface, and
 * getting any of them wrong changes which notes ship. Resolving them in one
 * place is what keeps a second caller -- a measurement of the shipped note
 * array, another front end -- from describing music the product does not
 * produce.
 *
 * The caller keeps the choices the fixture cannot know: character, instrument,
 * mode, seed and tempo.
 *
 * @param fixture Built form fixture (harmony, voice plan, section metadata).
 * @param form Form being composed (selects the aria window).
 * @param total_ticks Length of the composed notes, used only for the climax
 *                    fallback window when the form declares none.
 * @param params Destination; its caller-owned fields are left untouched.
 */
void resolveFixtureOrnamentContext(const HarnessFixture& fixture, FormType form,
                                   std::uint32_t total_ticks, OrnamentParams* params);

/**
 * @brief Resolve the effective ornament-density tier for a request.
 *
 * Combines the character's base ornament_density (0..2) with the instrument
 * scaling (Harpsichord +1, plucked/bowed strings -1, others 0) and clamps the
 * result to [0, 2]. Exposed so callers and tests can reason about the density
 * matrix without re-deriving it.
 *
 * @param character Subject character (selects the base density).
 * @param instrument Instrument (selects the density delta).
 * @return Effective density tier in [0, 2].
 */
std::uint8_t effectiveOrnamentDensity(SubjectCharacter character, InstrumentType instrument);

/**
 * @brief Apply the deterministic ornament pass to a composed result in place.
 *
 * Decorates eligible notes of `result` with trills / mordents per the musical
 * contract documented on OrnamentParams. The pass keeps `result.notes`,
 * `result.provenance`, and `result.tracks` mutually consistent: every replaced
 * candidate expands into its ornament sub-notes in all three views, provenance
 * stays index-parallel with notes, and ornament sub-notes carry
 * NoteSource::Ornament. `result.validation` keeps its verdict and findings, but its
 * texture_metrics and Shipped strong-beat tally (when `params.harmonic_plan` is set) are
 * recomputed for the ornamented notes (re-run the
 * Validator separately to confirm the ornamented line still passes).
 *
 * Idempotent: a result that already carries NoteSource::Ornament notes is
 * returned unchanged, so applying the pass twice equals applying it once.
 *
 * @param result The composed result to ornament in place.
 * @param params Ornament configuration (character, instrument, mode, seed,
 *               meter, exempt voices).
 * @param declared_suspensions The piece's declared suspensions (pass the fixture's
 *               `material.suspension_patterns`; empty when none are declared). The
 *               held span and resolution onset of each stay plain, as does any note
 *               carrying a suspension rule bit.
 */
void applyOrnamentPass(ComposeResult& result, const OrnamentParams& params,
                       const std::vector<SuspensionPattern>& declared_suspensions);

/**
 * @brief Deterministic placement hash keyed by (seed, bar, voice).
 *
 * Pure SplitMix64-style mix (no RNG) that drives every placement choice in the
 * pass. Exposed so form builders can predict a landing's ornament before the
 * pass runs.
 *
 * @param seed Piece seed.
 * @param bar Zero-based bar index of the ornamented note.
 * @param voice Voice carrying the ornamented note.
 * @return 64-bit placement hash.
 */
std::uint64_t placementHash(std::uint32_t seed, int bar, VoiceId voice);

/**
 * @brief Whether a long cadence trill opens with the von-unten doppelt-cadence.
 *
 * Selects the lower-turn-note opening over the appuy (upper-neighbour) opening
 * from a single bit of placementHash(seed, bar, voice). Pure and the single
 * source of that choice; exposed so a form builder can vet a landing's closing
 * seam against the opening the pass will actually pick.
 *
 * @param seed Piece seed.
 * @param bar Zero-based bar index of the trilled landing tone.
 * @param voice Voice carrying the landing tone.
 * @return True when the trill opens on its lower turn note.
 */
bool cadenceTrillOpensVonUnten(std::uint32_t seed, int bar, VoiceId voice);

}  // namespace bach::composer

#endif  // BACH_COMPOSER_ORNAMENT_PASS_H
