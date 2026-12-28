#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <optional>
#include <utility>
#include <vector>

#include "composer/arc.h"
#include "composer/cadenced_progression.h"
#include "composer/character_profile.h"
#include "composer/counterpoint_budget.h"
#include "composer/delayed_resolution.h"
#include "composer/figuration.h"
#include "composer/figuration_palette.h"
#include "composer/form_builders.h"
#include "composer/harness_fixture.h"
#include "composer/leading_tone_arrival.h"
#include "composer/material.h"
#include "composer/material_pair_guard.h"
#include "composer/minor_material.h"
#include "composer/rule_helpers.h"
#include "composer/span.h"
#include "composer/texture_helpers.h"
#include "composer/voice_intent.h"
#include "core/basic_types.h"
#include "core/instrument_program.h"
#include "core/pitch_utils.h"
#include "core/seed_decision.h"

namespace bach::composer {

// ---------------------------------------------------------------------------
// Ground-bass variation forms: chaconne (4-bar ground, 3/4, three voices) and
// passacaglia (8-bar ground, 3/4, built by buildPassacagliaForm via
// buildPassacagliaThreeVoice), generalised over length / mode / character / arc.
//
// Chaconne layout:
//   - V2 = the immutable ground bass, decorated within the bar but with the
//     structural tone on every bar head, replayed by the GroundCarrier branch
//     (ground_bass_immutable stays clean); the final bar is a coda extension.
//   - V1 = a middle line realising the chords the ground implies, written after
//     both outer lines (TrioVoiceCarrier).
//   - V0 = one variation block per cycle riding well ABOVE the ground, so
//     V0 >= V1 >= V2 holds at every shared tick (no voice crossing). Block
//     density, register, and figure orientation are arc-driven and seed-
//     deterministic; the single climax cycle (arc.is_climax) is the densest
//     block and carries the climax flag so ClimaxPlaced fires.
//
// 3/4 bar math: ticks_per_bar = 1440 (3 quarter beats). The scalar wave is
// built per bar with m = 3 * notes_per_beat notes. Every tick the builders
// compute is derived from ticks_per_bar = spec.ticksPerBar(); the form-director
// stamps the matching 3/4 meter onto the returned fixture's HarmonicPlan, so
// the candidate-search replay and the validator both read 1440-tick bars.
//
// Determinism: everything is a pure function of (seed, cycle index). No RNG.
// ---------------------------------------------------------------------------

namespace {

// Variation figuration palettes (design tables): the pattern idiom each
// non-climax, non-ground variation cycle takes, rotated by (seed + cycle) so
// consecutive cycles alternate idioms. Cycle 0 (the Ground-role establishing
// statement) and the climax cycle are design values and bypass the rotation:
// the chaconne climax is the densest sawtooth, the passacaglia climax the
// densest scalar wave (each form's established peak texture).
//
// Neither palette carries kArpeggio: broken-chord cycles raise the
// melodic-interval cost (the dominant scorer feature). The chaconne has
// always sat close to the model threshold; the passacaglia's former headroom
// is now spent on the held cadential landing (long closing tones carry fewer
// of the stepwise events the corpus distribution rewards), so its rotation
// likewise keeps to the stepwise idioms.
constexpr PatternKind kChaconnePalette[3] = {PatternKind::kSawtooth, PatternKind::kScalarWave,
                                             PatternKind::kFiguraCorta};
constexpr PatternKind kPassacagliaPalette[4] = {PatternKind::kScalarWave, PatternKind::kSawtooth,
                                                PatternKind::kFiguraCorta, PatternKind::kSawtooth};

// Octave lift applied to the passacaglia V0 sawtooth / figura corta center so
// their center +/- octave anchor band stays above the V1 counter-figuration
// band (the scalar-wave band [60, 79] clears it by construction; the
// center-based patterns start an octave lower without this lift).
constexpr int kPassV0CenterLift = 12;

// Cycle length (bars) per ground-variation form: chaconne = 4-bar ground,
// passacaglia = 8-bar ground. Matches FormSpec::snap_bars for each form.
constexpr int kChaconneCycleBars = 4;
constexpr int kPassacagliaCycleBars = 8;

/**
 * @brief Emit the ground bass for every statement of the piece.
 *
 * Every bar holds its structural tone for the whole bar, so each statement
 * repeats the declared events exactly. The material carries the full line, and
 * the caller declares its cycle length separately for ground analysis; the
 * replay branch emits this material once.
 *
 * @param out Receives the ground, appended in time order.
 * @param total_bars Bars in the piece.
 * @param cycle_bars Bars per ground statement.
 * @param ground_pitch The cycle-relative structural tones, one per bar.
 */
void appendGroundStatements(std::vector<MaterialNote>& out, int total_bars, int cycle_bars,
                            const std::vector<std::uint8_t>& ground_pitch) {
  for (int bar = 0; bar < total_bars; ++bar) {
    MaterialNote gnote;
    gnote.start_tick = static_cast<Tick>(bar) * kTicksPerBar34;
    gnote.duration = kTicksPerBar34;
    gnote.pitch = ground_pitch[static_cast<std::size_t>(bar % cycle_bars)];
    out.push_back(gnote);
  }
}

/**
 * @brief The ground tone sounding on every beat of a window.
 * @param ground The emitted ground line for the whole piece, in time order.
 * @param start_tick First tick of the window.
 * @param bars Bars in the window.
 * @return Three tones per bar. A beat inside a held tone reports that tone, so
 *         the voices written over the ground read it at the grain a decorated
 *         statement moves at rather than at bar grain.
 */
std::vector<std::uint8_t> groundBeatTones(const std::vector<MaterialNote>& ground, Tick start_tick,
                                          int bars) {
  std::vector<std::uint8_t> tones(static_cast<std::size_t>(bars) * 3, 0);
  std::uint8_t last = ground.empty() ? 0 : ground.front().pitch;
  for (std::size_t idx = 0; idx < tones.size(); ++idx) {
    const Tick tick = start_tick + static_cast<Tick>(idx) * kTicksPerBeat;
    for (const MaterialNote& note : ground) {
      if (note.start_tick <= tick && tick < note.start_tick + note.duration)
        last = note.pitch;
    }
    tones[idx] = last;
  }
  return tones;
}

/// @brief Whether the ground and one line above it reach a perfect interval by
///        a forbidden motion anywhere in [from_tick, to_tick].
///
/// Sampled at the union of the two lines' onsets, which is the succession a
/// listener hears and the pairing the counterpoint audit reads.
bool formsPerfectMotionAgainst(const std::vector<MaterialNote>& ground,
                               const std::vector<MaterialNote>& upper, Tick from_tick,
                               Tick to_tick) {
  std::vector<Tick> onsets;
  for (const std::vector<MaterialNote>* line : {&ground, &upper}) {
    for (const MaterialNote& note : *line) {
      if (note.start_tick >= from_tick && note.start_tick <= to_tick)
        onsets.push_back(note.start_tick);
    }
  }
  std::sort(onsets.begin(), onsets.end());
  onsets.erase(std::unique(onsets.begin(), onsets.end()), onsets.end());
  int prev_low = -1;
  int prev_high = -1;
  for (const Tick tick : onsets) {
    const int low = soundingMaterialPitch(ground, tick);
    const int high = soundingMaterialPitch(upper, tick);
    if (low >= 0 && high >= 0 && prev_low >= 0 && prev_high >= 0 &&
        (formsPerfectParallel(prev_high, high, prev_low, low) ||
         formsAntiParallelPerfect(prev_high, high, prev_low, low) ||
         formsBattuta(prev_high, high, prev_low, low))) {
      return true;
    }
    prev_low = low;
    prev_high = high;
  }
  return false;
}

/**
 * @brief Join statement-sized note vectors into one time-ordered line per voice.
 * @param parts Each part's voice and notes; a voice may own several parts.
 * @return One line per distinct voice, in first-seen voice order.
 */
std::vector<std::vector<MaterialNote>> joinLinesByVoice(
    const std::vector<std::pair<VoiceId, const std::vector<MaterialNote>*>>& parts) {
  std::vector<VoiceId> voices;
  std::vector<std::vector<MaterialNote>> lines;
  for (const auto& [voice, notes] : parts) {
    const auto found = std::find(voices.begin(), voices.end(), voice);
    const std::size_t slot = static_cast<std::size_t>(found - voices.begin());
    if (found == voices.end()) {
      voices.push_back(voice);
      lines.emplace_back();
    }
    lines[slot].insert(lines[slot].end(), notes->begin(), notes->end());
  }
  for (std::vector<MaterialNote>& line : lines) {
    std::stable_sort(line.begin(), line.end(),
                     [](const MaterialNote& lhs, const MaterialNote& rhs) {
                       return lhs.start_tick < rhs.start_tick;
                     });
  }
  return lines;
}

/**
 * @brief Withdraw a bar's diminution wherever it walks into a voice above it.
 *
 * The decoration is written before the voices over the ground, so those voices
 * are vetted against a bass that already moves inside the bar. Withdrawing a
 * decoration afterwards only leaves the bass more static under them, and a held
 * tone moves obliquely against everything, so no placement this pass reverts can
 * turn a clean succession into a fault WITHIN the bar. A withdrawn bar returns
 * to the plain sustained statement.
 *
 * That guarantee stops at the bar line. The decoration is the last tone of its
 * bar, so it is also what the next bar's first onset is heard against; taking it
 * back changes that reference and can turn a clean seam into a fault. A voice
 * written over the ground must therefore be vetted against the bar-head
 * skeleton -- what the bar keeps whether or not its decoration survives -- and
 * not against the decorated surface.
 *
 * @param ground The emitted ground line, edited in place.
 * @param upper The voices written above it, one continuous line per voice (see
 *        joinLinesByVoice), so the motion out of a statement's last bar is read
 *        against the next statement's first onset.
 * @param total_bars Bars in the piece.
 */
void withdrawClashingDiminution(std::vector<MaterialNote>& ground,
                                const std::vector<std::vector<MaterialNote>>& upper,
                                int total_bars) {
  for (int bar = 0; bar < total_bars; ++bar) {
    const Tick bar_start = static_cast<Tick>(bar) * kTicksPerBar34;
    const Tick bar_end = bar_start + kTicksPerBar34;
    std::size_t first = ground.size();
    std::size_t last = 0;
    for (std::size_t idx = 0; idx < ground.size(); ++idx) {
      if (ground[idx].start_tick >= bar_start && ground[idx].start_tick < bar_end) {
        first = std::min(first, idx);
        last = std::max(last, idx);
      }
    }
    if (first >= ground.size() || last == first)
      continue;  // an undecorated bar has nothing to withdraw.
    // One beat either side: the motions INTO the bar's first decorating tone and
    // OUT of its last are as much successions as the ones inside it.
    const Tick from_tick = bar_start >= kTicksPerBeat ? bar_start - kTicksPerBeat : 0;
    const Tick to_tick = bar_end + kTicksPerBeat;
    const auto clashes = [&](const std::vector<MaterialNote>& line) {
      for (const std::vector<MaterialNote>& voice : upper) {
        if (formsPerfectMotionAgainst(line, voice, from_tick, to_tick))
          return true;
      }
      return false;
    };
    if (!clashes(ground))
      continue;
    MaterialNote held = ground[first];
    held.duration = kTicksPerBar34;
    ground.erase(ground.begin() + static_cast<std::ptrdiff_t>(first),
                 ground.begin() + static_cast<std::ptrdiff_t>(last) + 1);
    ground.insert(ground.begin() + static_cast<std::ptrdiff_t>(first), held);
  }
}

/**
 * @brief Map an arc density tier (already character-biased and clamped 0..3)
 *        to a notes-per-beat subdivision.
 * @param tier Density tier in [0, 3].
 * @return Notes per beat: 0 -> quarter (1), 1 -> eighth (2), 2/3 -> sixteenth
 *         (4). Tiers 2 and 3 share the sixteenth subdivision; the climax block
 *         (tier 3) is separated from tier 2 by its is_climax flag, not by an
 *         even denser subdivision (sixteenths are already the running peak).
 */
int notesPerBeatForTier(int tier) {
  if (tier <= 0)
    return 1;
  if (tier == 1)
    return 2;
  return 4;
}

/**
 * @brief Highest composed-frame pitch a voice above the ground may take so the
 *        piece sounds inside its instrument's coded compass in the request key.
 *
 * The ground is immutable, so it fixes the whole-piece octave the output is
 * placed in: the lowest one that still holds the ground's lowest tone, which is
 * the one leaving the most room above it. The ceiling is the compass top read
 * back through that octave and the key offset.
 *
 * @param form The form, which names the instrument whose compass applies.
 * @param req The resolved request (key offset).
 * @param ground_pitch The ground table, in the composed frame.
 * @return The ceiling in the composed frame.
 */
int upperVoiceCeiling(FormType form, const ResolvedRequest& req,
                      const std::vector<std::uint8_t>& ground_pitch) {
  const int ground_low =
      static_cast<int>(*std::min_element(ground_pitch.begin(), ground_pitch.end()));
  return composedCompassWindow(defaultInstrumentForForm(form), req.key_transposition_semitones,
                               ground_low)
      .high;
}

/**
 * @brief Resolve the arc-driven density tier for a cycle, biased by character.
 * @param req The resolved request (supplies the arc curve and character).
 * @param cycle Cycle index in [0, cycle_count).
 * @return The density tier clamped to [0, 3]. The climax cycle is forced to the
 *         peak tier 3 by the arc itself; the character density_bias shifts the
 *         non-climax tiers up or down before clamping.
 */
int densityTierFor(const ResolvedRequest& req, std::size_t cycle) {
  const ArcPoint point = req.arc(cycle);
  int tier = static_cast<int>(point.density_tier) +
             static_cast<int>(detail::characterProfile(req.character).density_bias);
  if (tier < 0)
    tier = 0;
  if (tier > 3)
    tier = 3;
  return tier;
}

// Multi-wave energy arch. The shared arc (form_director) draws a single climax
// swell at ~80% of the piece with the density tier rising and then falling
// monotonically. BWV582's arch instead reads as TWO waves: an intermediate
// swell earlier in the span, then a terraced (stepped, not smoothly
// crescendoed) buildup into the final arch. These constants and helper add that
// second wave locally to the ground-variation builders without touching the
// shared arc.

// Below this cycle count the piece keeps the single-climax arc unchanged; only
// longer grounds have room for a genuine second wave.
constexpr int kMinCyclesForWave = 8;

// The final buildup is held non-decreasing across this many trailing cycles.
constexpr int kTerracedTailCycles = 3;

/**
 * @brief Cycle index of the intermediate swell (the earlier of the two waves).
 * @param cycle_count Number of ground statements in the piece.
 * @param climax_idx The arc's climax cycle index.
 * @return The swell cycle, or @p cycle_count (an out-of-range sentinel) when the
 *         piece is too short (< kMinCyclesForWave cycles) for a second wave.
 * @note Placed at ~60% of the span, but never closer than two cycles below the
 *       climax so the receding cycle just before the climax (the passacaglia
 *       rests its counter-figuration there) stays a genuine dip.
 */
std::size_t midWaveCycle(std::size_t cycle_count, std::size_t climax_idx) {
  if (static_cast<int>(cycle_count) < kMinCyclesForWave)
    return cycle_count;
  std::size_t idx = (cycle_count * 3) / 5;
  if (climax_idx >= 2 && idx > climax_idx - 2)
    idx = climax_idx - 2;
  return idx;
}

/**
 * @brief Shape one cycle's density tier into the two-wave energy arch.
 * @param base_tier The arc-resolved, character-biased tier for this cycle.
 * @param cycle The cycle index being resolved.
 * @param cycle_count Number of ground statements in the piece.
 * @param climax_idx The arc's climax cycle index.
 * @param mid_wave_idx The intermediate-swell cycle (midWaveCycle result).
 * @param climax_tier The resolved tier of the real climax cycle (a ceiling for
 *        the intermediate swell -- the second wave stays below the final arch).
 * @param prev_tier The resolved tier of the immediately preceding cycle, or a
 *        negative value at the first cycle.
 * @return The shaped tier, clamped to [0, 3].
 * @note Intermediate swell: at @p mid_wave_idx the tier is raised one step (a
 *       terraced peak, never above the climax cycle's tier). Terraced final
 *       buildup: over the last kTerracedTailCycles cycles the tier is held
 *       monotonically non-decreasing toward the close, so the arc steps up into
 *       the final arch instead of receding. These are design values, not a
 *       search; the climax cycle's forced tier is never lowered (prev_tier can
 *       only raise a later cycle, never a climax whose tier already dominates).
 */
int shapeWaveTier(int base_tier, std::size_t cycle, std::size_t cycle_count, std::size_t climax_idx,
                  std::size_t mid_wave_idx, int climax_tier, int prev_tier) {
  int tier = base_tier;
  if (cycle == mid_wave_idx && mid_wave_idx < cycle_count && cycle != climax_idx) {
    ++tier;
    if (tier > 3)
      tier = 3;
    if (tier > climax_tier)
      tier = climax_tier;
  }
  if (static_cast<int>(cycle_count) >= kMinCyclesForWave &&
      cycle + static_cast<std::size_t>(kTerracedTailCycles) >= cycle_count && prev_tier >= 0) {
    tier = std::max(tier, prev_tier);
  }
  return tier;
}

// Build the per-bar cycle plan for a ground table: the chord root tracks the
// ground pitch class bar by bar (quality = the diatonic triad quality on that
// degree), and the variation start tone is the ground pitch lifted by octaves
// into the C4-region band. This is the same root-tracks-bass mapping the
// historical variant-0 plans were written with, generalised to any diatonic
// ground table.
std::vector<CycleBar> planFromGround(const std::uint8_t* ground, std::size_t bars,
                                     bool minor_mode) {
  std::vector<CycleBar> plan;
  plan.reserve(bars);
  for (std::size_t i = 0; i < bars; ++i) {
    const std::uint8_t pc = static_cast<std::uint8_t>(ground[i] % 12u);
    int low = static_cast<int>(ground[i]);
    while (low < 50)
      low += 12;  // lift into the C4-region variation band.
    // A leading-tone bass (B) takes the dominant in first inversion (a G
    // chord over the B bass), matching the historical chaconne plan row
    // "{7, false, ...}, // V6: ground B (chord G)". The literal triad on B is
    // diminished (its fifth is a tritone against the bass), and "major-ising"
    // the root instead (B - D# - F#) injects two chromatic tones the scale
    // does not contain -- the chord-tone anchor paths that do not flatten
    // out-of-scale tones (consonantChordTone) then sound a D# against the
    // held B ground.
    const std::uint8_t root = (pc == 11) ? static_cast<std::uint8_t>(7) : pc;
    plan.push_back({root, detail::diatonicTriadMinor(root, minor_mode), low, pc});
  }
  return plan;
}

/// @brief Spell the cycle's dominant with its seventh.
///
/// The ground repeats, so the plan is read as a cycle: the closing bar's
/// successor is the bar that opens the next statement. That wrap is exactly
/// where a ground bass puts its dominant -- every table here ends on the fifth
/// degree and restarts on the tonic -- so reading the plan linearly, as a
/// through-composed section is read, would find no dominant at all.
///
/// `triad_only_bars` are cycle-relative. A bar that already carries a declared
/// suspension is one of them: the suspension is this form's accented dissonance,
/// authored with its own preparation and resolution and verified as a pattern,
/// and the search that installs it picks the tone under it from the bar's chord.
/// Spelling that same bar with a seventh moves the figuration the search reads
/// and can leave the cadence with no admissible suspension at all -- trading a
/// prepared dissonance the form is built on for an unprepared one it is not.
void markCycleDominantSevenths(std::vector<CycleBar>& plan, detail::Mode mode,
                               const std::vector<int>& triad_only_bars) {
  std::vector<detail::ChordSpec> spelling;
  spelling.reserve(plan.size());
  for (const CycleBar& bar : plan)
    spelling.push_back({bar.root_pc, bar.minor});
  markDominantSevenths(spelling, triad_only_bars, mode, /*cyclic=*/true);
  for (std::size_t bar = 0; bar < plan.size(); ++bar)
    plan[bar].seventh = spelling[bar].seventh;
}

// Lowest pitch the ground-parallel repair may relocate a V0 onset into: the C4
// region, where the variation sits above every lower voice. A cycle whose
// figuration is lifted by the arc raises the floor with it (see the repair's
// band_lo); the ceiling is the top of the instrument's compass.
constexpr int kV0RepairFloor = 60;

// The chaconne coda's dominant bass (G2): the tone the bass steps to on the
// penultimate bar's closing beat before stating the tonic under the final bar.
constexpr int kCodaBassDominant = 43;
// The chord over that bass: the approach into the coda's final tonic is spelled
// with its leading tone.
constexpr detail::ChordSpec kCodaDominantChord{7, false};

/// @brief Displace V0 beat onsets that form a moving-ground parallel perfect.
///
/// The variation palette emitters deliberately know nothing about the immutable
/// ground. Apply this once after either form has emitted a cycle so passacaglia
/// and chaconne share identical repair semantics.
///
/// EVERY beat onset is inspected, not only the bar head: the anchor rotation
/// decides which beat of the bar carries the chord root, so a root chain that
/// tracks the ground can sit on any beat of the metre.  Each onset is judged
/// against two references, and a replacement must clear both:
///   - the immediately preceding onset of this voice, which is the succession a
///     listener hears and the one the counterpoint audit reads; and
///   - the same beat of the previous bar, the chain the ground's bar-rate motion
///     turns into consecutive perfects at that metrical position.
///
/// @param form The form being built. A contrary-motion fault its gate closes is
///        never taken as a relocation: trading a fault the piece may ship for
///        one that fails it is not a repair.
/// @param band_lo Lowest pitch a relocation may take. The repair changes
///        register freely, so this floor is what keeps the variation above the
///        voices under it: a cycle the arc lifts must raise it by the same
///        shift, or a repaired onset drops into the middle voice's band.
/// @param band_hi Highest pitch a relocation may take: the top of the
///        instrument's compass.
/// @param every_voice_placed Whether the two contrary-motion faults may also be
///        repaired here. Every candidate is judged against the ground and
///        nothing else, so in a texture that still has a voice to come the
///        relocation is unverified against it. What decides whether the wider
///        remit is safe is how stable the ground under it is: a ground stated
///        plainly holds one tone across the beat the relocation lands on, so a
///        candidate cleared against it stays cleared, while a ground decorated
///        at every statement moves inside the bar and the same candidate is
///        cleared against a tone the bass is about to leave. Both forms state
///        their ground plainly for most of its statements and both take the
///        wider remit, which is what empties the contrary columns: the
///        arrival by downward leap onto an octave with the ground is otherwise
///        invisible to this scan, and it is the largest fault either form has
///        at a bar head.
/// @param ground_pitch The ground tone sounding on every beat of this block,
///        three entries per bar (groundBeatTones). A statement the diminution
///        decorates moves inside the bar, so the reference is per beat.
void scrubGroundParallels(std::vector<MaterialNote>& notes, Tick block_start,
                          const std::vector<std::uint8_t>& ground_pitch,
                          const std::vector<CycleBar>& cycle_bar_plan, const HarmonicPlan& harmony,
                          FormType form, int preceding_v0_bar_head, int preceding_ground_pitch,
                          int preceding_v0_last, int band_lo, int band_hi,
                          bool every_voice_placed = true) {
  const int cycle_bars = static_cast<int>(cycle_bar_plan.size());
  const bool anti_closed = counterpointRuleIsClosed(form, "anti_parallel_perfect");
  const bool battuta_closed = counterpointRuleIsClosed(form, "battuta");
  // Realized V0 pitch per beat: the previous bar's (the chain reference, seeded
  // at the cycle seam with the caller's closing bar head) and this bar's.
  int prior_beat_pitch[3] = {preceding_v0_bar_head, -1, -1};
  int prior_bar = -1;
  int beat_pitch[3] = {-1, -1, -1};
  int scanned_bar = -1;
  // The onset immediately before the one under test, with the ground tone held
  // under it -- the pair the perfect-motion audit samples. Seeded at the block
  // seam with the caller's closing onset, for the same reason the bar chain is:
  // the audit reads one continuous line, so the first onset of a block is not
  // the first onset of anything and leaving it unreferenced makes every seam a
  // hole. The ground under that closing onset is the previous block's last bar
  // tone, which is what preceding_ground_pitch carries.
  int previous_onset_pitch = preceding_v0_last;
  int previous_onset_ground = preceding_ground_pitch;
  for (std::size_t i = 0; i < notes.size(); ++i) {
    const Tick tick = notes[i].start_tick;
    const Tick offset = tick - block_start;
    const int bar = static_cast<int>(offset / kTicksPerBar34);
    if (bar < 0 || bar >= cycle_bars)
      continue;
    if (bar != scanned_bar) {
      if (scanned_bar >= 0) {
        for (int beat = 0; beat < 3; ++beat)
          prior_beat_pitch[beat] = beat_pitch[beat];
        prior_bar = scanned_bar;
      }
      for (int& pitch_at_beat : beat_pitch)
        pitch_at_beat = -1;
      scanned_bar = bar;
    }
    const Tick tick_in_bar = offset - static_cast<Tick>(bar) * kTicksPerBar34;
    // The ground is read at the grain it moves at. A statement the diminution
    // decorates changes tone inside the bar, so a bar-grain reference would vet
    // the figuration against a tone the bass has already left -- the succession
    // the audit hears is the one against the tone actually sounding here.
    const int ground_now = static_cast<int>(
        ground_pitch[static_cast<std::size_t>(bar) * 3 + tick_in_bar / kTicksPerBeat]);
    const int pitch = static_cast<int>(notes[i].pitch);
    if (tick_in_bar % kTicksPerBeat != 0) {
      previous_onset_pitch = pitch;  // sub-beat fill: never an anchor position.
      previous_onset_ground = ground_now;
      continue;
    }
    const int beat = static_cast<int>(tick_in_bar / kTicksPerBeat);
    // Same beat of the previous bar, at the same grain.
    const int prior_bar_ground =
        prior_bar >= 0 ? static_cast<int>(ground_pitch[static_cast<std::size_t>(prior_bar) * 3 +
                                                       static_cast<std::size_t>(beat)])
                       : preceding_ground_pitch;
    // Either reference alone leaves a real chain in place: the bar-to-bar chain
    // is invisible to the preceding onset when the two are inside one held
    // ground tone, and the audited succession is invisible to the chain when the
    // figuration turns between them.
    //
    // Ranked, not pooled. Over a ground that rises while the figuration falls,
    // the same-direction test alone is nearly blind: the two lines here almost
    // never move together, so what the audit hears as a perfect arrival reaches
    // it by contrary motion -- as a battuta when the figuration leaps down onto
    // it, as an anti-parallel when the two exchange one perfect interval for
    // another. Folding those into the boolean would be worse than leaving them
    // out, because a candidate search that cannot find a fully clean tone keeps
    // the ORIGINAL, and some originals are true parallels. The rank instead
    // lets a replacement be accepted for being less bad.
    const auto groundFaultRank = [&](int candidate) {
      const int reference[2][2] = {{previous_onset_pitch, previous_onset_ground},
                                   {prior_beat_pitch[beat], prior_bar_ground}};
      int worst = 0;
      for (const auto& pair : reference) {
        if (formsPerfectParallel(pair[0], candidate, pair[1], ground_now))
          return 3;
        if (!every_voice_placed)
          continue;
        if (formsAntiParallelPerfect(pair[0], candidate, pair[1], ground_now))
          worst = std::max(worst, 2);
        else if (formsBattuta(pair[0], candidate, pair[1], ground_now))
          worst = std::max(worst, 1);
      }
      return worst;
    };
    // The rank orders the faults by how they sound; the gate orders them by
    // what the form may ship, and the two disagree where a form closes a mild
    // class and leaves a harsher one open. A relocation into a closed class
    // would be accepted as the lesser fault and then fail the piece.
    const auto formsClosedFault = [&](int candidate) {
      if (!anti_closed && !battuta_closed)
        return false;
      const int reference[2][2] = {{previous_onset_pitch, previous_onset_ground},
                                   {prior_beat_pitch[beat], prior_bar_ground}};
      for (const auto& pair : reference) {
        if (anti_closed && formsAntiParallelPerfect(pair[0], candidate, pair[1], ground_now))
          return true;
        if (battuta_closed && formsBattuta(pair[0], candidate, pair[1], ground_now))
          return true;
      }
      return false;
    };
    const int original_rank = groundFaultRank(pitch);
    const int prev_pitch = previous_onset_pitch;
    if (original_rank == 0) {
      beat_pitch[beat] = pitch;
      previous_onset_pitch = pitch;
      previous_onset_ground = ground_now;
      continue;
    }

    const CycleBar& plan = cycle_bar_plan[static_cast<std::size_t>(bar)];
    const int chord_third = plan.minor ? 3 : 4;
    // The relocation targets are the bar's chord tones, the declared seventh
    // among them. Reading a bare triad here leaves the repair a strictly
    // narrower set than the emitters it is repairing were given, and on a
    // dominant bar the tone it is missing is the one that clears a fault the
    // triad cannot: every triad tone of a dominant sits a perfect interval or a
    // third from the ground it is the bass of, while the seventh sits a seventh
    // away and so can never itself arrive as a perfect.
    const int chord_pc[4] = {
        plan.root_pc % 12, (plan.root_pc + chord_third) % 12, (plan.root_pc + 7) % 12,
        detail::chordSeventhPc(detail::ChordSpec{plan.root_pc, plan.minor, true})};
    const int chord_tones = plan.seventh ? 4 : 3;
    const auto isRelocationTarget = [&](int candidate) {
      const int pitch_class = ((candidate % 12) + 12) % 12;
      for (int tone = 0; tone < chord_tones; ++tone) {
        if (pitch_class == chord_pc[tone])
          return true;
      }
      return false;
    };
    const int melodic_prev = i > 0 ? static_cast<int>(notes[i - 1].pitch) : -1;
    const int melodic_prev2 = i > 1 ? static_cast<int>(notes[i - 2].pitch) : -1;
    const int next_pitch = (i + 1 < notes.size()) ? static_cast<int>(notes[i + 1].pitch) : -1;
    // A bar head may take its chord tone in another octave, which is what lets
    // this repair reach a clean tone at all. What it may not do is leave two
    // leaps in a row: a relocation that lands a fifth or more from its
    // neighbour on both sides -- or a fifth from a neighbour that was already
    // reached by one -- buys a contrapuntal blemish with a hole in the melody,
    // and the line is the thing the listener follows. The two triples this can
    // form are the only ones the move is responsible for; anything further out
    // was already there.
    constexpr int kLeap = 7;
    const auto leavesConsecutiveLeaps = [&](int candidate) {
      const bool into_leap = melodic_prev >= 0 && std::abs(candidate - melodic_prev) >= kLeap;
      const bool out_leap = next_pitch >= 0 && std::abs(next_pitch - candidate) >= kLeap;
      if (into_leap && out_leap)
        return true;
      const bool before_leap = melodic_prev2 >= 0 && melodic_prev >= 0 &&
                               std::abs(melodic_prev - melodic_prev2) >= kLeap;
      return before_leap && into_leap;
    };
    bool placed = false;
    // How far the onset may travel depends on where it sits in the bar. A bar
    // head is a structural arrival, and taking the chord tone in another octave
    // there is idiomatic -- restricting a downbeat to its neighbours' stepwise
    // contour leaves a large class of structural parallels untouched. An onset
    // inside the bar is a note of a running figure, so it may only be exchanged
    // for a tone a step away: the line keeps its conjunct surface, and if no
    // neighbour works the parallel stands. A repair that trades a contrapuntal
    // blemish for a hole in the melody is not a repair.
    const int max_displacement = (beat == 0) ? band_hi - band_lo : 2;
    // The local key as spelled under the chord at the onset (detail::spellScale).
    const auto inSpelledScaleAt = [&](int cand, Tick at) {
      const rule_helpers::KeyContext key = rule_helpers::keyAt(harmony, at);
      return detail::inSpelledScale(cand, key.tonic_pc,
                                    key.is_minor ? detail::Mode::Minor : detail::Mode::Major,
                                    rule_helpers::chordPcsAt(harmony, at));
    };
    const auto createsAugmentedSecond = [&](int from, int to) {
      return detail::isAugmentedSecondClass(
          from, to, 0, harmony.is_minor ? detail::Mode::Minor : detail::Mode::Major);
    };
    // Cleanest first, and never worse than what is already there: the triad
    // tier and the contextual-scale tier below are both re-offered at each
    // accept level, so a clean scale tone is preferred over a triad tone that
    // only downgrades the fault.
    // The leap constraint is a preference, not a veto. Held as a veto it refuses
    // every candidate at some onsets and the fault stands -- and where the fault
    // was what a later gate reads, the piece stops composing at all. So the whole
    // ladder is walked once refusing a relocation that leaves two leaps in a row,
    // and only if nothing at all was placed is it walked again allowing one.
    for (int leap_pass = 0; leap_pass < 2 && !placed; ++leap_pass) {
      const bool leap_veto = leap_pass == 0;
      for (int accept = 0; accept < original_rank && !placed; ++accept) {
        for (int dist = 1; dist <= max_displacement && !placed; ++dist) {
          for (int cand : {pitch + dist, pitch - dist}) {
            if (!isRelocationTarget(cand)) {
              continue;
            }
            // The declared seventh is the one chord tone whose dissonance against
            // the ground is the harmony rather than a fault, so it is the one
            // relocation target the consonance filter must not reject.
            //
            // Every other candidate is read with the bass table, the ground being
            // the lowest voice of this texture: a perfect fourth over it is a
            // dissonance, not the consonance the upper-voice table calls it. The
            // grounds in the tables here root every bar on the tone the chord is
            // built from, so no chord tone is a fourth above one and the two
            // tables agree on every candidate this repair actually sees. They
            // stop agreeing the moment a ground states a bar on anything but its
            // root, which is a change to a table rather than to this code.
            const bool is_declared_seventh = plan.seventh && ((cand % 12) + 12) % 12 == chord_pc[3];
            if (cand < band_lo || cand > band_hi || cand == prev_pitch ||
                (!is_declared_seventh &&
                 !rule_helpers::isConsonantAboveBass(static_cast<std::uint8_t>(cand),
                                                     static_cast<std::uint8_t>(ground_now)))) {
              continue;
            }
            if ((melodic_prev >= 0 && createsAugmentedSecond(melodic_prev, cand)) ||
                (next_pitch >= 0 && createsAugmentedSecond(cand, next_pitch))) {
              continue;
            }
            if (leap_veto && leavesConsecutiveLeaps(cand)) {
              continue;
            }
            if (groundFaultRank(cand) > accept || formsClosedFault(cand)) {
              continue;
            }
            notes[i].pitch = static_cast<std::uint8_t>(cand);
            placed = true;
            break;
          }
        }
        // At a leading-tone bass the structural triad is deliberately a dominant
        // in first inversion.  If all of those tones would retain the fault, use
        // another contextual scale tone that is still consonant above the bass
        // rather than leave the perfect motion in place.
        for (int dist = 1; dist <= max_displacement && !placed; ++dist) {
          for (int cand : {pitch + dist, pitch - dist}) {
            if (cand < band_lo || cand > band_hi || cand == prev_pitch ||
                !rule_helpers::isConsonantInterval(cand - ground_now) ||
                !inSpelledScaleAt(cand, tick) ||
                (melodic_prev >= 0 && createsAugmentedSecond(melodic_prev, cand)) ||
                (next_pitch >= 0 && createsAugmentedSecond(cand, next_pitch)) ||
                (leap_veto && leavesConsecutiveLeaps(cand)) || groundFaultRank(cand) > accept ||
                formsClosedFault(cand)) {
              continue;
            }
            notes[i].pitch = static_cast<std::uint8_t>(cand);
            placed = true;
            break;
          }
        }
      }
    }
    // Whether the onset was relocated or had to keep its pitch, it becomes the
    // reference both chains read from here on.
    beat_pitch[beat] = static_cast<int>(notes[i].pitch);
    previous_onset_pitch = static_cast<int>(notes[i].pitch);
    previous_onset_ground = ground_now;
  }
}

int pitchAtBarHead(const std::vector<MaterialNote>& notes, Tick tick) {
  for (const MaterialNote& note : notes) {
    if (note.start_tick == tick)
      return static_cast<int>(note.pitch);
  }
  return -1;
}

// ---------------------------------------------------------------------------
// Middle-voice machinery. Both ground forms carry a line between the variation
// and the ground that realises the harmony the ground implies;
// appendCounterFiguration writes it, and each form supplies its own register
// band. The passacaglia's three-voice assembly (resolveVoiceSchedule and
// buildPassacagliaThreeVoice) is reached only from buildPassacagliaForm.
// ---------------------------------------------------------------------------

// Register band for the passacaglia principal variation (V0): C4-C5 region, well
// above the middle counter-figuration (V1) and the ground (V2). The wave folds
// inside this band so the line never crosses below V1.
constexpr int kPassV0BandLo = 60;  // C4.
constexpr int kPassV0BandHi = 79;  // G5.

// Register band for the passacaglia counter-figuration (V1): C3-B3 region, kept
// strictly between V0 (>= C4) and the ground (<= C3) so voice_crossing never
// fires (lower voice index sounds higher).
constexpr int kPassV1BandLo = 48;  // C3.
constexpr int kPassV1BandHi = 59;  // B3.

/// @brief The harmony one ground bar gives the middle line, as the line spells it.
///
/// A triad tone the scale does not spell under the chord flattens onto it (the V0
/// anchor policy in barAnchorPitchClasses); V0 spells the minor dominant with its
/// leading tone, so this line does too. The declared seventh joins the set:
/// reading a bare triad here while the beat anchor reads four tones would let the
/// escape push the line off a seventh the selector deliberately placed, or judge
/// the chord spent while one of its tones was still free.
struct CounterBarHarmony {
  detail::ChordSpec chord;
  int chord_pc[4] = {0, 0, 0, 0};
  int chord_tones = 3;

  bool contains(int midi) const {
    const int pcl = ((midi % 12) + 12) % 12;
    for (int tone = 0; tone < chord_tones; ++tone) {
      if (pcl == chord_pc[tone])
        return true;
    }
    return false;
  }
};

CounterBarHarmony counterBarHarmony(const CycleBar& plan, detail::Mode mode) {
  CounterBarHarmony harmony;
  detail::ChordSpec& chord = harmony.chord;
  chord.root_pc = plan.root_pc;
  chord.minor = plan.minor;
  chord.seventh = plan.seventh;
  const int chord_third = chord.minor ? 3 : 4;
  const int tones[4] = {chord.root_pc % 12, (chord.root_pc + chord_third) % 12,
                        (chord.root_pc + 7) % 12, detail::chordSeventhPc(chord)};
  for (int tone = 0; tone < 4; ++tone) {
    harmony.chord_pc[tone] =
        detail::inScale(tones[tone], mode, &chord) ? tones[tone] : (tones[tone] + 11) % 12;
  }
  harmony.chord_tones = chord.seventh ? 4 : 3;
  return harmony;
}

/// The lines a form withdraws its middle voice against, bar by bar, once written.
struct MiddleLineWithdrawal {
  const std::vector<MaterialNote>* upper = nullptr;   ///< The variation over the line.
  const std::vector<MaterialNote>* ground = nullptr;  ///< The ground's bar-head skeleton.
};

/// @brief Whether the middle line reaches a perfect interval by a forbidden motion
///        against either neighbour anywhere in [from_tick, to_tick].
bool withdrawsForMotion(const std::vector<MaterialNote>& line, const MiddleLineWithdrawal& gate,
                        Tick from_tick, Tick to_tick) {
  return formsPerfectMotionAgainst(line, *gate.upper, from_tick, to_tick) ||
         formsPerfectMotionAgainst(*gate.ground, line, from_tick, to_tick);
}

/// @brief Whether the middle line may not leap from `from` into a bar head at `to`: the
///        augmented second and fifth, the diminished third and seventh. Bach's minor organ and
///        violin inner lines take each across a bar line less than once in two thousand notes.
bool isExcludedHeadLeap(int from, int to, detail::Mode mode) {
  if (from < 0 || to < 0)
    return false;
  const detail::SpelledInterval leap = detail::spelledInterval(from, to, 0, mode);
  if (leap.quality == detail::SpelledQuality::Augmented)
    return leap.number == 2 || leap.number == 5;
  if (leap.quality == detail::SpelledQuality::Diminished)
    return leap.number == 3 || leap.number == 7;
  return false;
}

/**
 * @brief Build one cycle's V1 counter-figuration: a per-beat consonant,
 *        parallel-free middle line read back against V0 and the ground (V2).
 *
 * V1 is built AFTER V0 and the ground are recorded in `registry`, so each beat
 * anchor is selected via the shared tier-scored consonantChordTone: a chord tone
 * inside the middle band that is consonant with the concurrent V0 / ground tones
 * and forms no parallel/hidden perfect against them. Off-beats walk the tones
 * consonant over the ground, joined by a passing tone wherever the tone it
 * resolves onto can be fixed in advance, and every pick is registered so the
 * next beat's parallel check sees it.
 *
 * @param notes Destination note vector (the V1 counter-line).
 * @param registry Inter-voice read-back (already holds V0 + ground tones).
 * @param block_start Absolute start tick of the cycle.
 * @param cycle_bar_plan Per-bar harmony for the ground cycle.
 * @param band_lo Lowest pitch the line may take (above every voice under it).
 * @param band_hi Highest pitch the line may take (below every voice over it).
 * @param notes_per_beat Subdivision: 1 / 2 / 4 notes per beat.
 * @param mode Diatonic mode (Major / Minor) selecting the scale.
 * @param cadence_tick Tick from which the caller's cadence replaces this line;
 *        no passing tone is left to resolve onto a beat at or after it.
 * @param suspension_bar Cycle-relative bar whose head the caller may give to a
 *        suspension prepared on the beat before it, or -1; that preparation
 *        beat is likewise never a passing tone's landing.
 * @param rotation Seed-derived rotation (seed + cycle) that settles a passing
 *        figure's direction and slot wherever more than one is admissible.
 * @param withdrawal The lines the form later withdraws this line against, bar by
 *        bar, or null where the form keeps every bar it writes.
 */
void appendCounterFiguration(std::vector<MaterialNote>& notes, ThemeToneRegistry& registry,
                             Tick block_start, const std::vector<CycleBar>& cycle_bar_plan,
                             int band_lo, int band_hi, int notes_per_beat, detail::Mode mode,
                             Tick cadence_tick, int suspension_bar, std::uint32_t rotation,
                             const MiddleLineWithdrawal* withdrawal) {
  const int cycle_bars = static_cast<int>(cycle_bar_plan.size());
  const Tick step = kTicksPerBeat / static_cast<Tick>(notes_per_beat);

  int line_prev = -1;
  int prev_emitted = -1;  // last pitch actually pushed (anchor OR oscillation tone).
  // The counter-line is ONE continuous voice across ground cycles, and this
  // vector already holds the previous cycle's tail whenever the schedule kept V1
  // sounding. Opening each cycle with no history disabled both parallel tests on
  // its first beat -- consonantChordTone reads a negative previous pitch as "no
  // motion to judge", and the audible-grain re-check below is skipped outright
  // -- so the cycle seam shipped this form's largest single fault group.
  if (!notes.empty() && notes.back().start_tick + notes.back().duration == block_start) {
    prev_emitted = static_cast<int>(notes.back().pitch);
    line_prev = prev_emitted;
  }
  int cursor = (band_lo + band_hi) / 2;
  // Prevailing direction of the off-beat walk, held across beats and bars so a
  // run reads as one line rather than as a fresh gesture every beat.
  int walk_dir = 1;
  std::vector<int> theme_pitches;
  std::vector<ConcurrentMotion> motions;
  std::vector<int> ladder;
  // The tone a passing tone already sounding resolves onto, taken by the next
  // onset unconditionally; -1 when the line is free. Never held across a bar.
  int committed = -1;
  std::vector<int> ahead_pitches;
  std::vector<ConcurrentMotion> ahead_motions;
  std::vector<ConcurrentMotion> escape_motions;

  // An augmented second, or the diminished seventh inverting it, from a tone.
  const auto augmentedFrom = [mode](int from, int to) {
    return from >= 0 && detail::isAugmentedSecondClass(from, to, 0, mode);
  };
  // The melodic step into an anchor, ranked: 0 clean, 1 a leap Bach writes
  // sparingly (augmented or diminished fourth), 2 one he does not (augmented
  // second or fifth, diminished third or seventh). The diminished fifth he
  // writes freely, so it ranks clean.
  const auto leap_rank = [mode](int from, int to) {
    if (from < 0 || to < 0 || from == to)
      return 0;
    const detail::SpelledInterval leap = detail::spelledInterval(from, to, 0, mode);
    if (leap.quality == detail::SpelledQuality::Augmented)
      return leap.number == 2 || leap.number == 5 ? 2 : leap.number == 4 ? 1 : 0;
    if (leap.quality == detail::SpelledQuality::Diminished)
      return leap.number == 3 || leap.number == 7 ? 2 : leap.number == 4 ? 1 : 0;
    return 0;
  };
  // The tone a beat sounds first, chosen against the voices already written:
  // `resolving_to` is the landing a passing tone fixed for it, or -1.
  auto choose_anchor = [&](const CounterBarHarmony& harmony, Tick beat_tick, int beat,
                           int prev_emitted, int line_prev, int cursor, int resolving_to) {
    const detail::ChordSpec& chord = harmony.chord;
    auto is_chord_tone = [&](int midi) { return harmony.contains(midi); };
    const Tick prev_tick = beat_tick - kTicksPerBeat;
    theme_pitches.clear();
    motions.clear();
    registry.concurrentThemePitches(beat_tick, /*voice=*/1, theme_pitches);
    registry.concurrentMotions(prev_tick, beat_tick, /*voice=*/1, /*num_voices=*/3, motions);
    // Consonance here is read with the upper-voice table, which admits the
    // perfect fourth. Against the lowest sounding voice that reading is wrong:
    // this ground holds one tone for a whole bar, so a fourth taken over it is
    // neither left nor resolved. The line's own band sits above the ground by
    // construction, so the lowest concurrent tone IS the bass whenever one
    // sounds at all.
    int bass_pitch = 128;
    for (int upper : theme_pitches)
      bass_pitch = std::min(bass_pitch, upper);
    auto clean_over_bass = [&](int cand) {
      return bass_pitch >= 128 ||
             rule_helpers::isConsonantAboveBass(static_cast<std::uint8_t>(cand),
                                                static_cast<std::uint8_t>(bass_pitch));
    };
    // A beat a passing tone resolves onto is already chosen and already vetted
    // against this onset; re-selecting it would strand the passing tone.
    const bool resolving = resolving_to >= 0;
    int anchor = resolving ? resolving_to
                           : consonantChordTone(chord, /*voice=*/1, band_lo, band_hi, cursor,
                                                theme_pitches, line_prev, motions, mode,
                                                /*downbeat=*/beat == 0);
    // Adjacent bars whose chords share a tone near the band centre can pin
    // the nearest-tone anchor chain to ONE pitch for many beats. At the
    // quarter-note tier that surfaces as a stalled repeated-note line; where
    // the beat is subdivided it is worse, because every beat then restates
    // the same two tones and whole bars settle onto one interval. Any
    // repeated anchor is displaced to the nearest DIFFERENT triad tone in
    // band that is ALSO consonant against every concurrently sounding voice
    // (a triad tone is always consonant with the ground, but the V0 wave may
    // sit on a non-chord tone -- a 6th over the ground -- that clashes with
    // one triad member and not another): the reference corpus almost never
    // repeats a pitch, so even a pair reads as a stall. When no admissible
    // different tone exists the repeat stands -- a repeated consonance beats
    // a fresh clash.
    if (!resolving && anchor == line_prev) {
      for (int dist = 1; dist <= 12; ++dist) {
        bool placed = false;
        for (int cand : {anchor + dist, anchor - dist}) {
          if (cand < band_lo || cand > band_hi || !is_chord_tone(cand))
            continue;
          bool consonant = true;
          for (int upper : theme_pitches) {
            if (!isConsonantIc(cand - upper)) {
              consonant = false;
              break;
            }
          }
          if (consonant) {
            anchor = cand;
            placed = true;
            break;
          }
        }
        if (placed)
          break;
      }
    }
    // Audible-grain parallel re-check. consonantChordTone judged the anchor's
    // parallel motion at QUARTER grain (previous beat -> this beat), but the
    // union-onset sampling the gate (and the ear) uses pairs this anchor with
    // V1's last EMITTED note and the other voices' last sub-beat onset --
    // V0 runs eighths/sixteenths here, so the audible approach interval is a
    // sixteenth window, not a beat. The anti-stall displacement above is also
    // unvetted for parallels. Re-judge the chosen tone from the last emitted
    // pitch at sixteenth grain and displace to a scale tone that is in band,
    // consonant with every concurrent theme tone, and parallel-free; keep the
    // anchor when no such tone exists (a consonant parallel beats a clash).
    if (prev_emitted >= 0) {
      motions.clear();
      registry.concurrentMotions(beat_tick - kTicksPerBeat / 4, beat_tick, /*voice=*/1,
                                 /*num_voices=*/3, motions);
      // The approach classes and the leap into the tone on one scale: separate
      // passes undo each other, a tone moved off a leap landing on a parallel
      // and moved back. A candidate has to be inside the band, inside the
      // scale, consonant with every sounding voice under the upper-voice table
      // AND clean over the bass, which against two concurrent lines regularly
      // leaves one or two tones admissible.
      //
      // The contrary classes are rungs rather than vetoes: the displacement
      // reaches its replacement by MOVING the tone, which regularly turns the
      // motion round instead of removing it. The order follows how often the
      // organ stratum writes each class: the true parallel, the leaps Bach
      // seldom writes and the contrary repeat almost never, the augmented and
      // diminished fourths about once per thousand notes, the battuta three
      // times as often and the hidden perfect most of all.
      constexpr int kAnchorClean = 0;
      constexpr int kAnchorHidden = 1;
      constexpr int kAnchorBattuta = 2;
      constexpr int kAnchorAdmissibleLeap = 3;
      constexpr int kAnchorAnti = 4;
      constexpr int kAnchorExcludedLeap = 5;
      constexpr int kAnchorParallel = 6;
      auto motion_rank = [&](int cand) {
        int worst = kAnchorClean;
        for (const ConcurrentMotion& motion : motions) {
          if (formsStrictPerfectParallel(prev_emitted, cand, motion.prev, motion.curr))
            return kAnchorParallel;
          if (formsPerfectParallel(prev_emitted, cand, motion.prev, motion.curr))
            worst = std::max(worst, kAnchorHidden);
          else if (formsAntiParallelPerfect(prev_emitted, cand, motion.prev, motion.curr))
            worst = std::max(worst, kAnchorAnti);
          else if (formsBattuta(prev_emitted, cand, motion.prev, motion.curr))
            worst = std::max(worst, kAnchorBattuta);
        }
        return worst;
      };
      auto anchor_fault_rank = [&](int cand) {
        const int leap = leap_rank(prev_emitted, cand);
        return std::max(motion_rank(cand), leap == 2   ? kAnchorExcludedLeap
                                           : leap == 1 ? kAnchorAdmissibleLeap
                                                       : kAnchorClean);
      };
      const int design_rank = anchor_fault_rank(anchor);
      if (design_rank != kAnchorClean) {
        auto admissible = [&](int cand) {
          if (cand < band_lo || cand > band_hi || cand == prev_emitted ||
              !detail::inScale(cand, mode, &chord)) {
            return false;
          }
          for (int upper : theme_pitches) {
            if (!isConsonantIc(cand - upper))
              return false;
          }
          return clean_over_bass(cand);
        };
        // Holding the tone that just sounded is oblique motion, which forms no
        // approach fault of any class, so it is available exactly where the
        // band is not. It is a rung of the same ladder rather than a last
        // resort: the repeated tone is what the anti-stall displacement above
        // exists to prevent, so it does not outrank a genuinely clean tone,
        // but it does outrank every fault class -- a line that repeats a
        // quarter is duller than one that does not, and that is a smaller
        // matter than any way of arriving on a perfect interval.
        auto hold_admissible = [&]() {
          if (prev_emitted < band_lo || prev_emitted > band_hi)
            return false;
          for (int upper : theme_pitches) {
            if (!isConsonantIc(prev_emitted - upper))
              return false;
          }
          return clean_over_bass(prev_emitted);
        };
        bool displaced = false;
        for (int accept = kAnchorClean; accept < design_rank && !displaced; ++accept) {
          // The band sweep reaches the whole band, not a fixed
          // fifth-and-a-bit. Two of the tests in `admissible` are
          // pitch-class shaped (scale membership, consonance against the
          // concurrent tones), so the admissible set is sparse and its
          // nearest member is regularly further than a fifth away; a short
          // radius left the anchor sitting on a true parallel while a free
          // tone waited an octave down.
          for (int dist = 1; dist <= band_hi - band_lo && !displaced; ++dist) {
            for (int dir : {1, -1}) {
              const int cand = anchor + dir * dist;
              if (!admissible(cand) || anchor_fault_rank(cand) > accept)
                continue;
              anchor = cand;
              displaced = true;
              break;
            }
          }
          if (!displaced && accept == kAnchorClean && hold_admissible()) {
            anchor = prev_emitted;
            displaced = true;
          }
        }
      }
    }
    return anchor;
  };

  for (int bar = 0; bar < cycle_bars; ++bar) {
    const CycleBar& plan = cycle_bar_plan[static_cast<std::size_t>(bar)];
    const CounterBarHarmony harmony = counterBarHarmony(plan, mode);
    const detail::ChordSpec& chord = harmony.chord;
    // The ground repeats, so the bar after the cycle's last is its first.
    const CycleBar& next_plan = cycle_bar_plan[static_cast<std::size_t>((bar + 1) % cycle_bars)];
    const CounterBarHarmony next_harmony = counterBarHarmony(next_plan, mode);
    const detail::ChordSpec& next_chord = next_harmony.chord;
    // Whether a tone closing this bar forms a cross relation with a tone of the
    // next bar's chord: the same degree inflected the other way.
    const detail::PcMask next_tones = detail::chordPcMaskInKey(next_chord, 0, mode);
    auto contradicted_next = [&](int cand) {
      for (int pcl = 0; pcl < 12; ++pcl) {
        if ((next_tones & detail::pcBit(pcl)) != 0 &&
            rule_helpers::isCrossRelationPc(static_cast<std::uint8_t>(cand),
                                            static_cast<std::uint8_t>(pcl), 0,
                                            mode == detail::Mode::Minor))
          return true;
      }
      return false;
    };
    // Nearest DIFFERENT chord tone in band (prefer above): shared by the
    // anti-stall escape and the off-beat oscillation below.
    auto is_chord_tone = [&](int midi) { return harmony.contains(midi); };
    auto nearest_other_chord_tone = [&](int from) {
      for (int dist = 1; dist <= 12; ++dist) {
        const int above = from + dist;
        const int below = from - dist;
        if (above <= band_hi && is_chord_tone(above))
          return above;
        if (below >= band_lo && is_chord_tone(below))
          return below;
      }
      return from;
    };
    // The tones the line may rest on over this bar's ground, low to high: scale
    // tones in the band consonant with the held ground note. A tone that is not
    // consonant is never a rung; it sounds only off the beat, between two such
    // tones a scale step either side of it (passing_tone below).
    // Consonance with the ground is read with the bass-sensitive table, not the
    // upper-voice one: this line's band sits above the ground by construction,
    // so the ground IS the bass under every tone here, and the perfect fourth
    // the upper-voice table admits is a dissonance the held ground never
    // resolves.
    auto clean_over_ground = [&](int cand) {
      const int lifted = plan.ground_pc + 12 * ((cand - plan.ground_pc) / 12);
      return rule_helpers::isConsonantAboveBass(static_cast<std::uint8_t>(cand),
                                                static_cast<std::uint8_t>(lifted));
    };
    ladder.clear();
    for (int cand = band_lo; cand <= band_hi; ++cand) {
      if (detail::inScale(cand, mode, &chord) && clean_over_ground(cand))
        ladder.push_back(cand);
    }
    // The rung nearest a pitch, so the walk can start from whatever the beat
    // anchor selector chose -- the anchor is vetted against the other voices
    // and need not sit on the ladder at all.
    auto rung_of = [&](int from) {
      int best = 0;
      for (int idx = 1; idx < static_cast<int>(ladder.size()); ++idx) {
        if (std::abs(ladder[static_cast<std::size_t>(idx)] - from) <
            std::abs(ladder[static_cast<std::size_t>(best)] - from))
          best = idx;
      }
      return best;
    };
    // A rung a fixed offset away, or -1 when the ladder ends first. Used by the
    // parallel escape below, which must be able to look either way along the
    // walk without committing the walk to a new direction.
    auto rung_at = [&](int from, int offset) {
      if (ladder.empty())
        return -1;
      const int rung = rung_of(from) + offset;
      if (rung < 0 || rung >= static_cast<int>(ladder.size()))
        return -1;
      return ladder[static_cast<std::size_t>(rung)];
    };
    // One rung on, reversing at either end of the ladder so the line turns
    // round inside the band instead of stalling against its edge.
    auto walk_step = [&](int from, int& direction) {
      if (ladder.empty())
        return from;
      const int here = rung_of(from);
      int next_rung = here + direction;
      if (next_rung < 0 || next_rung >= static_cast<int>(ladder.size())) {
        direction = -direction;
        next_rung = here + direction;
      }
      if (next_rung < 0 || next_rung >= static_cast<int>(ladder.size()))
        return from;
      return ladder[static_cast<std::size_t>(next_rung)];
    };
    // Whether `to`, reached from `from` at `tick`, arrives on a perfect interval
    // against a concurrently moving voice, by similar or contrary motion. The
    // figure moves by step, but the voice it meets may leap onto it.
    auto perfect_arrival = [&](int from, int to, Tick tick) {
      ahead_motions.clear();
      registry.concurrentMotions(tick - kTicksPerBeat / 4, tick, /*voice=*/1, /*num_voices=*/3,
                                 ahead_motions);
      for (const ConcurrentMotion& motion : ahead_motions) {
        if (formsStrictPerfectParallel(from, to, motion.prev, motion.curr) ||
            formsPerfectParallel(from, to, motion.prev, motion.curr) ||
            formsAntiParallelPerfect(from, to, motion.prev, motion.curr) ||
            formsBattuta(from, to, motion.prev, motion.curr))
          return true;
      }
      return false;
    };
    // The beat-2 anchor: the next bar's head is chosen with it as the line's last
    // anchor once this bar is written.
    int closing_anchor = -1;
    // How a tone closes the bar, judged with the head the next bar's first beat
    // takes after it: 0 clean, 1 an excluded leap into that head, 2 a motion the
    // form's withdrawal gate would empty the bar for, 3 a cross relation with the
    // next chord. The cross relation is never bought back with the bar: the gate
    // withdraws a line the ear can lose, a misspelt degree it cannot. `pending`
    // holds the tones still to sound through the close. Where the head is not
    // chosen here -- the statement's last bar, or a head the cadence writes --
    // only the cross relation is read.
    const Tick head_tick = block_start + static_cast<Tick>(bar + 1) * kTicksPerBar34;
    const bool head_known = bar + 1 < cycle_bars && head_tick < cadence_tick;
    auto closing_fit = [&](std::initializer_list<std::pair<Tick, int>> pending) {
      const int close = std::prev(pending.end())->second;
      if (contradicted_next(close))
        return 3;
      if (!head_known)
        return 0;
      const int head = choose_anchor(next_harmony, head_tick, /*beat=*/0, close, closing_anchor,
                                     closing_anchor, /*resolving_to=*/-1);
      if (withdrawal != nullptr) {
        const std::size_t emitted = notes.size();
        MaterialNote probe;
        probe.duration = step;
        for (const auto& [tick, pitch] : pending) {
          probe.start_tick = tick;
          probe.pitch = static_cast<std::uint8_t>(pitch);
          notes.push_back(probe);
        }
        probe.start_tick = head_tick;
        probe.pitch = static_cast<std::uint8_t>(head);
        notes.push_back(probe);
        const bool withdrawn =
            withdrawsForMotion(notes, *withdrawal, pending.begin()->first - step, head_tick);
        notes.resize(emitted);
        if (withdrawn)
          return 2;
      }
      return isExcludedHeadLeap(close, head, mode) ? 1 : 0;
    };
    // The passing tone one scale step from `from`, or -1. `landing` receives the
    // tone a further step on. The landing is vetted here against everything its
    // own onset meets, because the walk takes it without a second look.
    auto passing_tone = [&](int from, int direction, Tick tick, bool lands_on_beat,
                            bool land_closes_bar, int& landing) {
      const int pass = detail::melodicScaleStep(from, direction, mode, &chord);
      const int land = detail::melodicScaleStep(pass, direction, mode, &chord);
      const int first = (pass - from) * direction;
      const int second = (land - pass) * direction;
      if (first < 1 || first > 2 || second < 1 || second > 2)
        return -1;
      if (pass < band_lo || pass > band_hi || land < band_lo || land > band_hi)
        return -1;
      if (!clean_over_ground(from) || clean_over_ground(pass) || !clean_over_ground(land))
        return -1;
      // Where the walk can carry on by step past the landing, the run must not
      // span a tritone from where it began: the line then falls back across it.
      const int beyond = detail::melodicScaleStep(land, direction, mode, &chord);
      if (std::abs(beyond - from) == 6 && beyond >= band_lo && beyond <= band_hi &&
          clean_over_ground(beyond))
        return -1;
      const Tick land_tick = tick + step;
      // A landing that closes the bar must close it cleanly into the next head.
      // Where that head is chosen elsewhere, none of the next scale's tones may
      // lie an augmented second from the landing.
      if (land_closes_bar) {
        if (closing_fit({{tick, pass}, {land_tick, land}}) != 0)
          return -1;
        for (int reach : {land - 3, land + 3}) {
          if (!head_known && detail::inScale(reach, mode, &next_chord) &&
              detail::isAugmentedSecond(land, reach, 0, mode))
            return -1;
        }
      }
      if (perfect_arrival(from, pass, tick) || perfect_arrival(pass, land, land_tick))
        return -1;
      if (lands_on_beat) {
        ahead_pitches.clear();
        registry.concurrentThemePitches(land_tick, /*voice=*/1, ahead_pitches);
        for (int upper : ahead_pitches) {
          if (!isConsonantIc(land - upper))
            return -1;
        }
        const auto lowest = std::min_element(ahead_pitches.begin(), ahead_pitches.end());
        if (lowest != ahead_pitches.end() &&
            !rule_helpers::isConsonantAboveBass(static_cast<std::uint8_t>(land),
                                                static_cast<std::uint8_t>(*lowest)))
          return -1;
      }
      landing = land;
      return pass;
    };
    for (int beat = 0; beat < 3; ++beat) {
      const Tick beat_tick = block_start + static_cast<Tick>(bar) * kTicksPerBar34 +
                             static_cast<Tick>(beat) * kTicksPerBeat;
      const int anchor =
          choose_anchor(harmony, beat_tick, beat, prev_emitted, line_prev, cursor, committed);
      committed = -1;
      if (beat == 2)
        closing_anchor = anchor;
      // Off-beat fills walk the ladder built above, one rung on from the tone
      // that just sounded, so the beat carries the line somewhere instead of
      // restating a pair. Where the next rung is a leap, the scale tone between
      // is taken as a passing tone if its landing can be committed now; a free
      // neighbour oscillation is not, because nothing obliges it to resolve and
      // it hammers a seventh or ninth against the bar-long ground.
      for (int sub = 0; sub < notes_per_beat; ++sub) {
        MaterialNote mnote;
        mnote.start_tick = beat_tick + static_cast<Tick>(sub) * step;
        mnote.duration = step;
        int pitch = (sub == 0) ? anchor : walk_step(prev_emitted, walk_dir);
        // Set when a passing figure fixes this tone: it is then vetted already
        // and the escapes below would break the figure.
        bool in_figure = false;
        if (sub > 0 && committed >= 0) {
          pitch = committed;
          committed = -1;
          in_figure = true;
        } else if (sub > 0 && prev_emitted >= 0 &&
                   (pitch == prev_emitted || std::abs(pitch - prev_emitted) > 2)) {
          // The next rung is not a step, so a passing figure is worth having.
          // A landing on the next beat is committed only inside the bar, where
          // the ground and chord it was vetted over still hold, and only while
          // this builder still owns that beat: not once the cadence has the
          // line, and not on the beat a suspension's preparation may replace.
          const bool lands_on_beat = sub + 1 == notes_per_beat;
          const bool beat_is_free = beat < 2 && mnote.start_tick + step < cadence_tick &&
                                    !(beat == 1 && bar + 1 == suspension_bar);
          // Where the figure fits both ways, or in either of a beat's first two
          // slots, the seed's rotation settles which.
          const std::uint32_t turn = rotation + static_cast<std::uint32_t>(bar * 3 + beat);
          const bool deferred = notes_per_beat == 4 && sub == 1 && (turn / 2) % 2 == 1;
          if (!deferred && (!lands_on_beat || beat_is_free)) {
            const int directions[2] = {walk_dir, -walk_dir};
            int passes[2] = {-1, -1};
            int landings[2] = {-1, -1};
            for (int way = 0; way < 2; ++way) {
              passes[way] = passing_tone(
                  prev_emitted, directions[way], mnote.start_tick, lands_on_beat,
                  /*land_closes_bar=*/beat == 2 && sub + 2 == notes_per_beat, landings[way]);
            }
            int way = passes[0] >= 0 ? 0 : 1;
            if (passes[0] >= 0 && passes[1] >= 0)
              way = static_cast<int>(turn % 2);
            if (passes[way] >= 0) {
              pitch = passes[way];
              committed = landings[way];
              walk_dir = directions[way];
              in_figure = true;
            }
          }
        }
        if (sub > 0 && !in_figure && augmentedFrom(prev_emitted, pitch)) {
          int reversed = -walk_dir;
          const int other = walk_step(prev_emitted, reversed);
          if (!augmentedFrom(prev_emitted, other)) {
            pitch = other;
            walk_dir = reversed;
          }
        }
        // The tone closing the bar takes the best-fitting pair with the next head,
        // trying the walk's own rungs before a chord tone and the tone just sounded.
        const bool closes_bar = sub > 0 && beat == 2 && sub + 1 == notes_per_beat;
        int close_fit = 0;
        if (closes_bar && !in_figure) {
          close_fit = closing_fit({{mnote.start_tick, pitch}});
          int reversed = -walk_dir;
          const int back = walk_step(prev_emitted, reversed);
          for (int cand : {back, rung_at(prev_emitted, 2 * walk_dir),
                           nearest_other_chord_tone(pitch), prev_emitted}) {
            if (close_fit == 0)
              break;
            if (cand < 0 || cand == pitch)
              continue;
            if (cand != prev_emitted &&
                (augmentedFrom(prev_emitted, cand) || !clean_over_ground(cand)))
              continue;
            const int fit = closing_fit({{mnote.start_tick, cand}});
            if (fit >= close_fit)
              continue;
            if (cand == back)
              walk_dir = reversed;
            pitch = cand;
            close_fit = fit;
          }
        }
        // Every off-beat tone moves concurrently with the V0 sixteenths, so all
        // of them need the same audible-grain parallel re-check as the beat
        // anchor: when the tone lands a parallel against a concurrently moving
        // voice, swap to the mirror neighbour (or the nearest other triad tone)
        // that stays consonant with the held ground. The anchor's RETURN at the
        // second half of the beat counts here too -- it is approached from the
        // companion tone, which is a different motion from the one the beat
        // head was judged on, and leaving it out shipped the largest single
        // group of parallel octaves this form produced. Only the beat head
        // itself is excluded, having just been judged above.
        if (sub > 0 && !in_figure && prev_emitted >= 0) {
          escape_motions.clear();
          registry.concurrentMotions(mnote.start_tick - kTicksPerBeat / 4, mnote.start_tick,
                                     /*voice=*/1, /*num_voices=*/3, escape_motions);
          // The true parallel and the hidden perfect sit on separate rungs. The
          // vocabulary here is four tones wide and each must still be consonant
          // with the held ground, so demanding full freedom regularly rejects
          // all four and leaves the design tone in place -- including when that
          // tone is the true parallel and a merely hidden companion was
          // available. Take the mildest fault the vocabulary can reach, on the
          // beat anchor's ladder: the contrary repeat and the battuta between
          // the hidden perfect and the true parallel.
          constexpr int kOscClean = 0;
          constexpr int kOscHidden = 1;
          constexpr int kOscBattuta = 2;
          constexpr int kOscAnti = 3;
          constexpr int kOscParallel = 4;
          auto osc_fault_rank = [&](int cand) {
            int worst = kOscClean;
            for (const ConcurrentMotion& motion : escape_motions) {
              if (formsStrictPerfectParallel(prev_emitted, cand, motion.prev, motion.curr))
                return kOscParallel;
              if (formsPerfectParallel(prev_emitted, cand, motion.prev, motion.curr))
                worst = std::max(worst, kOscHidden);
              else if (formsAntiParallelPerfect(prev_emitted, cand, motion.prev, motion.curr))
                worst = std::max(worst, kOscAnti);
              else if (formsBattuta(prev_emitted, cand, motion.prev, motion.curr))
                worst = std::max(worst, kOscBattuta);
            }
            return worst;
          };
          // The escape looks along the walk first -- the rung the other way,
          // then the rung the design tone skipped over -- before leaving the
          // ladder for a chord tone. Repeating the tone that just sounded is
          // the last candidate, not one of the first: it flattens the walk into
          // a held tone. But an oblique repeat cannot form a parallel with
          // anything, so where the whole vocabulary is tied it is the one
          // escape left.
          const int design_rank = osc_fault_rank(pitch);
          for (int accept = kOscClean; accept < design_rank; ++accept) {
            bool placed = false;
            for (int cand : {rung_at(prev_emitted, -walk_dir), rung_at(prev_emitted, 2 * walk_dir),
                             nearest_other_chord_tone(pitch), prev_emitted}) {
              if (cand < 0 || cand == pitch || cand < band_lo || cand > band_hi)
                continue;
              if (!clean_over_ground(cand))
                continue;
              if (closes_bar && closing_fit({{mnote.start_tick, cand}}) > close_fit)
                continue;
              if (osc_fault_rank(cand) > accept)
                continue;
              pitch = cand;
              placed = true;
              break;
            }
            if (placed)
              break;
          }
          // Last resort: sustain the tone that just sounded. Oblique motion can
          // form no parallel at all, and the repeat introduces no interval the
          // ear has not already accepted one sixteenth earlier -- which is why
          // it is exempt from the ground-consonance test the fresh candidates
          // take, and how it escapes bars whose chord puts a tritone between the
          // companion tone and the ground. It ranks below every rung of the
          // walk because a repeat flattens the line; only a true parallel is
          // worth that.
          if (osc_fault_rank(pitch) == kOscParallel)
            pitch = prev_emitted;
        }
        mnote.pitch = static_cast<std::uint8_t>(pitch);
        notes.push_back(mnote);
        registry.record(mnote.start_tick, /*voice=*/1, pitch, step);
        prev_emitted = pitch;
      }
      line_prev = anchor;
      cursor = anchor;
    }
  }
}

// The chaconne middle voice hangs from its ceiling rather than standing on its
// floor: the form realises its chords close under the melody, the way a violin
// stops them, not spread thinly over the bass. The line therefore takes the
// octave immediately below the variation and only reaches further down when the
// ground leaves it no room.
constexpr int kChaconneMiddleSpan = 12;

// A statement leaving less room than this between the variation and the ground
// stays two-voice. A middle voice confined to three scale tones can only
// circle them, which reads as a drone rather than as a voice.
constexpr int kChaconneMiddleMinSpan = 5;

/**
 * @brief Build the chaconne's middle voice: the line that realises the chords
 *        the ground implies, one statement at a time.
 *
 * The opening statement stays two-voice -- the ground is announced whole under
 * a plain variation before anything fills the harmony in. It is written after
 * the variation and the ground, so each beat anchor is chosen against both, and
 * it subdivides at half the variation's rate: the variation stays the line the
 * ear follows.
 *
 * The band is resolved per statement from the two lines the middle voice has to
 * fit between, so it tracks the arc's register shifts without a constant of its
 * own and no onset can cross either neighbour.
 *
 * A statement the line cannot take cleanly is left in two voices. The band a
 * statement offers can be narrow enough that every admissible tone reaches a
 * perfect interval against the variation, and there the line has no escape: it
 * holds the fault. A variation set breathes anyway -- a statement stated by the
 * outer pair alone is one of the form's own textures -- so the line is offered
 * each statement and withdraws from the ones it cannot sit in.
 *
 * @param notes Receives the middle line, appended in time order.
 * @param variations The variation statements, one per cycle, already final.
 * @param ground The emitted ground line for the whole piece.
 * @param cycle_bar_plan Per-bar harmony for one ground statement.
 * @param variation_notes_per_beat The variation's subdivision, one per cycle.
 * @param mode Diatonic mode the line is drawn from.
 * @param cadence_tick Tick from which the closing cadence replaces the line.
 * @param seed Request seed; with the cycle it settles the line's free choices.
 * @param out_present Receives, per cycle, whether the middle voice sounds.
 */
void appendChaconneMiddleVoice(std::vector<MaterialNote>& notes,
                               const std::vector<VariationDecl>& variations,
                               const std::vector<MaterialNote>& ground,
                               const std::vector<CycleBar>& cycle_bar_plan,
                               const std::vector<int>& variation_notes_per_beat, detail::Mode mode,
                               Tick cadence_tick, std::uint32_t seed,
                               std::vector<bool>& out_present) {
  const int cycle_bars = static_cast<int>(cycle_bar_plan.size());
  const Tick period = static_cast<Tick>(cycle_bars) * kTicksPerBar34;
  const std::size_t cycles = variations.size();
  out_present.assign(cycles, false);
  // The variation as one continuous line, so a statement is read against the
  // tone the variation actually left off on rather than starting blind at its
  // own first onset.
  std::vector<MaterialNote> variation_line;
  for (const VariationDecl& variation : variations)
    variation_line.insert(variation_line.end(), variation.notes.begin(), variation.notes.end());
  // The ground's bar-head skeleton: the tone each bar keeps whether or not its
  // diminution survives the withdrawal pass that runs after this one.
  std::vector<MaterialNote> structural_ground;
  for (const MaterialNote& note : ground) {
    if (note.start_tick % kTicksPerBar34 != 0)
      continue;
    MaterialNote bar_tone = note;
    bar_tone.duration = kTicksPerBar34;
    structural_ground.push_back(bar_tone);
  }
  const MiddleLineWithdrawal withdrawal{&variation_line, &structural_ground};
  for (std::size_t cycle = 1; cycle < cycles; ++cycle) {
    const Tick block_start = static_cast<Tick>(cycle) * period;
    const Tick block_end = block_start + period;
    int variation_low = 128;
    for (const MaterialNote& note : variations[cycle].notes) {
      if (note.start_tick >= block_start && note.start_tick < block_end)
        variation_low = std::min(variation_low, static_cast<int>(note.pitch));
    }
    // The ground is read with its diminution still in place. The withdrawal
    // pass runs after this one and only ever replaces a decorating tone with
    // the structural tone below it, so a ceiling clear of the decorated line is
    // clear of the plain one too.
    int ground_high = -1;
    for (const MaterialNote& note : ground) {
      if (note.start_tick >= block_start && note.start_tick < block_end)
        ground_high = std::max(ground_high, static_cast<int>(note.pitch));
    }
    if (variation_low > 127 || ground_high < 0)
      continue;
    const int band_hi = variation_low - 1;
    const int band_lo = std::max(ground_high + 1, band_hi - kChaconneMiddleSpan + 1);
    if (band_hi - band_lo < kChaconneMiddleMinSpan)
      continue;

    ThemeToneRegistry registry;
    for (const MaterialNote& note : variations[cycle].notes)
      registry.record(note.start_tick, /*voice=*/0, static_cast<int>(note.pitch), note.duration);
    // The variation's closing tone and the ground's preceding bar: without them
    // the statement's first beat has no motion to judge and both parallel tests
    // there pass on an undefined pair.
    if (!variations[cycle - 1].notes.empty()) {
      const MaterialNote& tail = variations[cycle - 1].notes.back();
      registry.record(tail.start_tick, /*voice=*/0, static_cast<int>(tail.pitch), tail.duration);
    }
    // The ground is recorded at bar grain -- each bar's structural tone held
    // through the bar -- rather than at the surface a decorated statement
    // actually sounds. The withdrawal pass runs after this one and can take a
    // decoration back; that changes the tone sounding at the end of its bar,
    // which is the reference the next bar's first onset is heard against. A
    // line vetted against a decoration that is later withdrawn is left walking
    // into the structural tone in parallel across the statement seam, so the
    // reference here is the tone the bar keeps either way.
    for (const MaterialNote& note : structural_ground) {
      if (note.start_tick >= block_start - kTicksPerBar34 && note.start_tick < block_end)
        registry.record(note.start_tick, /*voice=*/2, static_cast<int>(note.pitch), note.duration);
    }
    const int variation_rate = variation_notes_per_beat[cycle];
    const std::size_t before = notes.size();
    appendCounterFiguration(notes, registry, block_start, cycle_bar_plan, band_lo, band_hi,
                            variation_rate > 1 ? variation_rate / 2 : 1, mode, cadence_tick,
                            /*suspension_bar=*/-1, seed + static_cast<std::uint32_t>(cycle),
                            &withdrawal);
    // Bar by bar, the line is offered the statement and withdraws from what it
    // cannot hold. A bar is dropped when the line reaches a perfect interval
    // against either neighbour by a forbidden motion, or when its bar head --
    // this form's structural arrival, where the chord changes and both outer
    // lines state it -- meets the variation as a dissonance. Onsets inside a bar
    // are left to the line's own selector: a passing dissonance between two
    // running figurations is the style, a dissonant arrival is not.
    //
    // The bars are judged in order and a dropped one is removed before the next
    // is judged, so a fault a bar carried into its successor goes with it. Each
    // window opens a beat early and closes on the next bar's head: the motions
    // into a bar's first tone and out of its last are as much successions as the
    // ones inside it.
    bool sounds_anywhere = false;
    for (int bar = 0; bar < cycle_bars; ++bar) {
      const Tick bar_start = block_start + static_cast<Tick>(bar) * kTicksPerBar34;
      const Tick bar_end = bar_start + kTicksPerBar34;
      const Tick from_tick = bar_start >= kTicksPerBeat ? bar_start - kTicksPerBeat : 0;
      bool drop = withdrawsForMotion(notes, withdrawal, from_tick, bar_end);
      if (!drop) {
        const int above = soundingMaterialPitch(variation_line, bar_start);
        const int head = soundingMaterialPitch(notes, bar_start);
        drop = above >= 0 && head >= 0 && !isConsonantIc(above - head);
      }
      if (!drop) {
        sounds_anywhere = true;
        continue;
      }
      notes.erase(std::remove_if(notes.begin() + static_cast<std::ptrdiff_t>(before), notes.end(),
                                 [&](const MaterialNote& note) {
                                   return note.start_tick >= bar_start && note.start_tick < bar_end;
                                 }),
                  notes.end());
    }
    out_present[cycle] = sounds_anywhere;
  }
}

/**
 * @brief Resolve the per-cycle voice-presence schedule for a passacaglia.
 *
 * BWV582-style terraced growth derived purely from the period (cycle) count:
 *   - periods >= 3: cycle 0 is a ground-solo intro (V0 and V1 rest); the middle
 *     cycles add V0 over the ground with ONE receding cycle where V1 rests; the
 *     climax cycle sounds all three voices.
 *   - periods <= 2: degenerate -- the first cycle is V0 + ground and every later
 *     cycle is the full texture (no room for an intro terrace).
 *
 * @param cycle_count Number of ground statements in the piece (>= 1).
 * @param climax_idx The arc climax cycle index.
 * @param out_v0 Receives, per cycle, whether V0 (principal variation) sounds.
 * @param out_v1 Receives, per cycle, whether V1 (counter-figuration) sounds.
 */
void resolveVoiceSchedule(std::size_t cycle_count, std::size_t climax_idx,
                          std::vector<bool>& out_v0, std::vector<bool>& out_v1) {
  out_v0.assign(cycle_count, true);
  out_v1.assign(cycle_count, false);
  if (cycle_count == 0)
    return;

  if (cycle_count >= 3) {
    // Cycle 0: ground-solo intro (V0 and V1 silent).
    out_v0[0] = false;
    out_v1[0] = false;
    // The single receding cycle: the cycle just before the climax keeps V0 but
    // rests V1 (a momentary thinning before the climax restores all three).
    std::size_t receding = (climax_idx > 1) ? climax_idx - 1 : 1;
    for (std::size_t cyc = 1; cyc < cycle_count; ++cyc) {
      out_v0[cyc] = true;
      out_v1[cyc] = (cyc != receding);
    }
    out_v1[climax_idx] = true;  // climax always sounds all three.
    out_v0[climax_idx] = true;
  } else {
    // periods <= 2: first cycle V0 + ground, later cycles full.
    for (std::size_t cyc = 1; cyc < cycle_count; ++cyc)
      out_v1[cyc] = true;
  }
}

/**
 * @brief Build the 3-voice passacaglia (Material, HarmonicPlan, VoicePlan).
 *
 * V0 = principal scalar-wave variation (PassacagliaVariation, C4-C5), V1 = a
 * consonant parallel-free counter-figuration (TrioVoiceCarrier, C3-B3, exactly
 * the Goldberg builder's middle-voice pattern), V2 = the immutable ground
 * (PassacagliaGround, C2-C3 -- the SAME pitches as the 2-voice form, only the
 * voice id moves to 2 so register order V0 > V1 > V2 holds). Terraced growth is
 * derived from the period count (resolveVoiceSchedule).
 *
 * @param req The resolved request.
 * @param cycle_bars Bars per ground cycle (8 for passacaglia).
 * @param ground_pitch The cycle-relative ground bass pitches, one per bar.
 * @param cycle_bar_plan Per-bar harmony + variation start tone for one cycle.
 * @return The assembled fixture (meter is stamped later by the form-director).
 */
HarnessFixture buildPassacagliaThreeVoice(const ResolvedRequest& req, int cycle_bars,
                                          const std::vector<std::uint8_t>& ground_pitch,
                                          const std::vector<CycleBar>& cycle_bar_plan) {
  HarnessFixture out;
  // The variation climbs no higher than the manual compass, nor than the key
  // lets that compass sound.
  const int manual_ceiling = std::min(static_cast<int>(organ_range::kManualHigh),
                                      upperVoiceCeiling(FormType::Passacaglia, req, ground_pitch));

  const int total_bars = static_cast<int>(req.bars);
  const int cycles = total_bars / cycle_bars;
  const Tick period = static_cast<Tick>(cycle_bars) * kTicksPerBar34;
  const detail::Mode mode = req.mode;
  const bool minor = mode == detail::Mode::Minor;
  const bool picardy = electsPicardy(mode, req.seed);

  auto bar_tick = [](int bar) { return static_cast<Tick>(bar) * kTicksPerBar34; };

  // --- V2 ground bass: the seed-selected eight-bar pitch sequence repeats
  // exactly, one sustained note per bar. Only its voice assignment moves to V2. ---
  std::vector<MaterialNote>& ground = out.material.passacaglia_ground;
  appendGroundStatements(ground, total_bars, cycle_bars, ground_pitch);
  out.material.passacaglia_ground_period = static_cast<Tick>(total_bars) * kTicksPerBar34;
  out.material.passacaglia_ground_cycle = static_cast<Tick>(cycle_bars) * kTicksPerBar34;
  // The repeated sustained tones are the bass reference for every beat.
  const std::vector<std::uint8_t> ground_beats = groundBeatTones(ground, 0, total_bars);

  // --- HarmonicPlan: one chord per bar; the final bar resolves to the tonic. ---
  out.harmony.tonic_pc = 0;
  out.harmony.is_minor = minor;
  for (int bar = 0; bar < total_bars; ++bar) {
    const int cyc_bar = bar % cycle_bars;
    const CycleBar& plan = cycle_bar_plan[static_cast<std::size_t>(cyc_bar)];
    ChordEvent chord;
    chord.start_tick = bar_tick(bar);
    if (bar == total_bars - 1) {
      chord.root_pc = 0;
      chord.quality = minor ? ChordQuality::Minor : ChordQuality::Major;
    } else {
      chord.root_pc = plan.root_pc;
      if (plan.seventh) {
        chord.quality = plan.minor ? ChordQuality::Minor7 : ChordQuality::Dominant7;
      } else {
        chord.quality = plan.minor ? ChordQuality::Minor : ChordQuality::Major;
      }
    }
    out.harmony.chords.push_back(chord);
  }
  stampPicardyClose(out.harmony, mode, req.seed);
  if (total_bars >= 2) {
    // The approach bar is the dominant seventh. One ground variant reaches the
    // final tonic from D, the fifth of the dominant, and is spelled V4/3 (second
    // inversion); the others reach it from G and stay in root position.
    ChordEvent& approach = out.harmony.chords[static_cast<std::size_t>(total_bars - 2)];
    approach.root_pc = 7;
    approach.quality = ChordQuality::Dominant7;
    approach.degree = RomanNumeral::V;
    const std::uint8_t approach_bass_pc =
        static_cast<std::uint8_t>(ground_pitch[static_cast<std::size_t>(cycle_bars - 2)] % 12);
    approach.inversion = approach_bass_pc == 2 ? ChordInversion::Second : ChordInversion::Root;
    approach.function = HarmonicFunction::D;
    approach.has_degree = true;
  }
  // Whatever the ground's final dominant bass (D or G), the upper variation is
  // free to approach the tonic from scale degree 2, so the close is authored as
  // an imperfect authentic cadence rather than inferred as Perfect from the
  // V-to-I harmonic roots.
  out.harmony.cadences.push_back({bar_tick(total_bars - 1), CadenceType::ImperfectAuthentic});

  // --- Terraced growth schedule (period-count derived). ---
  const std::size_t cycle_count = static_cast<std::size_t>(cycles);
  std::size_t climax_idx = cycle_count <= 1 ? 0 : ((cycle_count - 1) * 4) / 5;
  if (cycle_count >= 2 && climax_idx >= cycle_count - 1)
    climax_idx = cycle_count - 2;
  std::vector<bool> v0_present;
  std::vector<bool> v1_present;
  resolveVoiceSchedule(static_cast<std::size_t>(cycles), climax_idx, v0_present, v1_present);

  // Two-wave energy arch (intermediate swell + terraced final buildup): the
  // swell cycle and the climax cycle's tier ceiling, resolved once for the loop.
  const std::size_t mid_wave_idx = midWaveCycle(static_cast<std::size_t>(cycles), climax_idx);
  const int climax_tier = cycles > 0 ? densityTierFor(req, climax_idx) : 0;
  int prev_wave_tier = -1;

  // Ornament metadata (fixture fields only, never a note): the climax cycle
  // is the form's real energy peak (all three voices sound, densest wave), so
  // the ornament pass intensifies decoration across exactly this ground cycle.
  out.climax_start_tick = static_cast<Tick>(climax_idx) * period;
  out.climax_end_tick = out.climax_start_tick + period;

  // Registration terraces (fixture fields only, never a note): the organ steps
  // up a stop at every cycle boundary where the terraced schedule ADDS a voice
  // (a voice turning on from the prior cycle), plus one at the intermediate-swell
  // (mid-wave) cycle. Organ dynamics move in terraces, not crescendos.
  for (std::size_t cyc = 1; cyc < static_cast<std::size_t>(cycles); ++cyc) {
    const bool v0_added = v0_present[cyc] && !v0_present[cyc - 1];
    const bool v1_added = v1_present[cyc] && !v1_present[cyc - 1];
    if (v0_added || v1_added) {
      out.registration_step_ticks.push_back(static_cast<Tick>(cyc) * period);
    }
  }
  if (mid_wave_idx < static_cast<std::size_t>(cycles)) {
    out.registration_step_ticks.push_back(static_cast<Tick>(mid_wave_idx) * period);
  }

  // V1 counter-figuration accumulates into a single TrioVoiceLine (voice 1),
  // gated per cycle by the schedule; V0 variation blocks accumulate per cycle.
  std::vector<MaterialNote> counter_notes;
  int prev_v0_last = -1;  // previous variation's closing pitch (seam voice-leading).
  int prev_v0_bar_head = -1;
  // The previous cycle's closing V0 note, carried into the next cycle's
  // read-back registry. The registry is rebuilt per cycle, so without this the
  // concurrent voices have no onset before the cycle's first beat and every
  // motion test there passes on an undefined pair.
  MaterialNote carry_v0{};
  bool carry_v0_valid = false;
  // The counter-figuration band's centre per cycle, for the counter spans.
  std::vector<int> counter_centre(static_cast<std::size_t>(cycles),
                                  (kPassV1BandLo + kPassV1BandHi) / 2);

  for (int cycle = 0; cycle < cycles; ++cycle) {
    const ArcPoint point = req.arc(static_cast<std::size_t>(cycle));
    const Tick block_start = static_cast<Tick>(cycle * cycle_bars) * kTicksPerBar34;
    const Tick block_end = block_start + period;
    const bool is_climax = point.is_climax;

    // Shape the cycle's density tier into the two-wave energy arch, resolved for
    // every cycle so the terraced-tail carry sees each prior tier. Both the V0
    // principal variation and the V1 counter-figuration swell from this tier.
    const bool establishing = (cycle == 0);
    const int base_tier = establishing ? 0 : densityTierFor(req, static_cast<std::size_t>(cycle));
    const int cycle_tier =
        shapeWaveTier(base_tier, static_cast<std::size_t>(cycle), static_cast<std::size_t>(cycles),
                      climax_idx, mid_wave_idx, climax_tier, prev_wave_tier);
    prev_wave_tier = cycle_tier;

    // V0 principal variation (when present this cycle). Cycle 0 (when it carries
    // V0) is a plain quarter-note establishing statement; later cycles ride the
    // arc density tier.
    //
    // The arc lifts both upper voices, but the variation climbs no higher than
    // the manual compass. A variation the lift would carry past it is taken an
    // octave lower as a whole; a figure centred above its band that still
    // overshoots is lowered by the overshoot. Neither goes below the lift the
    // counter-figuration needs to clear every ground tone of the cycle, and the
    // counter-figuration and the repair floor ride the same lift, so the three
    // voices keep their order.
    int ground_top = 0;
    for (const MaterialNote& note : ground) {
      if (note.start_tick < block_end && note.start_tick + note.duration > block_start)
        ground_top = std::max(ground_top, static_cast<int>(note.pitch));
    }
    const int ground_clearance = std::max(0, ground_top - kPassV1BandLo);
    int lift = point.register_shift;
    const auto highest = [](const std::vector<MaterialNote>& line) {
      int top = 0;
      for (const MaterialNote& note : line)
        top = std::max(top, static_cast<int>(note.pitch));
      return top;
    };
    const auto dipsUnderBand = [ground_clearance](const std::vector<MaterialNote>& line) {
      return std::any_of(line.begin(), line.end(), [ground_clearance](const MaterialNote& note) {
        return static_cast<int>(note.pitch) < kPassV0BandLo + ground_clearance;
      });
    };
    std::vector<MaterialNote> v0_notes;
    if (v0_present[static_cast<std::size_t>(cycle)]) {
      const int tier = cycle_tier;
      const int notes_per_beat = establishing ? 1 : notesPerBeatForTier(tier);
      const bool descending_start = ((req.seed + static_cast<std::uint32_t>(cycle)) % 2) == 1;
      // Pattern selection: the establishing cycle and the climax are design
      // values (quarters / densest scalar wave); other cycles rotate the
      // passacaglia palette so consecutive variations alternate idioms.
      PatternKind pattern =
          (establishing || is_climax)
              ? PatternKind::kScalarWave
              : kPassacagliaPalette[(req.seed + static_cast<std::uint32_t>(cycle)) % 4];
      auto build_variant = [&](int rotation, std::vector<MaterialNote>& dst) {
        switch (pattern) {
          case PatternKind::kSawtooth:
            appendSawtoothCycle(dst, block_start, cycle_bar_plan, lift + kPassV0CenterLift,
                                rotation, notes_per_beat, mode);
            break;
          case PatternKind::kArpeggio:
            appendArpeggioCycle(dst, block_start, cycle_bar_plan, kPassV0BandLo + lift,
                                kPassV0BandHi + lift, rotation, notes_per_beat, mode);
            break;
          case PatternKind::kFiguraCorta:
            appendFiguraCortaCycle(dst, block_start, cycle_bar_plan, lift + kPassV0CenterLift,
                                   rotation, mode);
            break;
          case PatternKind::kScalarWave:
          default:
            appendScalarWaveCycle(dst, block_start, cycle_bar_plan, kPassV0BandLo + lift,
                                  kPassV0BandHi + lift, rotation, descending_start, notes_per_beat,
                                  mode);
            break;
        }
      };
      const int seed_rotation = static_cast<int>((req.seed + static_cast<std::uint32_t>(cycle)) %
                                                 ((pattern == PatternKind::kScalarWave) ? 5 : 4));
      build_variant(seed_rotation, v0_notes);
      if (highest(v0_notes) > manual_ceiling && lift > 0) {
        lift = std::max({lift - interval::kOctave, 0, ground_clearance});
        v0_notes.clear();
        build_variant(seed_rotation, v0_notes);
      }
      while (highest(v0_notes) > manual_ceiling) {
        const int unlowered = lift;
        lift -= highest(v0_notes) - manual_ceiling;
        std::vector<MaterialNote> lowered;
        build_variant(seed_rotation, lowered);
        if (dipsUnderBand(lowered)) {
          // Too wide to fit between the band floor and the compass: the cycle
          // takes the band-confined wave instead.
          lift = std::max(unlowered, ground_clearance);
          pattern = PatternKind::kScalarWave;
          v0_notes.clear();
          build_variant(seed_rotation, v0_notes);
          break;
        }
        v0_notes = std::move(lowered);
      }
      const int rotation_domain = (pattern == PatternKind::kScalarWave) ? 5 : 4;
      // Voice-lead the variation seam: when the rotation arithmetic opens the
      // new cycle with a leap beyond a fifth from the previous variation's
      // closing pitch, re-pick the rotation that lands nearest that pitch --
      // but never trade the seam for a rougher interior (a variant adding
      // internal leaps is rejected). Cycles whose seam already connects keep
      // their rotated idiom untouched.
      if (prev_v0_last >= 0 && !v0_notes.empty()) {
        auto internal_leaps = [](const std::vector<MaterialNote>& line) {
          int leaps = 0;
          for (std::size_t i = 1; i < line.size(); ++i) {
            if (std::abs(static_cast<int>(line[i].pitch) - static_cast<int>(line[i - 1].pitch)) > 7)
              ++leaps;
          }
          return leaps;
        };
        const int default_seam = std::abs(static_cast<int>(v0_notes.front().pitch) - prev_v0_last);
        if (default_seam > 7) {
          const int default_leaps = internal_leaps(v0_notes);
          int best_seam = default_seam;
          for (int rot = 0; rot < rotation_domain; ++rot) {
            if (rot == seed_rotation)
              continue;
            std::vector<MaterialNote> trial;
            build_variant(rot, trial);
            if (trial.empty())
              continue;
            const int seam = std::abs(static_cast<int>(trial.front().pitch) - prev_v0_last);
            if (seam < best_seam && internal_leaps(trial) <= default_leaps &&
                highest(trial) <= manual_ceiling && !dipsUnderBand(trial)) {
              best_seam = seam;
              v0_notes = std::move(trial);
            }
          }
        }
      }
      // The repair floor rides the arc's register shift with the figuration, so
      // a relocated onset can never land in the V1 counter-figuration's band.
      const std::size_t beat_base = static_cast<std::size_t>(cycle * cycle_bars) * 3;
      const std::vector<std::uint8_t> cycle_beats(
          ground_beats.begin() + static_cast<std::ptrdiff_t>(beat_base),
          ground_beats.begin() +
              static_cast<std::ptrdiff_t>(beat_base + static_cast<std::size_t>(cycle_bars) * 3));
      scrubGroundParallels(
          v0_notes, block_start, cycle_beats, cycle_bar_plan, out.harmony, FormType::Passacaglia,
          prev_v0_bar_head, cycle > 0 ? static_cast<int>(ground_beats[beat_base - 1]) : -1,
          prev_v0_last, kPassV0BandLo + std::max(lift, ground_clearance), manual_ceiling,
          /*every_voice_placed=*/true);
      if (!v0_notes.empty()) {
        prev_v0_last = static_cast<int>(v0_notes.back().pitch);
        prev_v0_bar_head = pitchAtBarHead(
            v0_notes, block_start + static_cast<Tick>(cycle_bars - 1) * kTicksPerBar34);
      }

      PassacagliaVariation var;
      var.voice = 0;
      var.start_tick = block_start;
      var.end_tick = block_end;
      var.density_level = tier;
      var.is_climax = is_climax;
      var.notes = v0_notes;
      out.material.passacaglia_variations.push_back(std::move(var));
    }

    // V1 counter-figuration (when present this cycle). Read back V0 (this cycle)
    // and the ground (period-tiled) so the counter-line stays consonant and
    // parallel-free; the counter-line is one density tier below V0.
    if (v1_present[static_cast<std::size_t>(cycle)]) {
      ThemeToneRegistry registry;
      for (const MaterialNote& note : v0_notes)
        registry.record(note.start_tick, /*voice=*/0, static_cast<int>(note.pitch), note.duration);
      for (int bar = 0; bar < cycle_bars; ++bar) {
        const std::size_t gi = static_cast<std::size_t>(bar);
        registry.record(block_start + bar_tick(bar), /*voice=*/2,
                        static_cast<int>(ground_pitch[gi]), kTicksPerBar34);
      }
      // Carry the last onset each concurrent voice made before this cycle so the
      // first beat has a motion to judge (the ground is period-tiled, so its
      // preceding bar is the cycle's last ground pitch).
      if (carry_v0_valid) {
        registry.record(carry_v0.start_tick, /*voice=*/0, static_cast<int>(carry_v0.pitch),
                        carry_v0.duration);
      }
      if (cycle > 0) {
        registry.record(block_start - kTicksPerBar34, /*voice=*/2,
                        static_cast<int>(ground_pitch[static_cast<std::size_t>(cycle_bars - 1)]),
                        kTicksPerBar34);
      }
      const int v1_tier = (cycle_tier > 0) ? cycle_tier - 1 : 0;
      const int notes_per_beat = notesPerBeatForTier(v1_tier);
      const int v1_lift =
          std::max(std::min(lift, static_cast<int>(point.register_shift)), ground_clearance);
      counter_centre[static_cast<std::size_t>(cycle)] =
          (kPassV1BandLo + kPassV1BandHi) / 2 + v1_lift;
      appendCounterFiguration(
          counter_notes, registry, block_start, cycle_bar_plan, kPassV1BandLo + v1_lift,
          kPassV1BandHi + v1_lift, notes_per_beat, mode,
          static_cast<Tick>(total_bars - 2) * kTicksPerBar34 + kTicksPerBeat,
          /*suspension_bar=*/cycle_bars - 2, req.seed + static_cast<std::uint32_t>(cycle),
          /*withdrawal=*/nullptr);
    }

    carry_v0_valid = !v0_notes.empty();
    if (carry_v0_valid)
      carry_v0 = v0_notes.back();
  }

  // --- Cadential landing over the final two bars. The ground is immutable, so
  // the landing lives in the upper voices: V0 stops its figuration on a
  // full-bar leading tone B (consonant over BOTH penultimate-bar ground
  // designs -- a major third over the dominant G, a sixth over the lament's D
  // -- and over the held V1 dominant) carrying the long cadential trill, then
  // resolves up to a full-bar tonic over the final bar's tonic ground. The
  // leading tone is realized in the octave nearest the figuration's closing
  // register, clamped so the trill's upper neighbour stays inside the organ
  // ornament compass and the close stays above the V1 hold. V1 joins the held
  // close instead of running its counter-figuration through it. ---
  int v0_prefinal = 83;  // V0's landing leading tone (read by the V1 hold below).
  int v0_final = 84;     // V0's closing tonic (the V1 third must stay below it).
  if (!out.material.passacaglia_variations.empty()) {
    PassacagliaVariation& last_var = out.material.passacaglia_variations.back();
    const Tick piece_end = static_cast<Tick>(total_bars) * kTicksPerBar34;
    if (last_var.end_tick == piece_end && !last_var.notes.empty()) {
      // The figuration keeps running through the penultimate bar's first half
      // (its stepwise sixteenths are the form's own language), then lands.
      const Tick landing_tick = piece_end - 2 * kTicksPerBar34 + kTicksPerBeat;
      int near = static_cast<int>(last_var.notes.back().pitch);
      for (const MaterialNote& note : last_var.notes) {
        if (note.start_tick < landing_tick)
          near = static_cast<int>(note.pitch);
      }
      // The trill degree is the leading tone B by preference (rising B -> C
      // resolution); when the figuration's seam into B would be a tritone
      // (the line stops on an F-class tone), the canonical supertonic trill
      // D -> C takes over -- D is equally consonant over both penultimate
      // ground designs (an octave over the lament's D, a fifth over the
      // dominant G) and the seam becomes a third.
      const bool tritone_seam = (near % 12) == 5;  // an F-class tone precedes B only by tritone.
      const int degree_pc = tritone_seam ? 2 : 11;
      const int up = near + ((degree_pc - (near % 12)) % 12 + 12) % 12;
      int prefinal = (up - near <= near - (up - 12)) ? up : up - 12;
      // The trill's upper neighbour, a semitone over B or a tone over D, stays
      // on the manual.
      const int trill_reach = tritone_seam ? 2 : 1;
      while (prefinal + trill_reach > manual_ceiling)
        prefinal -= 12;
      while (prefinal < 67)
        prefinal += 12;
      v0_prefinal = prefinal;
      const int final_tone = tritone_seam ? prefinal - 2 : prefinal + 1;
      v0_final = final_tone;
      // The supertonic trill falls D -> C, and where the immutable ground
      // approaches its own final tonic from that same degree the two outer
      // voices walk into the piece's last chord in parallel octaves. The trill
      // then takes its termination: the last eighth of the landing bar steps
      // down to the leading tone, so the tonic is reached from B against the
      // ground's D -- contrary motion, and the figure the cadence wants anyway.
      const int penultimate_ground_pc =
          cycle_bars >= 2
              ? static_cast<int>(ground_pitch[static_cast<std::size_t>(cycle_bars - 2)]) % 12
              : -1;
      const bool needs_termination = tritone_seam && penultimate_ground_pc == 2;
      last_var.notes.erase(
          std::remove_if(last_var.notes.begin(), last_var.notes.end(),
                         [&](const MaterialNote& note) { return note.start_tick >= landing_tick; }),
          last_var.notes.end());
      const Tick termination = needs_termination ? kTicksPerBeat / 2 : 0;
      MaterialNote held;
      held.start_tick = landing_tick;
      held.duration = kTicksPerBar34 - kTicksPerBeat - termination;
      held.pitch = static_cast<std::uint8_t>(prefinal);
      last_var.notes.push_back(held);
      if (needs_termination) {
        MaterialNote leading;
        leading.start_tick = held.start_tick + held.duration;
        leading.duration = termination;
        leading.pitch = static_cast<std::uint8_t>(final_tone - 1);
        last_var.notes.push_back(leading);
      }
      MaterialNote last;
      last.start_tick = piece_end - kTicksPerBar34;
      last.duration = kTicksPerBar34;
      last.pitch = static_cast<std::uint8_t>(final_tone);
      last_var.notes.push_back(last);
    }
  }
  if (!counter_notes.empty()) {
    const Tick landing_tick = static_cast<Tick>(total_bars - 2) * kTicksPerBar34 + kTicksPerBeat;
    bool sounds_landing = false;
    for (const MaterialNote& note : counter_notes)
      sounds_landing |= note.start_tick >= landing_tick;
    if (sounds_landing) {
      int prev = 60;
      for (const MaterialNote& note : counter_notes) {
        if (note.start_tick < landing_tick)
          prev = static_cast<int>(note.pitch);
      }
      counter_notes.erase(
          std::remove_if(counter_notes.begin(), counter_notes.end(),
                         [&](const MaterialNote& note) { return note.start_tick >= landing_tick; }),
          counter_notes.end());
      // A dominant-triad arpeggio in eighths: every tone is consonant with
      // both penultimate ground designs AND the trill degree above. The base
      // is voice-led to the G nearest the counter-line's closing register;
      // when the rising shape (G B D) would reach the V0 landing tone, the
      // shape inverts to descend (G D B) instead of leaping the whole figure
      // down an octave.
      const int base = (std::abs(prev - 67) < std::abs(prev - 55)) ? 67 : 55;
      const bool descend = base + 7 >= v0_prefinal;
      static constexpr int kRising[3] = {0, 4, 7};     // G B D.
      static constexpr int kFalling[3] = {0, -5, -8};  // G D B.
      const int* offsets = descend ? kFalling : kRising;
      for (int idx = 0; idx < 3; ++idx) {
        MaterialNote step;
        step.start_tick = landing_tick + static_cast<Tick>(idx) * (kTicksPerBar34 / 6);
        // The last tone sounds to the final bar line.
        step.duration = idx == 2 ? static_cast<Tick>(kTicksPerBeat) : kTicksPerBar34 / 6;
        step.pitch = static_cast<std::uint8_t>(base + offsets[idx]);
        counter_notes.push_back(step);
      }
      MaterialNote held;
      held.start_tick = static_cast<Tick>(total_bars - 1) * kTicksPerBar34;
      held.duration = kTicksPerBar34;
      // The closing third (E / Eb) arrives by step from the arpeggio's fifth,
      // folded down by octaves so the inner voice stays below V0's tonic close.
      int third = base + ((minor && !picardy) ? 8 : 9);
      while (third >= v0_final)
        third -= 12;
      held.pitch = static_cast<std::uint8_t>(third);
      counter_notes.push_back(held);
    }
  }

  if (!counter_notes.empty()) {
    TrioVoiceLine counter_line;
    counter_line.voice = 1;
    counter_line.manual = 1;  // documentary (Swell): V1 = middle counter-line.
    counter_line.notes = std::move(counter_notes);
    out.material.trio_voices.push_back(std::move(counter_line));
  }

  {
    std::vector<std::pair<VoiceId, const std::vector<MaterialNote>*>> parts;
    for (const auto& variation : out.material.passacaglia_variations)
      parts.emplace_back(variation.voice, &variation.notes);
    for (const TrioVoiceLine& line : out.material.trio_voices)
      parts.emplace_back(line.voice, &line.notes);
    withdrawClashingDiminution(ground, joinLinesByVoice(parts), total_bars);
  }

  // --- VoicePlan: 3 voices, register order V0 > V1 > V2. ---
  out.voice_plan.num_voices = 3;
  SpanId next_span_id = 0;

  Span ground_span;
  ground_span.id = next_span_id++;
  ground_span.start_tick = 0;
  ground_span.end_tick = static_cast<Tick>(total_bars) * kTicksPerBar34;
  ground_span.voice = 2;
  ground_span.intent = VoiceIntent::PassacagliaGround;
  ground_span.subdivision = Subdivision::Quarter;
  out.voice_plan.spans.push_back(ground_span);

  for (int cycle = 0; cycle < cycles; ++cycle) {
    if (!v0_present[static_cast<std::size_t>(cycle)])
      continue;
    Span var_span;
    var_span.id = next_span_id++;
    var_span.start_tick = static_cast<Tick>(cycle * cycle_bars) * kTicksPerBar34;
    var_span.end_tick = var_span.start_tick + period;
    var_span.voice = 0;
    var_span.intent = VoiceIntent::PassacagliaVariation;
    var_span.subdivision = Subdivision::Quarter;
    out.voice_plan.spans.push_back(var_span);
  }

  for (int cycle = 0; cycle < cycles; ++cycle) {
    if (!v1_present[static_cast<std::size_t>(cycle)])
      continue;
    Span counter_span;
    counter_span.id = next_span_id++;
    counter_span.start_tick = static_cast<Tick>(cycle * cycle_bars) * kTicksPerBar34;
    counter_span.end_tick = counter_span.start_tick + period;
    counter_span.voice = 1;
    counter_span.intent = VoiceIntent::TrioVoiceCarrier;
    counter_span.subdivision = Subdivision::Quarter;
    // Read only by the scored search that may replace the counter-figuration:
    // it centres on the band the cycle gave the line.
    counter_span.voice_center =
        static_cast<std::uint8_t>(counter_centre[static_cast<std::size_t>(cycle)]);
    out.voice_plan.spans.push_back(counter_span);
  }

  return out;
}

/**
 * @brief Build the (Material, HarmonicPlan, VoicePlan) triple for the chaconne
 *        (3 voices: V0 variation, V1 middle line, V2 ground).
 *
 * @param req The resolved request (bars, seed, mode, character, arc).
 * @param cycle_bars Bars per ground cycle (4).
 * @param ground_pitch The cycle-relative ground bass pitches, one per bar.
 * @param cycle_bar_plan The per-bar harmony + variation start tone for one
 *        ground cycle (cycle_bars entries).
 * @return The assembled fixture (meter is stamped later by the form-director).
 */
HarnessFixture buildGroundVariationForm(const ResolvedRequest& req, int cycle_bars,
                                        const std::vector<std::uint8_t>& ground_pitch,
                                        const std::vector<CycleBar>& cycle_bar_plan) {
  HarnessFixture out;

  const int total_bars = static_cast<int>(req.bars);
  const int cycles = total_bars / cycle_bars;
  const Tick period = static_cast<Tick>(cycle_bars) * kTicksPerBar34;
  const detail::Mode mode = req.mode;
  const bool minor = mode == detail::Mode::Minor;
  const bool picardy = electsPicardy(mode, req.seed);

  auto bar_tick = [](int bar) { return static_cast<Tick>(bar) * kTicksPerBar34; };

  // Ornament metadata (fixture fields only, never a note): the climax cycle
  // (~80% of the cycle span, matching arcPoint's design climax) is the form's
  // real energy peak, so the ornament pass intensifies decoration across
  // exactly this ground cycle.
  const std::size_t cycle_count = static_cast<std::size_t>(cycles);
  std::size_t climax_idx = cycle_count <= 1 ? 0 : ((cycle_count - 1) * 4) / 5;
  if (cycle_count >= 2 && climax_idx >= cycle_count - 1)
    climax_idx = cycle_count - 2;
  out.climax_start_tick = static_cast<Tick>(climax_idx) * period;
  out.climax_end_tick = out.climax_start_tick + period;

  // Two-wave energy arch (intermediate swell + terraced final buildup): the
  // swell cycle and the climax cycle's tier ceiling, resolved once for the loop.
  const std::size_t mid_wave_idx = midWaveCycle(static_cast<std::size_t>(cycles), climax_idx);
  const int climax_tier = cycles > 0 ? densityTierFor(req, climax_idx) : 0;
  int prev_wave_tier = -1;

  // Registration terraces (fixture fields only, never a note): the chaconne's
  // one structural energy addition the organ terraces is the intermediate-swell
  // (mid-wave) cycle -- present only on long grounds; the climax is already the
  // macro arc's peak. Organ dynamics move in terraces, not crescendos.
  if (mid_wave_idx < static_cast<std::size_t>(cycles)) {
    out.registration_step_ticks.push_back(static_cast<Tick>(mid_wave_idx) * period);
  }

  // --- V1 ground bass: the seed-selected four-bar pitch line repeats exactly,
  // one sustained note per bar before the separately declared terminal coda. ---
  std::vector<MaterialNote>& ground = out.material.ground_bass;
  appendGroundStatements(ground, total_bars, cycle_bars, ground_pitch);
  const Tick ground_line_ticks = static_cast<Tick>(total_bars) * kTicksPerBar34;
  const Tick ground_cycle_ticks = static_cast<Tick>(cycle_bars) * kTicksPerBar34;
  out.material.ground_bass_period = ground_line_ticks;
  out.material.ground_bass_cycle = ground_cycle_ticks;
  // The sustained ground tones provide the bass reference for every beat; the
  // final two bars are emitted by the authored CodaCarrier below.
  const std::vector<std::uint8_t> ground_beats = groundBeatTones(ground, 0, total_bars);

  // --- HarmonicPlan: one chord per bar over every cycle. The final bar of the
  // whole piece resolves to the tonic (i / I) for a proper closing cadence,
  // regardless of where the per-cycle progression would otherwise land (a
  // chaconne cycle ends on V; the last statement substitutes the tonic). When
  // the piece is minor and the seed is even, that final tonic takes a Picardy
  // (major) third. ---
  out.harmony.tonic_pc = 0;
  out.harmony.is_minor = minor;
  for (int bar = 0; bar < total_bars; ++bar) {
    const int cyc_bar = bar % cycle_bars;
    const CycleBar& plan = cycle_bar_plan[static_cast<std::size_t>(cyc_bar)];
    ChordEvent chord;
    chord.start_tick = bar_tick(bar);
    if (bar == total_bars - 1) {
      // Closing cadence on the tonic; stampPicardyClose raises an elected third.
      chord.root_pc = 0;
      chord.quality = minor ? ChordQuality::Minor : ChordQuality::Major;
    } else {
      chord.root_pc = plan.root_pc;
      if (plan.seventh) {
        chord.quality = plan.minor ? ChordQuality::Minor7 : ChordQuality::Dominant7;
      } else {
        chord.quality = plan.minor ? ChordQuality::Minor : ChordQuality::Major;
      }
    }
    out.harmony.chords.push_back(chord);
  }
  stampPicardyClose(out.harmony, mode, req.seed);

  // --- V0 variation blocks: one per cycle, arc-driven density / register /
  // figure orientation. The first cycle is a plain Ground-role statement
  // (quarter notes only, no sub-quarter ornaments) so the chaconne form's
  // variation_role_ornament_constraint stays satisfied. ---
  int previous_v0_bar_head = -1;
  int previous_v0_last = -1;
  // The variation climbs no higher than the violin compass, nor than the key
  // lets that compass sound. The middle voice takes its band from under the
  // variation, so it is held by the same ceiling.
  const int variation_ceiling = std::min(static_cast<int>(string_range::kViolinHigh),
                                         upperVoiceCeiling(FormType::Chaconne, req, ground_pitch));
  const auto highest = [](const std::vector<MaterialNote>& line) {
    int top = 0;
    for (const MaterialNote& note : line)
      top = std::max(top, static_cast<int>(note.pitch));
    return top;
  };
  // The variation's subdivision per statement: the middle voice written below
  // takes half of it, so the variation stays the line the ear follows.
  std::vector<int> variation_notes_per_beat;
  variation_notes_per_beat.reserve(static_cast<std::size_t>(cycles));
  for (int cycle = 0; cycle < cycles; ++cycle) {
    const ArcPoint point = req.arc(static_cast<std::size_t>(cycle));
    // Cycle 0 is the sparse Ground-role establishing statement (quarters).
    const bool ground_role = (cycle == 0);
    int tier = ground_role ? 0 : densityTierFor(req, static_cast<std::size_t>(cycle));
    // Shape into the two-wave energy arch (intermediate swell + terraced
    // final buildup); track the prior resolved tier for the terraced carry.
    tier = shapeWaveTier(tier, static_cast<std::size_t>(cycle), static_cast<std::size_t>(cycles),
                         climax_idx, mid_wave_idx, climax_tier, prev_wave_tier);
    prev_wave_tier = tier;
    int notes_per_beat = ground_role ? 1 : notesPerBeatForTier(tier);
    variation_notes_per_beat.push_back(notes_per_beat);
    // Anchor rotation: which chord tone opens each bar's anchor group rotates by
    // (seed + cycle), so consecutive cycles trace different anchor contours.
    const int anchor_rotation =
        static_cast<int>((req.seed + static_cast<std::uint32_t>(cycle)) % 4);
    const Tick block_start = static_cast<Tick>(cycle * cycle_bars) * kTicksPerBar34;
    const Tick block_end = block_start + period;

    // Pattern selection: the Ground-role cycle and the climax are design values
    // (quarters / densest sawtooth); other cycles rotate the chaconne palette so
    // consecutive variations alternate figuration idioms.
    const PatternKind pattern =
        (ground_role || point.is_climax)
            ? PatternKind::kSawtooth
            : kChaconnePalette[(req.seed + static_cast<std::uint32_t>(cycle)) % 3];
    // Register band for the band-confined patterns: the variation tessitura
    // anchored on the first bar's start tone, an octave-and-a-fifth wide
    // (matching the scalar-wave band proportions).
    int register_shift = point.register_shift;
    const auto build_variant = [&](std::vector<MaterialNote>& dst) {
      const int band_lo = cycle_bar_plan.front().low_tone + register_shift;
      const int band_hi = band_lo + 19;
      switch (pattern) {
        case PatternKind::kScalarWave: {
          const int phase_rotation =
              static_cast<int>((req.seed + static_cast<std::uint32_t>(cycle)) % 5);
          const bool descending_start = ((req.seed + static_cast<std::uint32_t>(cycle)) % 2) == 1;
          appendScalarWaveCycle(dst, block_start, cycle_bar_plan, band_lo, band_hi, phase_rotation,
                                descending_start, notes_per_beat, mode);
          break;
        }
        case PatternKind::kArpeggio:
          appendArpeggioCycle(dst, block_start, cycle_bar_plan, band_lo, band_hi,
                              static_cast<int>((req.seed + static_cast<std::uint32_t>(cycle)) % 4),
                              notes_per_beat, mode);
          break;
        case PatternKind::kFiguraCorta:
          appendFiguraCortaCycle(dst, block_start, cycle_bar_plan, register_shift, anchor_rotation,
                                 mode);
          break;
        case PatternKind::kSawtooth:
        default:
          appendSawtoothCycle(dst, block_start, cycle_bar_plan, register_shift, anchor_rotation,
                              notes_per_beat, mode);
          break;
      }
    };
    std::vector<MaterialNote> notes;
    build_variant(notes);
    // A statement the arc would carry past the ceiling is taken an octave lower
    // as a whole; one that still overshoots is lowered by the overshoot.
    if (highest(notes) > variation_ceiling && register_shift > 0) {
      register_shift = std::max(register_shift - interval::kOctave, 0);
      notes.clear();
      build_variant(notes);
    }
    while (highest(notes) > variation_ceiling && register_shift > 0) {
      register_shift = std::max(register_shift - (highest(notes) - variation_ceiling), 0);
      notes.clear();
      build_variant(notes);
    }

    const std::size_t beat_base = static_cast<std::size_t>(cycle * cycle_bars) * 3;
    const std::vector<std::uint8_t> cycle_beats(
        ground_beats.begin() + static_cast<std::ptrdiff_t>(beat_base),
        ground_beats.begin() +
            static_cast<std::ptrdiff_t>(beat_base + static_cast<std::size_t>(cycle_bars) * 3));
    scrubGroundParallels(
        notes, block_start, cycle_beats, cycle_bar_plan, out.harmony, FormType::Chaconne,
        previous_v0_bar_head, cycle > 0 ? static_cast<int>(ground_beats[beat_base - 1]) : -1,
        previous_v0_last, kV0RepairFloor, variation_ceiling, /*every_voice_placed=*/true);

    // Compact cadential landing on the piece's final bar. The chaconne coda
    // replaces the repeating dominant bass with a tonic, so its upper voice
    // holds the consonant fifth G before resolving to C.
    if (cycle == cycles - 1 && !notes.empty()) {
      const int near = static_cast<int>(notes.back().pitch);
      constexpr int kPrefinalPc = 7;
      const int up = near + ((kPrefinalPc - (near % 12)) % 12 + 12) % 12;
      int prefinal = (up - near <= near - (up - 12)) ? up : up - 12;
      // Settle the close in the variation's home octave, above the lower
      // voices and below the upper ornament compass.
      while (prefinal > 81)
        prefinal -= 12;
      while (prefinal < 67)
        prefinal += 12;
      const Tick approach_tick = static_cast<Tick>(total_bars - 1) * kTicksPerBar34 - kTicksPerBeat;
      // The bass pair this tone is heard against: the coda's held support tone
      // moving to its dominant. Both are design values written further below,
      // so they are recomputed here rather than read back.
      const int bass_prev = static_cast<int>(ground_pitch[static_cast<std::size_t>(
          (total_bars - 2) % static_cast<int>(ground_pitch.size()))]);
      MaterialNote* approach_note = nullptr;
      MaterialNote* before_approach = nullptr;
      for (MaterialNote& note : notes) {
        if (note.start_tick == approach_tick) {
          approach_note = &note;
          break;
        }
        before_approach = &note;
      }
      const int approach_prev =
          before_approach == nullptr ? -1 : static_cast<int>(before_approach->pitch);
      // The tone the landing is actually reached from: the last one the
      // variation still sounds before the final bar, which is the approach
      // tone only when nothing follows it. Both ends of that arrival are
      // design values -- the landing spells the dominant, the coda bass states
      // the tonic, and a dominant over a tonic is a fifth however either is
      // spelt -- so a fault formed there can be answered only on the way in.
      // Everything from the approach beat onward meets a bass holding its
      // dominant, so the way in is free of any fault of its own.
      const Tick final_bar_tick = static_cast<Tick>(total_bars - 1) * kTicksPerBar34;
      const int coda_tonic = static_cast<int>(ground_pitch.front());
      MaterialNote* tail_note = nullptr;
      for (MaterialNote& note : notes) {
        if (note.start_tick >= final_bar_tick)
          break;
        tail_note = &note;
      }
      if (approach_note != nullptr) {
        // Landing on the dominant is the design value; which dominant tone, and
        // in which octave, is not. Root and fifth are the mode-neutral members
        // of the dominant triad -- the third alone changes with the mode -- so
        // either spells the same approach in major and minor. Rank the
        // candidates by how they meet the bass and take the best. A fixed root
        // two octaves above it leapt down into an octave under every ground
        // whose penultimate tone rises, and no later pass can catch that: this
        // write lands after the line's only guard.
        //
        // The penalties are ranked, not summed as equals: a true parallel
        // outranks a battuta, which outranks a contrary arrival on the perfect
        // interval already sounding, which outranks a hidden perfect, which
        // outranks spelling the dominant as its fifth, which outranks distance.
        // Merging them would let the tone dodge the mildest fault by committing
        // the worst. The hidden rung sits below the battuta because a leap to
        // the dominant over a rising bass is ordinary cadential writing where a
        // converging octave is not, but it sits above colour and distance
        // because the compass holds more than one spelling of the dominant and
        // a third of the similar-motion arrivals have a tone that avoids one,
        // for a handful of wider melodic intervals.
        //
        // Both perfect-motion rungs read BOTH ends of the cadence, not just
        // this one. Ranking the approach alone does remove the arrivals it is
        // aimed at, but the tone it then prefers reaches the final tonic by
        // contrary motion off the same interval -- the fault moves to the far
        // end rather than leaving, and the far end is measured too. Reading
        // both ends removes it at both.
        // How a tone on this beat meets the bass it actually sounds over. The
        // penultimate ground tone is still held here -- the coda states its
        // dominant from the final bar -- so the motion this chooser ranks says
        // nothing about the interval standing at the onset, and it carried no
        // term for that at all. It went unnoticed while the motion penalties
        // were doing the steering; with those answered the colour preference
        // decides, and it prefers the dominant's own spelling whatever that
        // spelling clashes with. Read against the bass, so the fourth counts as
        // the dissonance it is under the lowest line.
        //
        // Weighed rather than filtered, and the same weight at both ends of the
        // re-aim below, so the two trade against each other instead of one
        // being answered at the other's expense.
        const auto clashAt = [&](int pitch) {
          return rule_helpers::isConsonantAboveBass(static_cast<std::uint8_t>(pitch),
                                                    static_cast<std::uint8_t>(bass_prev))
                     ? 0
                     : (1 << 9);
        };
        const auto rankDominantApproach = [&](int prev, int* chosen) {
          int best = -1;
          int best_key = 1 << 20;
          for (const int approach_pc : {7, 2}) {
            for (int cand = 67; cand <= 81; ++cand) {
              if (cand % 12 != approach_pc)
                continue;
              const int parallel_penalty =
                  formsStrictPerfectParallel(prev, cand, bass_prev, kCodaBassDominant) ? (1 << 16)
                                                                                       : 0;
              const int battuta_penalty =
                  formsBattuta(prev, cand, bass_prev, kCodaBassDominant) ? (1 << 12) : 0;
              // When this tone is also the one the landing is reached from, the
              // arrival it makes there is ranked too -- below the fault it would
              // make here and above a battuta. Ranking the two ends as equals
              // lets a candidate that faults at this end tie with one that
              // faults at the far end, and the tie is then settled by colour and
              // distance, which is how a fault gets moved rather than removed.
              // This end is the dearer one: the bass leaves its dominant two
              // octaves below, so a parallel here is an octave, while the
              // landing states the tonic under a dominant, where it is a fifth.
              const int landing_penalty =
                  (tail_note == approach_note &&
                   formsStrictPerfectParallel(cand, prefinal, kCodaBassDominant, coda_tonic))
                      ? (1 << 14)
                      : 0;
              const int anti_penalty =
                  (formsAntiParallelPerfect(prev, cand, bass_prev, kCodaBassDominant) ||
                   (tail_note == approach_note &&
                    formsAntiParallelPerfect(cand, prefinal, kCodaBassDominant, coda_tonic)))
                      ? (1 << 11)
                      : 0;
              // Read at both ends, like the anti-parallel above it and for the
              // same reason: a class ranked at one end only is not removed by
              // the ranking, it is moved to the other end, where the sweep that
              // measures the composed surface cannot see it.
              const int hidden_penalty =
                  (formsPerfectParallel(prev, cand, bass_prev, kCodaBassDominant) ||
                   (tail_note == approach_note &&
                    formsPerfectParallel(cand, prefinal, kCodaBassDominant, coda_tonic)))
                      ? (1 << 10)
                      : 0;
              const int clash_penalty = clashAt(cand);
              const int colour_penalty = (approach_pc == 7) ? 0 : (1 << 8);
              const int step = (prev >= 0) ? std::abs(cand - prev) : 0;
              const int key = parallel_penalty + landing_penalty + battuta_penalty + anti_penalty +
                              hidden_penalty + clash_penalty + colour_penalty + step;
              if (key < best_key) {
                best_key = key;
                best = cand;
              }
            }
          }
          if (chosen != nullptr)
            *chosen = best;
          return best_key;
        };
        int chosen = -1;
        int chosen_key = rankDominantApproach(approach_prev, &chosen);
        // Re-aim the tone this approach is reached FROM, wherever that lowers
        // the fault. It is the only free tone in reach, and it is genuinely
        // free: the coda's support tone is held from the start of this bar to
        // the approach beat, so any onset strictly inside that span meets an
        // oblique bass and can fault against nothing.
        //
        // Offered for any fault, not only a parallel. Every tone this compass
        // holds over the coda's dominant is a perfect interval with it -- the
        // two spellings of the dominant an octave apart, and its fifth -- so
        // which fault the approach forms is settled entirely by the interval it
        // is reached BY, and this is the end that settles it. Gated at the
        // parallel, the hidden perfect had a repair it could always reach and
        // was never once offered it.
        //
        // The whole window is read and the lowest key kept, rather than the
        // first tone under a threshold: a nearer tone that only downgrades the
        // fault would otherwise be taken while a clean one stood one step
        // further out. Ties fall to the nearest, and the tone already chosen is
        // the floor, so a re-aim can only lower the key.
        //
        // Held inside the line's own compass rather than the arrival's, and
        // reaching an octave rather than a fourth. The tone being re-aimed
        // belongs to the variation, which need not run in the register the
        // cadence lands in: measured against the arrival's octave instead,
        // every candidate was refused outright wherever the variation sat
        // below it, and where the variation sat an octave below, no reach short
        // of one could put the approach within a step of where it is going.
        int line_lo = 127;
        int line_hi = 0;
        for (const MaterialNote& note : notes) {
          line_lo = std::min(line_lo, static_cast<int>(note.pitch));
          line_hi = std::max(line_hi, static_cast<int>(note.pitch));
        }
        const Tick support_start = final_bar_tick - kTicksPerBar34;
        if (before_approach != nullptr && before_approach->start_tick > support_start) {
          const int prev_original = static_cast<int>(before_approach->pitch);
          int best_prev = -1;
          int best_note = chosen;
          int best_key = chosen_key + clashAt(prev_original);
          if (best_key > 0) {
            for (int dist = 1; dist <= 12; ++dist) {
              for (const int sgn : {-1, 1}) {
                const int prev_cand = prev_original + sgn * dist;
                if (prev_cand < line_lo || prev_cand > line_hi ||
                    !detail::inScale(prev_cand, mode, &kCodaDominantChord)) {
                  continue;
                }
                int trial = -1;
                const int trial_key = rankDominantApproach(prev_cand, &trial) + clashAt(prev_cand);
                if (trial_key < best_key) {
                  best_key = trial_key;
                  best_note = trial;
                  best_prev = prev_cand;
                }
              }
            }
          }
          if (best_prev >= 0) {
            before_approach->pitch = static_cast<std::uint8_t>(best_prev);
            chosen = best_note;
          }
        }
        approach_note->pitch = static_cast<std::uint8_t>(chosen >= 0 ? chosen : 67);
      }
      // A figuration tone standing between the approach beat and the landing
      // carries no such ranking of its own: the block's only guard reads the
      // ground at bar heads, and this onset is neither. It is re-aimed to the
      // nearest scale tone of the same compass that leaves the arrival clean.
      //
      // Ranked rather than filtered, and for the same reason the approach beat
      // is. Demanding a fully free arrival outright would reject the whole
      // compass on the bars where none exists and leave the tone exactly as it
      // was -- including where a merely hidden one was in reach and the tone in
      // place is the true parallel. Each accept level re-offers the whole
      // compass, so a clean tone is always preferred to one that only
      // downgrades the fault.
      if (tail_note != nullptr && tail_note != approach_note) {
        const auto tailFaultRank = [&](int cand) {
          if (formsStrictPerfectParallel(cand, prefinal, kCodaBassDominant, coda_tonic))
            return 2;
          if (formsPerfectParallel(cand, prefinal, kCodaBassDominant, coda_tonic) ||
              formsAntiParallelPerfect(cand, prefinal, kCodaBassDominant, coda_tonic))
            return 1;
          return 0;
        };
        const int original = static_cast<int>(tail_note->pitch);
        const int design_rank = tailFaultRank(original);
        for (int accept = 0; accept < design_rank; ++accept) {
          bool placed = false;
          for (int dist = 1; dist <= 12 && !placed; ++dist) {
            for (const int sgn : {-1, 1}) {
              const int cand = original + sgn * dist;
              if (cand < 67 || cand > 81 || !detail::inScale(cand, mode, &kCodaDominantChord) ||
                  tailFaultRank(cand) > accept)
                continue;
              tail_note->pitch = static_cast<std::uint8_t>(cand);
              placed = true;
              break;
            }
          }
          if (placed)
            break;
        }
      }
      appendCompactCadentialLanding(notes, static_cast<Tick>(total_bars - 1) * kTicksPerBar34,
                                    kTicksPerBar34, prefinal, prefinal - kPrefinalPc, 3);
    }

    if (!notes.empty()) {
      previous_v0_bar_head =
          pitchAtBarHead(notes, block_start + static_cast<Tick>(cycle_bars - 1) * kTicksPerBar34);
      previous_v0_last = static_cast<int>(notes.back().pitch);
    }

    VariationDecl var;
    // Role assignment. Cycle 0 is the plain Ground-role statement (quarters
    // only, so variation_role_ornament_constraint stays satisfied -- no
    // sub-quarter note may carry the Ground role). Every later (subdivided)
    // cycle rotates through Respond -> Propel -> Assert, never re-using
    // Ground, since those blocks contain eighths / sixteenths. The climax
    // cycle is always Assert (the peak role).
    static constexpr VariationRole kActiveRoles[3] = {VariationRole::Respond, VariationRole::Propel,
                                                      VariationRole::Assert};
    VariationRole role =
        ground_role ? VariationRole::Ground
                    : (point.is_climax ? VariationRole::Assert : kActiveRoles[(cycle - 1) % 3]);
    var.role = role;
    var.voice = 0;
    var.start_tick = block_start;
    var.end_tick = block_end;
    var.density_level = tier;
    var.notes = std::move(notes);
    out.material.variations.push_back(std::move(var));
  }

  // --- V1 middle voice: the line that realises the chords the ground implies,
  // written after both outer lines so every tone is chosen against them. ---
  std::vector<bool> middle_present(static_cast<std::size_t>(cycles), false);
  std::vector<MaterialNote> middle_notes;
  // The cadence takes the line over on the penultimate bar's closing beat.
  appendChaconneMiddleVoice(
      middle_notes, out.material.variations, ground, cycle_bar_plan, variation_notes_per_beat, mode,
      static_cast<Tick>(total_bars - 1) * kTicksPerBar34 - kTicksPerBeat, req.seed, middle_present);
  if (!out.material.variations.empty()) {
    // The coda holds the support tone through the penultimate bar, steps to
    // its dominant on that bar's closing beat and states the tonic under the
    // final bar.
    const Tick final_bar_tick = static_cast<Tick>(total_bars - 1) * kTicksPerBar34;
    closeMiddleVoiceOnCadence(middle_notes, out.material.variations.back().notes, final_bar_tick,
                              final_bar_tick - kTicksPerBeat, kTicksPerBar34,
                              static_cast<int>(ground_pitch[static_cast<std::size_t>(
                                  (total_bars - 2) % static_cast<int>(ground_pitch.size()))]),
                              kCodaBassDominant, static_cast<int>(ground_pitch.front()),
                              picardy || !minor);
  }
  if (!middle_notes.empty()) {
    TrioVoiceLine middle_line;
    middle_line.voice = 1;
    middle_line.manual = 1;  // documentary (Swell): V1 = the middle line.
    middle_line.notes = std::move(middle_notes);
    out.material.trio_voices.push_back(std::move(middle_line));
  }

  {
    std::vector<std::pair<VoiceId, const std::vector<MaterialNote>*>> parts;
    for (const auto& variation : out.material.variations)
      parts.emplace_back(variation.voice, &variation.notes);
    for (const TrioVoiceLine& line : out.material.trio_voices)
      parts.emplace_back(line.voice, &line.notes);
    withdrawClashingDiminution(ground, joinLinesByVoice(parts), total_bars);
  }

  // --- VoicePlan: V2 ground carrier, V1 middle voice per statement and V0
  // variation carrier per statement. The chaconne replaces the final ground bar
  // with an explicitly declared coda; the register order V0 > V1 > V2 holds at
  // every shared tick, so no voice crossing occurs. ---
  out.voice_plan.num_voices = 3;
  const VoiceId ground_voice = 2;

  Span ground_span;
  ground_span.id = 0;
  ground_span.start_tick = 0;
  const Tick final_bar_tick = static_cast<Tick>(total_bars - 1) * kTicksPerBar34;
  const Tick final_approach_tick = final_bar_tick - kTicksPerBeat;
  ground_span.end_tick = final_bar_tick - kTicksPerBar34;
  ground_span.voice = ground_voice;
  ground_span.intent = VoiceIntent::GroundCarrier;
  ground_span.subdivision = Subdivision::Quarter;  // unused by verbatim replay.
  out.voice_plan.spans.push_back(ground_span);

  CodaDecl coda;
  coda.voice = ground_voice;
  MaterialNote support;
  support.start_tick = final_bar_tick - kTicksPerBar34;
  support.duration = kTicksPerBar34 - kTicksPerBeat;
  support.pitch = ground_pitch[static_cast<std::size_t>((total_bars - 2) %
                                                        static_cast<int>(ground_pitch.size()))];
  coda.notes.push_back(support);
  MaterialNote dominant;
  dominant.start_tick = final_approach_tick;
  dominant.duration = kTicksPerBeat;
  dominant.pitch = 43;  // G2.
  coda.notes.push_back(dominant);
  MaterialNote tonic;
  tonic.start_tick = final_bar_tick;
  tonic.duration = kTicksPerBar34;
  tonic.pitch = ground_pitch.front();
  coda.notes.push_back(tonic);
  out.material.coda_extensions.push_back(std::move(coda));

  Span coda_span;
  coda_span.id = static_cast<SpanId>(1 + cycles);
  coda_span.start_tick = support.start_tick;
  coda_span.end_tick = tonic.start_tick + tonic.duration;
  coda_span.voice = ground_voice;
  coda_span.intent = VoiceIntent::CodaCarrier;
  coda_span.subdivision = Subdivision::Quarter;
  out.voice_plan.spans.push_back(coda_span);

  ChordEvent approach;
  approach.start_tick = final_approach_tick;
  approach.root_pc = 7;
  approach.quality = ChordQuality::Dominant7;
  approach.degree = RomanNumeral::V;
  approach.function = HarmonicFunction::D;
  approach.has_degree = true;
  out.harmony.chords.insert(out.harmony.chords.end() - 1, approach);
  out.harmony.cadences.push_back({final_bar_tick, CadenceType::ImperfectAuthentic});

  for (int cycle = 0; cycle < cycles; ++cycle) {
    Span var_span;
    var_span.id = static_cast<SpanId>(1 + cycle);
    var_span.start_tick = static_cast<Tick>(cycle * cycle_bars) * kTicksPerBar34;
    var_span.end_tick = var_span.start_tick + period;
    var_span.voice = 0;
    var_span.intent = VoiceIntent::VariationCarrier;
    var_span.subdivision = Subdivision::Quarter;  // unused by verbatim replay.
    out.voice_plan.spans.push_back(var_span);
  }

  // The middle voice's statements, after the ids the ground, the coda and the
  // variation statements already hold.
  SpanId next_span_id = static_cast<SpanId>(2 + cycles);
  for (int cycle = 0; cycle < cycles; ++cycle) {
    if (!middle_present[static_cast<std::size_t>(cycle)])
      continue;
    Span middle_span;
    middle_span.id = next_span_id++;
    middle_span.start_tick = static_cast<Tick>(cycle * cycle_bars) * kTicksPerBar34;
    middle_span.end_tick = middle_span.start_tick + period;
    middle_span.voice = 1;
    middle_span.intent = VoiceIntent::TrioVoiceCarrier;
    middle_span.subdivision = Subdivision::Quarter;  // unused by verbatim replay.
    out.voice_plan.spans.push_back(middle_span);
  }

  return out;
}

/// @brief Append the notes of `notes` sounding in [from_tick, to_tick).
void appendSounding(const std::vector<MaterialNote>& notes, Tick from_tick, Tick to_tick,
                    std::vector<MaterialNote>* out) {
  std::copy_if(notes.begin(), notes.end(), std::back_inserter(*out), [&](const MaterialNote& note) {
    return note.start_tick < to_tick && note.start_tick + note.duration > from_tick;
  });
}

/// @brief How the middle line goes on from a cadence, in the order an interior one tries them.
///        A close tries the first alone.
enum class WayOn : std::uint8_t {
  kOwnTones,       // The line's own next tones, or the resolution held to the bar head.
  kWrittenStep,    // A quarter written on a chord tone a step from the resolution.
  kWrittenSkip,    // The same, a skip of up to a fifth from it.
  kRest,           // A beat of rest, re-entered cleanly.
  kRestOverFault,  // The same with a hidden re-entry, where the bare line writes a fault.
  kBareRest,       // A beat of rest whatever the re-entry forms.
};

/// @brief The three lines around one cadence, the top as it would ship.
struct CadenceLines {
  std::vector<MaterialNote> top;
  std::vector<MaterialNote> middle;
  std::vector<MaterialNote> ground;

  /// Points into these lines, which must outlive it.
  std::vector<TextureVoice> texture() { return {{0, {&top}}, {1, {&middle}}, {2, {&ground}}}; }
};

/// @brief `notes` with the beat from `beat_tick` replaced by one quarter; a note sounding
///        over the end of that beat is struck there.
std::vector<MaterialNote> withWrittenBeat(const std::vector<MaterialNote>& notes, Tick beat_tick,
                                          int pitch) {
  const Tick beat_end = beat_tick + kTicksPerBeat;
  std::vector<MaterialNote> out;
  out.reserve(notes.size() + 1);
  MaterialNote written;
  written.start_tick = beat_tick;
  written.duration = kTicksPerBeat;
  written.pitch = static_cast<std::uint8_t>(pitch);
  bool placed = false;
  for (const MaterialNote& note : notes) {
    const Tick note_end = note.start_tick + note.duration;
    if (note.start_tick < beat_tick) {
      out.push_back(note);
      out.back().duration = std::min(note_end, beat_tick) - note.start_tick;
    }
    if (!placed && note_end > beat_tick) {
      out.push_back(written);
      placed = true;
    }
    if (note_end > beat_end) {
      out.push_back(note);
      out.back().start_tick = std::max(note.start_tick, beat_end);
      out.back().duration = note_end - out.back().start_tick;
    }
  }
  return out;
}

/// @brief Tones to write in the beat after a resolution, nearest first: steps from it, or
///        skips up to a fifth. Equal distances go to the one nearer the tone that follows.
std::vector<int> writtenBeatTones(WayOn way, int resolution, int following) {
  std::vector<int> tones;
  if (way == WayOn::kWrittenStep) {
    tones = {resolution + 1, resolution - 1, resolution + 2, resolution - 2};
  } else {
    for (const int size :
         {interval::kMinor3rd, interval::kMajor3rd, interval::kPerfect4th, interval::kPerfect5th}) {
      tones.push_back(resolution + size);
      tones.push_back(resolution - size);
    }
  }
  std::stable_sort(tones.begin(), tones.end(), [&](int lhs, int rhs) {
    if (way != WayOn::kWrittenStep && std::abs(lhs - resolution) != std::abs(rhs - resolution))
      return std::abs(lhs - resolution) < std::abs(rhs - resolution);
    return std::abs(lhs - following) < std::abs(rhs - following);
  });
  return tones;
}

/// @brief Lead the middle line on from a cadence by one way.
///
/// A written tone is a tone of the bar's chord on the beat, consonant there with both other
/// lines and never a second leading tone; the running top may pass over it. It leads to the
/// line's next tone by no forbidden interval and none past an octave. planResumption judges
/// the rest, and reads every way on without a rest as one line.
///
/// @param plan The harmony the melodic predicates read.
/// @param way The way tried.
/// @param chord The cadence bar's chord.
/// @param[in,out] lines The lines around the cadence; `middle` takes a written tone.
/// @param[in,out] pattern The figure; its release and resume ticks are written on success.
/// @return False when this way is not open; `lines` is unchanged then.
bool leadOn(const HarmonicPlan& plan, WayOn way, const detail::ChordSpec& chord,
            CadenceLines& lines, SuspensionPattern* pattern) {
  const Tick next_beat = pattern->resolution_tick + kTicksPerBeat;
  const Tick bar_head = next_beat + kTicksPerBeat;
  const std::vector<const std::vector<MaterialNote>*> others = {&lines.top, &lines.ground};
  if (way == WayOn::kBareRest) {
    pattern->release_tick = next_beat;
    pattern->resume_tick = bar_head;
    return true;
  }
  if (way == WayOn::kOwnTones)
    return planResumption(plan, lines.texture(), 1, RestOffer::kNone, pattern,
                          /*sung_through=*/true);
  if (way == WayOn::kRest)
    return planResumption(plan, lines.texture(), 1, RestOffer::kClean, pattern,
                          /*sung_through=*/true);
  const int following = soundingMaterialPitch(lines.middle, bar_head);
  if (following < 0)
    return false;
  if (way == WayOn::kRestOverFault) {
    const int leaving = soundingMaterialPitch(lines.middle, bar_head - 1);
    const bool bare_fault = std::any_of(others.begin(), others.end(), [&](const auto* other) {
      const int other_now = soundingMaterialPitch(*other, bar_head);
      return other_now >= 0 &&
             perfectMotionRank(leaving, following, soundingMaterialPitch(*other, bar_head - 1),
                               other_now) != kMotionRankClean;
    });
    return bare_fault && planResumption(plan, lines.texture(), 1, RestOffer::kHidden, pattern,
                                        /*sung_through=*/true);
  }

  const int bass = soundingMaterialPitch(lines.ground, next_beat);
  const auto stands = [&](int tone) {
    const bool leading = rule_helpers::isLeadingTone(static_cast<std::uint8_t>(tone), plan);
    return std::all_of(others.begin(), others.end(), [&](const auto* other) {
      const int pitch = soundingMaterialPitch(*other, next_beat);
      const bool doubled =
          leading && std::any_of(other->begin(), other->end(), [&](const MaterialNote& note) {
            return note.start_tick < bar_head && note.start_tick + note.duration > next_beat &&
                   (note.pitch - tone) % 12 == 0;
          });
      return !doubled &&
             (pitch < 0 || rule_helpers::isBassSensitiveConsonance(
                               static_cast<std::uint8_t>(tone), static_cast<std::uint8_t>(pitch),
                               static_cast<std::uint8_t>(bass < 0 ? tone : std::min(tone, bass))));
    });
  };
  const detail::PcMask chord_tones = detail::chordPcMask(chord);
  for (const int tone : writtenBeatTones(way, pattern->resolution_pitch, following)) {
    if ((chord_tones & detail::pcBit(tone)) == 0 ||
        std::abs(following - tone) > interval::kOctave ||
        rule_helpers::isForbiddenMelodicLeap(static_cast<std::uint8_t>(tone),
                                             static_cast<std::uint8_t>(following), plan, next_beat,
                                             bar_head) ||
        !stands(tone) ||
        !soundsFreeOfOthers(plan, lines.texture(), 1, static_cast<std::uint8_t>(tone), next_beat,
                            bar_head))
      continue;
    CadenceLines written = lines;
    written.middle = withWrittenBeat(lines.middle, next_beat, tone);
    SuspensionPattern led = *pattern;
    if (!planResumption(plan, written.texture(), 1, RestOffer::kNone, &led,
                        /*sung_through=*/true) ||
        led.release_tick != next_beat)
      continue;
    *pattern = led;
    lines.middle = std::move(written.middle);
    return true;
  }
  return false;
}

/// @brief Another landing for the closing top: the tone struck on the resolution, and the
///        final bar's, moved by these semitones.
struct Landing {
  Tick landing_tick = 0;
  Tick final_tick = 0;
  int shift = 0;
  int final_shift = 0;
};

/// @brief `notes` of the top line with its closing landing moved.
std::vector<MaterialNote> relanded(std::vector<MaterialNote> notes, const Landing& landing) {
  for (MaterialNote& note : notes) {
    if (note.start_tick == landing.landing_tick)
      note.pitch = static_cast<std::uint8_t>(note.pitch + landing.shift);
    else if (note.start_tick == landing.final_tick)
      note.pitch = static_cast<std::uint8_t>(note.pitch + landing.final_shift);
  }
  return notes;
}

/// @brief What a closing top's tone at the dominant's head leaves unanswered.
enum class TopFault : std::uint8_t {
  kNone,
  kSeventh,      // A second or seventh over the ground that does not fall by step.
  kFourth,       // A fourth over the ground that does not fall by step.
  kLeadingTone,  // A leading tone that does not rise to the tonic.
};

/// @brief Where the closing top moves by a seventh or by more than an octave.
struct WideLeaps {
  bool into = false;    ///< Onto its tone at the dominant's head.
  bool out_of = false;  ///< Away from that tone.
};

/// @brief What a cadence search may offer.
struct CadenceSearch {
  Landing landing;
  /// The line rests after the resolution and only the highest register of each type is read.
  bool bare_rest = false;
  /// The one fault the closing top may keep, and the wide leaps it may.
  TopFault kept_fault = TopFault::kNone;
  WideLeaps kept_leaps;
};

/// @brief A cadence figure and the top line it is voiced against, as they would ship.
struct CadenceDesign {
  SuspensionPattern pattern;
  int accented_pitch = 0;  ///< The top's tone over the suspension.
  /// The top is also revoiced on the preparation beat, and every tone from the resolution
  /// on moves by `landing_offset`.
  bool joint = false;
  int preparation_pitch = 0;
  int landing_offset = 0;
  /// The chord that must be declared a seventh to admit the preparation; -1 for none.
  std::ptrdiff_t seventh_event = -1;
  Landing landing;
  int written_pitch = -1;  ///< A quarter written at the release; -1 for none.
  /// The final bar's tones where the middle line brings the leading tone to it; -1 for the
  /// authored ones.
  int final_top = -1;
  int final_middle = -1;
};

/// @brief `notes` of the top line as `design` voices them.
std::vector<MaterialNote> voicedTop(const std::vector<MaterialNote>& notes,
                                    const CadenceDesign& design) {
  const Tick preparation_tick = design.pattern.preparation_tick;
  const Tick suspension_tick = design.pattern.suspension_tick;
  const Tick resolution_tick = design.pattern.resolution_tick;
  std::vector<MaterialNote> rewritten;
  rewritten.reserve(notes.size() + 2);
  for (const MaterialNote& note : notes) {
    const Tick note_end = note.start_tick + note.duration;
    if (!design.joint) {
      if (note.start_tick > suspension_tick || suspension_tick >= note_end) {
        rewritten.push_back(note);
        continue;
      }
      if (note.start_tick < suspension_tick) {
        MaterialNote before = note;
        before.duration = suspension_tick - note.start_tick;
        rewritten.push_back(before);
      }
      MaterialNote accented = note;
      accented.start_tick = suspension_tick;
      accented.duration = std::min(note_end, resolution_tick) - suspension_tick;
      accented.pitch = static_cast<std::uint8_t>(design.accented_pitch);
      rewritten.push_back(accented);
      if (note_end > resolution_tick) {
        MaterialNote after = note;
        after.start_tick = resolution_tick;
        after.duration = note_end - resolution_tick;
        rewritten.push_back(after);
      }
      continue;
    }
    std::array<Tick, 5> cuts = {note.start_tick, note_end, note_end, note_end, note_end};
    std::size_t cut_count = 2;
    for (const Tick boundary : {preparation_tick, suspension_tick, resolution_tick}) {
      if (note.start_tick < boundary && boundary < note_end)
        cuts[cut_count++] = boundary;
    }
    if (cut_count > 2) {
      std::sort(cuts.begin(), cuts.begin() + static_cast<std::ptrdiff_t>(cut_count));
      cut_count = static_cast<std::size_t>(
          std::unique(cuts.begin(), cuts.begin() + static_cast<std::ptrdiff_t>(cut_count)) -
          cuts.begin());
    }
    for (std::size_t segment = 0; segment + 1 < cut_count; ++segment) {
      MaterialNote part = note;
      part.start_tick = cuts[segment];
      part.duration = cuts[segment + 1] - cuts[segment];
      const Tick midpoint = part.start_tick + part.duration / 2;
      if (design.joint && midpoint >= preparation_tick && midpoint < suspension_tick &&
          note.start_tick <= preparation_tick && preparation_tick < note_end)
        part.pitch = static_cast<std::uint8_t>(design.preparation_pitch);
      else if (midpoint >= suspension_tick && midpoint < resolution_tick &&
               note.start_tick <= suspension_tick && suspension_tick < note_end)
        part.pitch = static_cast<std::uint8_t>(design.accented_pitch);
      else if (design.joint && midpoint >= resolution_tick)
        part.pitch =
            static_cast<std::uint8_t>(static_cast<int>(note.pitch) + design.landing_offset);
      rewritten.push_back(part);
    }
  }
  return rewritten;
}

/// @brief Take a leading tone the middle line holds up to the final bar to the tonic above it.
///
/// The chord's third, which the middle line would have leapt to, goes to the top by step.
/// @param lines The lines around the close, the top as voiced.
/// @param final_tick The final bar's head.
/// @param manual_ceiling Highest tone the top may take.
/// @param[in,out] design Its pattern is read; the final tones are written where they change.
/// @return False where the third does not lie a step off or an arrival is not clean.
bool answerLeadingToneAtTheEnd(const CadenceLines& lines, Tick final_tick, int manual_ceiling,
                               CadenceDesign* design) {
  const int leading = design->pattern.resolution_pitch;
  const int authored = soundingMaterialPitch(lines.middle, final_tick);
  if (design->pattern.release_tick != final_tick || leading % 12 != interval::kMajor7th ||
      authored < 0 || authored % 12 == 0)
    return true;
  const int tonic = leading + 1;
  const int top_from = soundingMaterialPitch(lines.top, final_tick - 1);
  const int top_to = soundingMaterialPitch(lines.top, final_tick);
  const int bass_from = soundingMaterialPitch(lines.ground, final_tick - 1);
  const int bass_to = soundingMaterialPitch(lines.ground, final_tick);
  const int third = top_to + authored % 12;
  const int step = std::abs(third - top_from);
  if (top_to % 12 != 0 ||
      (authored % 12 != interval::kMinor3rd && authored % 12 != interval::kMajor3rd) ||
      (step != 1 && step != 2) || third > manual_ceiling || third <= tonic || tonic <= bass_to ||
      perfectMotionRank(top_from, third, bass_from, bass_to) != kMotionRankClean ||
      perfectMotionRank(leading, tonic, bass_from, bass_to) != kMotionRankClean ||
      perfectMotionRank(top_from, third, leading, tonic) != kMotionRankClean)
    return false;
  design->final_top = third;
  design->final_middle = tonic;
  return true;
}

/// @brief Give the note of `notes` that starts at `tick` another pitch.
void repitchAt(std::vector<MaterialNote>* notes, Tick tick, int pitch) {
  for (MaterialNote& note : *notes) {
    if (note.start_tick == tick)
      note.pitch = static_cast<std::uint8_t>(pitch);
  }
}

/// @brief The wide leaps of the top around the tone sounding at `tick`.
WideLeaps wideLeapsAt(const std::vector<MaterialNote>& top, Tick tick) {
  const int struck = soundingMaterialPitch(top, tick);
  const MaterialNote* before = nullptr;
  const MaterialNote* after = nullptr;
  for (const MaterialNote& note : top) {
    if (note.start_tick + note.duration <= tick &&
        (before == nullptr || note.start_tick > before->start_tick))
      before = &note;
    if (note.start_tick > tick && (after == nullptr || note.start_tick < after->start_tick))
      after = &note;
  }
  const auto wide = [struck](const MaterialNote* other) {
    if (other == nullptr || struck < 0)
      return false;
    const int size = std::abs(struck - static_cast<int>(other->pitch));
    return size == interval::kMinor7th || size == interval::kMajor7th || size > interval::kOctave;
  };
  return {wide(before), wide(after)};
}

/// @brief What the top's tone at `tick` leaves unanswered over the ground.
TopFault topFaultAt(const CadenceLines& lines, Tick tick) {
  const int struck = soundingMaterialPitch(lines.top, tick);
  const int bass = soundingMaterialPitch(lines.ground, tick);
  if (struck < 0 || bass < 0)
    return TopFault::kNone;
  const MaterialNote* next = nullptr;
  for (const MaterialNote& note : lines.top) {
    if (note.start_tick > tick && note.pitch != struck &&
        (next == nullptr || note.start_tick < next->start_tick))
      next = &note;
  }
  if (struck % 12 == interval::kMajor7th && next != nullptr && next->pitch != struck + 1)
    return TopFault::kLeadingTone;
  if (next != nullptr && (struck - next->pitch == 1 || struck - next->pitch == 2))
    return TopFault::kNone;
  switch (((struck - bass) % 12 + 12) % 12) {
    case 1:
    case 2:
    case 10:
    case 11:
      return TopFault::kSeventh;
    case interval::kPerfect4th:
      return TopFault::kFourth;
    default:
      return TopFault::kNone;
  }
}

/// @brief Whether a moved landing is reached by a fifth at most through no forbidden interval,
///        falls to the final bar without a perfect-motion fault over the ground, and stays above
///        the middle line at every onset from the beat after it.
bool landsCleanly(const HarmonicPlan& plan, const CadenceLines& lines, const Landing& landing) {
  const Tick tick = landing.landing_tick;
  const int before = soundingMaterialPitch(lines.top, tick - 1);
  const int landed = soundingMaterialPitch(lines.top, tick);
  if (before < 0 || std::abs(landed - before) > interval::kPerfect5th ||
      rule_helpers::isForbiddenMelodicLeap(static_cast<std::uint8_t>(before),
                                           static_cast<std::uint8_t>(landed), plan, tick - 1, tick))
    return false;
  if (perfectMotionRank(soundingMaterialPitch(lines.top, landing.final_tick - 1),
                        soundingMaterialPitch(lines.top, landing.final_tick),
                        soundingMaterialPitch(lines.ground, landing.final_tick - 1),
                        soundingMaterialPitch(lines.ground, landing.final_tick)) !=
      kMotionRankClean)
    return false;
  const auto above_at_onsets = [&](const std::vector<MaterialNote>& notes) {
    return std::all_of(notes.begin(), notes.end(), [&](const MaterialNote& note) {
      return note.start_tick < tick + kTicksPerBeat ||
             soundingMaterialPitch(lines.top, note.start_tick) >
                 soundingMaterialPitch(lines.middle, note.start_tick);
    });
  };
  return above_at_onsets(lines.top) && above_at_onsets(lines.middle);
}

/// @brief Search the suspension over the head of `sus_bar` in the middle line of the
///        finished score. Nothing is written.
///
/// A line that goes on arrives without a perfect-motion fault: an interior cadence prefers that
/// and a close demands it.
/// @param out The score, with every cadence installed so far.
/// @param req The resolved request.
/// @param plan One chord for each bar of the cycle.
/// @param manual_ceiling Highest tone the top may take.
/// @param sus_bar The cadence bar.
/// @param search What may be offered; the default is the line going on under the authored top.
/// @return The first design admitted, or none.
std::optional<CadenceDesign> designCadence(const HarnessFixture& out, const ResolvedRequest& req,
                                           const std::vector<CycleBar>& plan, int manual_ceiling,
                                           int sus_bar, const CadenceSearch& search = {}) {
  std::vector<PassacagliaVariation> tops = out.material.passacaglia_variations;
  for (PassacagliaVariation& variation : tops)
    variation.notes = relanded(std::move(variation.notes), search.landing);
  const Tick suspension_tick = static_cast<Tick>(sus_bar) * kTicksPerBar34;
  const Tick preparation_tick = suspension_tick - kTicksPerBeat;
  const Tick resolution_tick = suspension_tick + kTicksPerBeat;
  const Tick period = out.material.passacaglia_ground_period;
  const auto groundPitchAt = [&](Tick tick) {
    return soundingMaterialPitch(out.material.passacaglia_ground,
                                 period == 0 ? tick : tick % period);
  };
  const auto upperPitchAt = [&](Tick tick) {
    int pitch = -1;
    for (const auto& variation : tops) {
      const int candidate = soundingMaterialPitch(variation.notes, tick);
      if (candidate >= 0)
        pitch = candidate;
    }
    return pitch;
  };
  // The latest V0 onset strictly before a tick. The union-onset reading pairs
  // the last tone that sounded with the next one that starts, so a running
  // figuration must be sampled at its own onsets -- reading V0 one tick back
  // returns the tone it is still holding, which is a different pair.
  // `onset_tick`, when given, receives where that onset falls -- the caller
  // needs it to tell an onset the suspension rewrite will overwrite from one
  // the running figuration keeps.
  const auto upperOnsetBefore = [&](Tick tick, Tick* onset_tick) {
    int pitch = -1;
    Tick best = 0;
    for (const auto& variation : tops) {
      for (const MaterialNote& note : variation.notes) {
        if (note.start_tick < tick && (pitch < 0 || note.start_tick >= best)) {
          best = note.start_tick;
          pitch = static_cast<int>(note.pitch);
        }
      }
    }
    if (onset_tick != nullptr)
      *onset_tick = best;
    return pitch;
  };
  const auto upperOnsetAfter = [&](Tick tick, Tick* onset_tick) {
    int pitch = -1;
    Tick earliest = std::numeric_limits<Tick>::max();
    for (const auto& variation : tops) {
      for (const MaterialNote& note : variation.notes) {
        if (note.start_tick > tick && note.start_tick < earliest) {
          earliest = note.start_tick;
          pitch = static_cast<int>(note.pitch);
        }
      }
    }
    if (onset_tick != nullptr && pitch >= 0)
      *onset_tick = earliest;
    return pitch;
  };
  const auto counterOnsetBefore = [&](Tick tick) {
    int pitch = -1;
    Tick best = 0;
    for (const TrioVoiceLine& line : out.material.trio_voices) {
      for (const MaterialNote& note : line.notes) {
        if (note.start_tick < tick && (pitch < 0 || note.start_tick >= best)) {
          best = note.start_tick;
          pitch = static_cast<int>(note.pitch);
        }
      }
    }
    return pitch;
  };
  const int bass_prep = groundPitchAt(preparation_tick);
  const int bass_sus = groundPitchAt(suspension_tick);
  const int bass_res = groundPitchAt(resolution_tick);
  const int original_upper_prep = upperPitchAt(preparation_tick);
  const int original_upper_sus = upperPitchAt(suspension_tick);
  const int original_upper_res = upperPitchAt(resolution_tick);
  const int previous_upper_head = upperPitchAt(suspension_tick - kTicksPerBar34);
  const int previous_ground = groundPitchAt(suspension_tick - kTicksPerBar34);
  // The bar the suspension resolves into is read for the same reason its
  // approach is. The rewrite replaces the V0 tone AT this bar head, so it
  // decides two motions against the ground, not one, and a tone vetted only
  // on the way in is free to leave in perfect motion with the bass. Every
  // cycle cadence has a bar after it that states the ground again.
  const int next_upper_head = upperPitchAt(suspension_tick + kTicksPerBar34);
  const int next_ground = groundPitchAt(suspension_tick + kTicksPerBar34);
  // The bar-head chain above reads the ground at the grain a whole-bar ground
  // moves at. A cycle that states the ground in quarters moves three times
  // inside that span, and the pair a listener hears -- the pair the audit
  // samples -- is the figuration's own last onset against the ground sounding
  // under it, one beat back. The ground-parallel scrub already vetted that
  // onset at beat grain, but this rewrite lands after it and replaces the tone
  // it approved, so the beat-grain reference has to be re-read here or the
  // suspension is free to walk into the ground in fifths.
  Tick prior_upper_onset = 0;
  const int prior_upper = upperOnsetBefore(suspension_tick, &prior_upper_onset);
  const int prior_upper_ground = prior_upper >= 0 ? groundPitchAt(prior_upper_onset) : -1;
  int upper_window_min = 127;
  for (const auto& variation : tops) {
    for (const MaterialNote& note : variation.notes) {
      if (note.start_tick < resolution_tick + kTicksPerBeat &&
          note.start_tick + note.duration > preparation_tick)
        upper_window_min = std::min(upper_window_min, static_cast<int>(note.pitch));
    }
  }
  const CycleBar& suspension_chord =
      plan[static_cast<std::size_t>(sus_bar % kPassacagliaCycleBars)];
  const detail::ChordSpec suspension_spec{suspension_chord.root_pc, suspension_chord.minor,
                                          suspension_chord.seventh};
  const CycleBar& preparation_chord =
      plan[static_cast<std::size_t>((sus_bar + kPassacagliaCycleBars - 1) % kPassacagliaCycleBars)];
  const detail::ChordSpec preparation_spec{preparation_chord.root_pc, preparation_chord.minor,
                                           preparation_chord.seventh};
  const int chord_third = suspension_chord.minor ? 3 : 4;
  const std::array<int, 3> chord_pcs = {suspension_chord.root_pc,
                                        (suspension_chord.root_pc + chord_third) % 12,
                                        (suspension_chord.root_pc + 7) % 12};
  const detail::PcMask suspension_chord_pcs =
      rule_helpers::chordPcsAt(out.harmony, suspension_tick);
  // The V0 tone under the suspension is searched over a full octave, not just
  // the fifth around the figuration's own landing: the suspended dissonance
  // must be consonant with it, and the same chord tone taken an octave lower
  // is a normal cadential register choice that often clears a tritone the
  // near octave cannot. Ascending distance keeps the figuration's own tone
  // first, so a cadence that already works is left alone.
  //
  // The pattern's own three tones never form a true parallel with the
  // figuration: a close that admits no parallel-free suspension goes without
  // one. The closing cadence's last pass relaxes only the departure into the
  // next bar head, where it may spend a hidden perfect to keep its dissonance;
  // an interior cycle cadence is one of several identical closes and takes the
  // figure only when it is clean.
  const bool closing_cadence = sus_bar == static_cast<int>(req.bars) - 2;
  // Leading passes also refuse the anti-parallel, the firmer of the two
  // contrary-motion faults: first with the battuta, then -- at the close --
  // trading it for the battuta. The passes after them are the ones above.
  struct Pass {
    bool refuse_anti;
    bool refuse_battuta;
    int strict_pass;
  };
  static constexpr Pass kInteriorPasses[] = {{true, true, 0}, {false, true, 0}};
  static constexpr Pass kClosingPasses[] = {
      {true, true, 0}, {true, false, 0}, {false, true, 0}, {false, false, 1}};
  struct Attempt {
    int preparation_pitch;
    int landing_offset;
    Pass pass;
    bool clean_joint;
    bool require_leading_tone = false;
    WayOn way = WayOn::kOwnTones;
    bool clean_arrival = true;  // refuse a perfect-motion fault up to the resolution.
  };
  const auto hasSingleBeatTone = [&](Tick tick) {
    int overlapping = 0;
    bool covers_beat = false;
    for (const PassacagliaVariation& variation : tops) {
      for (const MaterialNote& note : variation.notes) {
        const Tick note_end = note.start_tick + note.duration;
        if (note.start_tick < tick + kTicksPerBeat && note_end > tick) {
          ++overlapping;
          covers_beat = note.start_tick == tick && note_end == tick + kTicksPerBeat;
        }
      }
    }
    return overlapping == 1 && covers_beat;
  };
  const bool canJointlyRevoice =
      closing_cadence && hasSingleBeatTone(preparation_tick) && hasSingleBeatTone(suspension_tick);
  std::vector<int> preparation_pitches{original_upper_prep};
  if (canJointlyRevoice) {
    const int preparation_third = preparation_chord.minor ? 3 : 4;
    const std::array<int, 4> preparation_pcs = {
        preparation_chord.root_pc, (preparation_chord.root_pc + preparation_third) % 12,
        (preparation_chord.root_pc + 7) % 12,
        detail::chordSeventhPc(
            detail::ChordSpec{preparation_chord.root_pc, preparation_chord.minor, true})};
    const int preparation_tones = preparation_chord.seventh ? 4 : 3;
    for (int displacement = 1; displacement <= 12; ++displacement) {
      for (int direction : {1, -1}) {
        const int candidate = original_upper_prep + direction * displacement;
        if (candidate < 60 || candidate > manual_ceiling)
          continue;
        const int pitch_class = ((candidate % 12) + 12) % 12;
        bool chord_tone = false;
        for (int tone = 0; tone < preparation_tones; ++tone)
          chord_tone |= pitch_class == preparation_pcs[static_cast<std::size_t>(tone)];
        if (chord_tone)
          preparation_pitches.push_back(candidate);
      }
    }
  }

  const Tick piece_end = static_cast<Tick>(req.bars) * kTicksPerBar34;
  const int original_final = [&]() {
    for (const PassacagliaVariation& variation : tops) {
      if (variation.end_tick == piece_end)
        return soundingMaterialPitch(variation.notes, piece_end - kTicksPerBar34);
    }
    return -1;
  }();
  const int trill_reach = ((original_upper_res % 12) + 12) % 12 == 2 ? 2 : 1;
  std::vector<Attempt> attempts;
  if (closing_cadence) {
    static constexpr int kLandingOffsets[] = {0, -12, 12};
    if (canJointlyRevoice) {
      for (const int preparation_pitch : preparation_pitches) {
        for (const int landing_offset : kLandingOffsets) {
          const int landing = original_upper_res + landing_offset;
          const int final_tone = original_final + landing_offset;
          const int trill_upper = landing + trill_reach;
          if (landing < 60 || landing > manual_ceiling || final_tone < 60 ||
              final_tone > manual_ceiling || trill_upper > manual_ceiling)
            continue;
          attempts.push_back({preparation_pitch, landing_offset, kClosingPasses[0], true});
        }
      }
    }
    // Preserve the former relaxed closing choices after every clean joint
    // voicing has been tried with the authored preparation and landing.
    for (std::size_t pass = 0; pass < sizeof(kClosingPasses) / sizeof(kClosingPasses[0]); ++pass)
      attempts.push_back({original_upper_prep, 0, kClosingPasses[pass], false});
  } else {
    for (const WayOn way : {WayOn::kOwnTones, WayOn::kWrittenStep, WayOn::kWrittenSkip,
                            WayOn::kRest, WayOn::kRestOverFault}) {
      for (const bool clean_arrival : {true, false}) {
        for (const Pass& pass : kInteriorPasses)
          attempts.push_back({original_upper_prep, 0, pass, false, false, way, clean_arrival});
      }
    }
  }
  // The closing dominant must sound its leading tone above the bass, so the
  // close first offers every attempt only a pattern that keeps one there, and
  // only then the same attempts without that demand -- within each strictness
  // level, so a pass that tolerates a true parallel still comes last.
  if (closing_cadence) {
    const std::size_t plain_count = attempts.size();
    for (std::size_t idx = 0; idx < plain_count; ++idx) {
      attempts.push_back(attempts[idx]);
      attempts[idx].require_leading_tone = true;
    }
    std::stable_sort(attempts.begin(), attempts.end(), [](const Attempt& lhs, const Attempt& rhs) {
      if (lhs.pass.strict_pass != rhs.pass.strict_pass)
        return lhs.pass.strict_pass < rhs.pass.strict_pass;
      return lhs.require_leading_tone && !rhs.require_leading_tone;
    });
  }
  // The one test the closing suspension passes: the resolution is a tone of
  // the declared chord it resolves under, neither dissonant tone nor
  // resolution spells an augmented or diminished interval (leading tone
  // against the minor third) with V0, and -- when asked -- a non-bass voice
  // sounds the leading tone over the closing dominant. An interior cycle
  // cadence resolves into the next statement of the ground rather than the
  // final tonic, and keeps the prepared 7-6 the minor grounds allow there.
  const detail::PcMask resolution_chord_pcs =
      rule_helpers::chordPcsAt(out.harmony, resolution_tick);
  const Tick dominant_end = suspension_tick + kTicksPerBar34;
  const auto closingSuspensionFits = [&](const SuspensionPattern& suspension, int upper_sus,
                                         const Attempt& attempt) {
    if (!closing_cadence)
      return true;
    const auto pc_of = [](int pitch) { return ((pitch % 12) + 12) % 12; };
    // C-tonic frame: the leading tone is the major seventh above the tonic.
    const auto leading = [&](int pitch) { return pc_of(pitch) == interval::kMajor7th; };
    const auto misspelled = [&](int lhs, int rhs) {
      return (leading(lhs) && pc_of(rhs) == interval::kMinor3rd) ||
             (leading(rhs) && pc_of(lhs) == interval::kMinor3rd);
    };
    if (resolution_chord_pcs != 0 &&
        (resolution_chord_pcs & (1u << pc_of(suspension.resolution_pitch))) == 0u)
      return false;
    if (misspelled(suspension.suspension_pitch, upper_sus))
      return false;
    bool heard = leading(suspension.suspension_pitch) || leading(suspension.resolution_pitch) ||
                 leading(upper_sus);
    for (const PassacagliaVariation& variation : tops) {
      for (const MaterialNote& note : variation.notes) {
        const Tick note_end = note.start_tick + note.duration;
        if (note_end <= resolution_tick || note.start_tick >= dominant_end)
          continue;
        const int shifted =
            static_cast<int>(note.pitch) + (attempt.clean_joint ? attempt.landing_offset : 0);
        if (note.start_tick < resolution_tick + kTicksPerBeat &&
            misspelled(suspension.resolution_pitch, shifted))
          return false;
        heard = heard || leading(shifted);
      }
    }
    return heard || !attempt.require_leading_tone;
  };

  const auto lowerPitchAt = [&](Tick tick) {
    int lower = groundPitchAt(tick);
    for (const TrioVoiceLine& line : out.material.trio_voices) {
      const int pitch = soundingMaterialPitch(line.notes, tick);
      lower = std::max(lower, pitch);
    }
    for (const CodaDecl& coda : out.material.coda_extensions) {
      const int pitch = soundingMaterialPitch(coda.notes, tick);
      lower = std::max(lower, pitch);
    }
    return lower;
  };

  if (search.bare_rest) {
    for (Attempt& attempt : attempts) {
      attempt.way = WayOn::kBareRest;
      attempt.clean_arrival = false;
    }
  }

  // The lines around the cadence, enough of them for every reading of the figure.
  CadenceLines around;
  const Tick around_from =
      preparation_tick - std::min<Tick>(preparation_tick, static_cast<Tick>(kTicksPerBar34));
  const Tick around_to = suspension_tick + 4 * static_cast<Tick>(kTicksPerBar34);
  for (const PassacagliaVariation& variation : tops)
    appendSounding(variation.notes, around_from, around_to, &around.top);
  for (const TrioVoiceLine& line : out.material.trio_voices)
    appendSounding(line.notes, around_from, around_to, &around.middle);
  appendSounding(out.material.passacaglia_ground, around_from, around_to, &around.ground);
  // Inside the piece a line that goes on stays within an octave of the tones it is cut at.
  SpliceBand line_band = {0, organ_range::kManualHigh};
  if (!closing_cadence && !search.bare_rest) {
    const int line_before = soundingMaterialPitch(around.middle, preparation_tick - 1);
    const int line_after =
        soundingMaterialPitch(around.middle, resolution_tick + 2 * kTicksPerBeat);
    if (line_before < 0 || line_after < 0)
      return std::nullopt;
    line_band = spliceBand(line_before, line_after);
  }

  for (const Attempt& attempt : attempts) {
    const int upper_prep = attempt.preparation_pitch;
    const int upper_res = original_upper_res + attempt.landing_offset;
    const bool refuse_anti = attempt.pass.refuse_anti;
    const bool refuse_battuta = attempt.pass.refuse_battuta;
    const int strict_pass = attempt.pass.strict_pass;
    const int candidate_prior_upper =
        attempt.clean_joint && prior_upper_onset == preparation_tick ? upper_prep : prior_upper;
    const int candidate_next_upper_head = attempt.clean_joint && next_upper_head >= 0
                                              ? next_upper_head + attempt.landing_offset
                                              : next_upper_head;
    Tick preceding_prep_onset = 0;
    const int preceding_prep_upper = upperOnsetBefore(preparation_tick, &preceding_prep_onset);
    const int preceding_prep_ground =
        preceding_prep_upper >= 0 ? groundPitchAt(preceding_prep_onset) : -1;
    for (int distance = 0; distance <= 12; ++distance) {
      for (int direction : {1, -1}) {
        if (distance == 0 && direction < 0)
          continue;
        const int upper_sus = original_upper_sus + direction * distance;
        const int pc = ((upper_sus % 12) + 12) % 12;
        // The close sits over the declared closing dominant, whose bass may be
        // its fifth; an interior cadence reads the cycle plan's own bar chord.
        const bool chord_tone =
            closing_cadence ? (suspension_chord_pcs & detail::pcBit(pc)) != 0
                            : (pc == chord_pcs[0] || pc == chord_pcs[1] || pc == chord_pcs[2]);
        if (upper_sus < 60 || upper_sus > manual_ceiling || !chord_tone)
          continue;
        if (attempt.clean_joint && preceding_prep_upper >= 0 && preceding_prep_ground >= 0 &&
            (formsPerfectParallel(preceding_prep_upper, upper_prep, preceding_prep_ground,
                                  bass_prep) ||
             formsAntiParallelPerfect(preceding_prep_upper, upper_prep, preceding_prep_ground,
                                      bass_prep) ||
             formsBattuta(preceding_prep_upper, upper_prep, preceding_prep_ground, bass_prep)))
          continue;
        if (previous_upper_head >= 0 && previous_ground >= 0 &&
            formsPerfectParallel(previous_upper_head, upper_sus, previous_ground, bass_sus))
          continue;
        if (candidate_prior_upper >= 0 && prior_upper_ground >= 0 &&
            formsPerfectParallel(candidate_prior_upper, upper_sus, prior_upper_ground, bass_sus))
          continue;
        // The hidden perfect is refused on the first pass only. An interior
        // cycle never reaches the second pass and so always honours it; the
        // close may spend a hidden perfect to keep its dissonance, but never a
        // true parallel.
        if (candidate_next_upper_head >= 0 && next_ground >= 0 &&
            (strict_pass == 0
                 ? formsPerfectParallel(upper_sus, candidate_next_upper_head, bass_sus, next_ground)
                 : isStrictParallelPerfect(upper_sus, candidate_next_upper_head, bass_sus,
                                           next_ground)))
          continue;
        // The same three motions can arrive on a unison the contrary way as
        // readily as they can approach a perfect interval in similar motion,
        // and against a bass that cannot move there is no second chance to
        // avoid it. Held to the first pass for the reason the departure check
        // is: it is the cheapest class the reference corpus prices, and a
        // closing cadence with no accented dissonance is worth less than one
        // that arrives carrying a battuta.
        const auto contraryFault = [refuse_anti, refuse_battuta](int upper_from, int upper_to,
                                                                 int bass_from, int bass_to) {
          return upper_from >= 0 && bass_from >= 0 &&
                 ((refuse_battuta && formsBattuta(upper_from, upper_to, bass_from, bass_to)) ||
                  (refuse_anti &&
                   formsAntiParallelPerfect(upper_from, upper_to, bass_from, bass_to)));
        };
        if (contraryFault(previous_upper_head, upper_sus, previous_ground, bass_sus) ||
            contraryFault(candidate_prior_upper, upper_sus, prior_upper_ground, bass_sus) ||
            (candidate_next_upper_head >= 0 && next_ground >= 0 &&
             contraryFault(upper_sus, candidate_next_upper_head, bass_sus, next_ground)))
          continue;
        bool creates_augmented_second = false;
        if (req.mode == detail::Mode::Minor) {
          const auto formsAugmentedSecond = [&](int a, int b) {
            return detail::isAugmentedSecondClass(a, b, 0, req.mode);
          };
          if (attempt.clean_joint && preceding_prep_upper >= 0 &&
              formsAugmentedSecond(preceding_prep_upper, upper_prep))
            creates_augmented_second = true;
          for (const auto& variation : tops) {
            for (std::size_t i = 0; i < variation.notes.size(); ++i) {
              const MaterialNote& note = variation.notes[i];
              if (note.start_tick > suspension_tick ||
                  suspension_tick >= note.start_tick + note.duration)
                continue;
              int melody_previous = i > 0 ? variation.notes[i - 1].pitch : -1;
              int melody_next = i + 1 < variation.notes.size() ? variation.notes[i + 1].pitch : -1;
              if (attempt.clean_joint && i > 0 &&
                  variation.notes[i - 1].start_tick == preparation_tick)
                melody_previous = upper_prep;
              if (attempt.clean_joint && melody_next >= 0 &&
                  variation.notes[i + 1].start_tick >= resolution_tick)
                melody_next += attempt.landing_offset;
              creates_augmented_second |=
                  (melody_previous >= 0 && formsAugmentedSecond(melody_previous, upper_sus)) ||
                  (melody_next >= 0 && formsAugmentedSecond(upper_sus, melody_next));
            }
          }
        }
        if (creates_augmented_second)
          continue;
        const int next_upper_onset = upperOnsetAfter(resolution_tick, nullptr);
        const int shifted_next_upper =
            next_upper_onset < 0 ? -1 : next_upper_onset + attempt.landing_offset;
        const int trill_upper = upper_res + trill_reach;
        const int final_upper = original_final + attempt.landing_offset;
        int candidate_window_min = upper_window_min;
        if (attempt.clean_joint) {
          std::vector<Tick> sample_ticks{preparation_tick, suspension_tick, resolution_tick};
          for (const PassacagliaVariation& variation : tops) {
            for (const MaterialNote& note : variation.notes) {
              if (preparation_tick <= note.start_tick &&
                  note.start_tick < resolution_tick + kTicksPerBeat)
                sample_ticks.push_back(note.start_tick);
            }
          }
          candidate_window_min = organ_range::kManualHigh;
          for (const Tick sample : sample_ticks) {
            int pitch = upperPitchAt(sample);
            if (sample == preparation_tick)
              pitch = upper_prep;
            else if (sample == suspension_tick)
              pitch = upper_sus;
            else if (sample >= resolution_tick && pitch >= 0)
              pitch += attempt.landing_offset;
            if (pitch >= 0)
              candidate_window_min = std::min(candidate_window_min, pitch);
          }
        }
        if (attempt.clean_joint &&
            ((preceding_prep_upper >= 0 && std::abs(upper_prep - preceding_prep_upper) > 7) ||
             std::abs(upper_sus - upper_prep) > 7 || std::abs(upper_res - upper_sus) > 7 ||
             (shifted_next_upper >= 0 && std::abs(shifted_next_upper - upper_res) > 7) ||
             std::abs(trill_upper - upper_sus) > 7 ||
             upper_prep <= lowerPitchAt(preparation_tick) ||
             upper_sus <= lowerPitchAt(suspension_tick) ||
             upper_res <= lowerPitchAt(resolution_tick) ||
             trill_upper <= lowerPitchAt(resolution_tick) ||
             final_upper <= lowerPitchAt(piece_end - kTicksPerBar34)))
          continue;
        CadenceDesign voicing;
        voicing.pattern.preparation_tick = preparation_tick;
        voicing.pattern.suspension_tick = suspension_tick;
        voicing.pattern.resolution_tick = resolution_tick;
        voicing.accented_pitch = upper_sus;
        voicing.preparation_pitch = upper_prep;
        voicing.landing_offset = attempt.landing_offset;
        voicing.joint = attempt.clean_joint;
        voicing.landing = search.landing;
        CadenceLines lines = around;
        lines.top = voicedTop(around.top, voicing);
        if (closing_cadence && !search.bare_rest) {
          const TopFault fault = topFaultAt(lines, suspension_tick);
          if (fault != TopFault::kNone && fault != search.kept_fault)
            continue;
          const WideLeaps leaps = wideLeapsAt(lines.top, suspension_tick);
          if ((leaps.into && !search.kept_leaps.into) ||
              (leaps.out_of && !search.kept_leaps.out_of))
            continue;
        }
        if (search.landing.shift != 0 && !landsCleanly(out.harmony, lines, search.landing))
          continue;
        const int ceiling = std::min(
            std::min({upper_prep, upper_sus, upper_res, candidate_window_min}) - 1, line_band.high);
        const int floor = std::max({bass_prep + 1, bass_sus + 1, bass_res + 1, line_band.low});
        const auto design_below = [&](SuspensionType type, int highest,
                                      SuspensionPattern* pattern) {
          return designUpperSuspension(
              type, preparation_tick, suspension_tick, resolution_tick,
              /*voice=*/1, static_cast<std::uint8_t>(bass_prep),
              static_cast<std::uint8_t>(bass_sus), static_cast<std::uint8_t>(bass_res),
              static_cast<std::uint8_t>(upper_prep), static_cast<std::uint8_t>(upper_sus),
              static_cast<std::uint8_t>(upper_res), floor, highest, req.mode, pattern,
              &suspension_spec, &preparation_spec,
              /*allow_prepared_seventh=*/closing_cadence);
        };
        // Every register of a type is offered, the highest first; a suspended tone that could
        // fall by a semitone or a tone falls by the semitone only.
        SuspensionType type = SuspensionType::Sus4_3;
        int highest = ceiling;
        const auto next_design = [&](SuspensionPattern* pattern) {
          while (!design_below(type, highest, pattern)) {
            if (type == SuspensionType::Sus9_8)
              return false;
            type = type == SuspensionType::Sus4_3 ? SuspensionType::Sus7_6 : SuspensionType::Sus9_8;
            highest = ceiling;
          }
          highest = search.bare_rest ? floor - 1 : static_cast<int>(pattern->suspension_pitch) - 1;
          return true;
        };
        SuspensionPattern suspension;
        while (next_design(&suspension)) {
          // A preparation dissonant over its bass is the seventh of ii; it is
          // admitted only where the plan's chord there can declare it.
          const ChordEvent* preparation_event = nullptr;
          for (const ChordEvent& event : out.harmony.chords) {
            if (event.start_tick <= preparation_tick)
              preparation_event = &event;
          }
          const bool prepared_seventh = !rule_helpers::isConsonantAboveBass(
              suspension.preparation_pitch, static_cast<std::uint8_t>(bass_prep));
          if (prepared_seventh && (preparation_event == nullptr ||
                                   preparation_event->root_pc != preparation_spec.root_pc ||
                                   preparation_event->quality == ChordQuality::Augmented ||
                                   preparation_event->quality == ChordQuality::Major7 ||
                                   preparation_event->quality == ChordQuality::Diminished7))
            continue;
          // The suspension's own three tones are a voice, and nothing has judged
          // them: the test above only asks whether relocating V0 to `upper_sus`
          // parallels the ground. Read each of the pattern's motions -- the
          // counter-line's approach into the preparation, the preparation into
          // the dissonance, the dissonance into its resolution -- against the V0
          // tone sounding opposite it, and reject a pattern that ships a true
          // parallel.
          const auto strictAgainst = [](int line_prev, int cand, int other_prev, int other_curr) {
            return line_prev >= 0 && cand >= 0 && other_prev >= 0 && other_curr >= 0 &&
                   isStrictParallelPerfect(line_prev, cand, other_prev, other_curr);
          };
          // The rewrite replaces only the V0 note that CONTAINS the suspension;
          // a figuration running faster than the pattern keeps its own onsets
          // after it, and one of those -- not `upper_sus` -- is then what the
          // resolution answers.
          Tick res_onset = 0;
          const int res_onset_pitch = upperOnsetBefore(resolution_tick, &res_onset);
          const int upper_res_prev = res_onset > suspension_tick ? res_onset_pitch : upper_sus;
          if (strictAgainst(counterOnsetBefore(preparation_tick), suspension.preparation_pitch,
                            upperOnsetBefore(preparation_tick, nullptr), upper_prep) ||
              strictAgainst(suspension.preparation_pitch, suspension.suspension_pitch,
                            candidate_prior_upper, upper_sus) ||
              strictAgainst(suspension.suspension_pitch, suspension.resolution_pitch,
                            upper_res_prev, upper_res)) {
            continue;
          }
          if (attempt.clean_joint &&
              (upper_prep <= suspension.preparation_pitch ||
               upper_sus <= suspension.suspension_pitch ||
               upper_res <= suspension.resolution_pitch || upper_prep <= bass_prep ||
               upper_sus <= bass_sus || upper_res <= bass_res || trill_upper <= bass_res ||
               final_upper <= groundPitchAt(piece_end - kTicksPerBar34)))
            continue;
          if (!closingSuspensionFits(suspension, upper_sus, attempt))
            continue;
          if (attempt.clean_arrival && !arrivesCleanly(lines.texture(), 1, suspension))
            continue;
          CadenceLines led = lines;
          if (!leadOn(out.harmony, attempt.way, suspension_spec, led, &suspension))
            continue;
          CadenceDesign design = voicing;
          design.pattern = suspension;
          if (attempt.way == WayOn::kWrittenStep || attempt.way == WayOn::kWrittenSkip)
            design.written_pitch = soundingMaterialPitch(led.middle, suspension.release_tick);
          if (prepared_seventh)
            design.seventh_event =
                static_cast<std::ptrdiff_t>(preparation_event - out.harmony.chords.data());
          if (closing_cadence && !answerLeadingToneAtTheEnd(lines, piece_end - kTicksPerBar34,
                                                            manual_ceiling, &design))
            continue;
          return design;
        }
      }
    }
  }
  return std::nullopt;
}

/// @brief Write a cadence design into the score.
/// @return False, with nothing written, where no span of the middle line holds the figure.
bool installCadence(const CadenceDesign& design, HarnessFixture* out) {
  if (!installSuspensionCarrier(out->material, out->voice_plan, design.pattern))
    return false;
  if (design.seventh_event >= 0) {
    ChordQuality& quality =
        out->harmony.chords[static_cast<std::size_t>(design.seventh_event)].quality;
    switch (quality) {
      case ChordQuality::Major:
        quality = ChordQuality::Dominant7;
        break;
      case ChordQuality::Minor:
        quality = ChordQuality::Minor7;
        break;
      case ChordQuality::Diminished:
        quality = ChordQuality::HalfDiminished7;
        break;
      default:
        break;
    }
  }
  for (PassacagliaVariation& variation : out->material.passacaglia_variations)
    variation.notes = voicedTop(relanded(std::move(variation.notes), design.landing), design);
  if (design.written_pitch >= 0) {
    for (TrioVoiceLine& line : out->material.trio_voices)
      line.notes = withWrittenBeat(line.notes, design.pattern.release_tick, design.written_pitch);
  }
  if (design.final_top >= 0) {
    for (PassacagliaVariation& variation : out->material.passacaglia_variations)
      repitchAt(&variation.notes, design.pattern.resume_tick, design.final_top);
  }
  if (design.final_middle >= 0) {
    for (TrioVoiceLine& line : out->material.trio_voices)
      repitchAt(&line.notes, design.pattern.resume_tick, design.final_middle);
  }
  return true;
}

/// Lowest tone of the closing top.
constexpr int kClosingTopFloor = 60;

/// @brief Search a cadence whose line rests after its resolution.
std::optional<CadenceDesign> designRestingCadence(const HarnessFixture& out,
                                                  const ResolvedRequest& req,
                                                  const std::vector<CycleBar>& plan,
                                                  int manual_ceiling, int sus_bar) {
  CadenceSearch resting;
  resting.bare_rest = true;
  return designCadence(out, req, plan, manual_ceiling, sus_bar, resting);
}

/// @brief Search the closing cadence: the authored top first, then, where it lands on the
///        leading tone, the supertonic above it and below it.
///
/// The top's tone over the suspension leaves nothing unanswered that the resting close answers,
/// and leaps no wider. Where every way on fails, the resting close is the answer.
std::optional<CadenceDesign> designClose(const HarnessFixture& out, const ResolvedRequest& req,
                                         const std::vector<CycleBar>& plan, int manual_ceiling) {
  const int sus_bar = static_cast<int>(req.bars) - 2;
  const Tick suspension_tick = static_cast<Tick>(sus_bar) * kTicksPerBar34;
  std::vector<Landing> landings = {{}};
  const Tick landing_tick = suspension_tick + kTicksPerBeat;
  const Tick final_tick = suspension_tick + kTicksPerBar34;
  CadenceLines authored;
  for (const PassacagliaVariation& variation : out.material.passacaglia_variations)
    appendSounding(variation.notes, suspension_tick - kTicksPerBeat, final_tick + kTicksPerBar34,
                   &authored.top);
  appendSounding(out.material.passacaglia_ground, suspension_tick, final_tick, &authored.ground);
  const int landed = soundingMaterialPitch(authored.top, landing_tick);
  const int final_tone = soundingMaterialPitch(authored.top, final_tick);
  if (landed >= 0 && landed % 12 == interval::kMajor7th) {
    // Room for the trill's upper tone above the raised landing.
    if (landed + interval::kPerfect4th <= manual_ceiling)
      landings.push_back({landing_tick, final_tick, interval::kMinor3rd, 0});
    if (landed - interval::kMajor6th >= kClosingTopFloor &&
        final_tone - interval::kOctave >= kClosingTopFloor)
      landings.push_back({landing_tick, final_tick, -interval::kMajor6th, -interval::kOctave});
  }
  const std::optional<CadenceDesign> resting =
      designRestingCadence(out, req, plan, manual_ceiling, sus_bar);
  if (resting)
    authored.top = voicedTop(authored.top, *resting);
  const TopFault resting_fault = topFaultAt(authored, suspension_tick);
  const WideLeaps resting_leaps = wideLeapsAt(authored.top, suspension_tick);
  // A seventh or a fourth the resting close leaves too is taken only after every clean top. Its
  // leading tone is not put off: the clean tops there leave one unanswered in the middle line.
  std::vector<TopFault> kept_faults = {resting_fault};
  if (resting_fault != TopFault::kLeadingTone && resting_fault != TopFault::kNone)
    kept_faults.insert(kept_faults.begin(), TopFault::kNone);
  for (const TopFault kept_fault : kept_faults) {
    for (const Landing& landing : landings) {
      CadenceSearch search;
      search.landing = landing;
      search.kept_fault = kept_fault;
      search.kept_leaps = resting_leaps;
      if (std::optional<CadenceDesign> design =
              designCadence(out, req, plan, manual_ceiling, sus_bar, search))
        return design;
    }
  }
  return resting;
}

/// @brief The harmony in the metre the form-director stamps only later.
HarmonicPlan planInThreeFour(HarmonicPlan plan) {
  plan.ts_numerator = 3;
  plan.ts_denominator = 4;
  return plan;
}

/// @brief The three lines of the passacaglia, pointing into `material`.
std::vector<TextureVoice> passacagliaTexture(Material& material) {
  std::vector<TextureVoice> texture(3);
  texture[0].voice = 0;
  for (PassacagliaVariation& variation : material.passacaglia_variations)
    texture[0].parts.push_back(&variation.notes);
  texture[1].voice = 1;
  for (TrioVoiceLine& counter : material.trio_voices)
    texture[1].parts.push_back(&counter.notes);
  texture[2].voice = 2;
  texture[2].parts.push_back(&material.passacaglia_ground);
  return texture;
}

/// @brief The lines around [from_tick, to_tick) as they ship: an installed cadence sounds in place
///        of the middle tones it covers.
UpperBarLines linesAsTheySound(const Material& material, Tick from_tick, Tick to_tick) {
  UpperBarLines lines;
  for (const PassacagliaVariation& variation : material.passacaglia_variations)
    appendSounding(variation.notes, from_tick, to_tick, &lines.top);
  for (const TrioVoiceLine& counter : material.trio_voices)
    appendSounding(counter.notes, from_tick, to_tick, &lines.middle);
  for (const SuspensionPattern& figure : material.suspension_patterns) {
    std::vector<MaterialNote>& middle = lines.middle;
    middle.erase(std::remove_if(middle.begin(), middle.end(),
                                [&](const MaterialNote& note) {
                                  return note.start_tick >= figure.preparation_tick &&
                                         note.start_tick < figure.resume_tick;
                                }),
                 middle.end());
    for (MaterialNote& note : middle) {
      if (note.start_tick < figure.preparation_tick)
        note.duration = std::min(note.duration, figure.preparation_tick - note.start_tick);
    }
  }
  appendSounding(carriedTones(material.suspension_patterns), from_tick, to_tick, &lines.middle);
  std::sort(lines.middle.begin(), lines.middle.end(),
            [](const MaterialNote& lhs, const MaterialNote& rhs) {
              return lhs.start_tick < rhs.start_tick;
            });
  appendSounding(material.passacaglia_ground, from_tick, to_tick, &lines.ground);
  return lines;
}

/// @brief Whether the middle line can hold a ninth over the bar at `bar_tick`.
bool middleHoldsNinth(HarnessFixture& out, Tick bar_tick) {
  DelayedResolutionSite site;
  return admitDelayedResolution(out.voice_plan, planInThreeFour(out.harmony),
                                passacagliaTexture(out.material), 1, bar_tick, &site) &&
         site.pattern.type == SuspensionType::Sus9_8;
}

/**
 * @brief Take the top's leading tone to the tonic where the ground closes from its dominant.
 *
 * The place is where the ground moves on, never where the compass ends: the last bar of a
 * statement, reached from the dominant, after a leading tone. One that steps down is left, and so
 * is a leap no wider than a tritone over a ninth the middle can hold. The cadences are installed
 * and no tone is held over a bar head yet.
 *
 * @param out The fixture; the three quarters of a bar are repitched in the upper voices.
 * @param req The resolved request (bars, mode).
 * @param manual_ceiling The highest tone the key lets the manual sound.
 */
void answerLeadingTonesOverTheBar(HarnessFixture& out, const ResolvedRequest& req,
                                  int manual_ceiling) {
  constexpr Tick kBar = static_cast<Tick>(kTicksPerBar34);
  constexpr Tick kStatementBefore = (kPassacagliaCycleBars - 1) * kBar;
  for (int bar = kPassacagliaCycleBars - 1; bar + 1 < static_cast<int>(req.bars);
       bar += kPassacagliaCycleBars) {
    const Tick bar_tick = static_cast<Tick>(bar) * kBar;
    const UpperBarLines lines =
        linesAsTheySound(out.material, bar_tick - kStatementBefore, bar_tick + 2 * kBar);
    const auto opening =
        std::find_if(lines.top.begin(), lines.top.end(),
                     [&](const MaterialNote& note) { return note.start_tick == bar_tick; });
    if (opening == lines.top.begin() || opening == lines.top.end())
      continue;
    const MaterialNote& leading = *std::prev(opening);
    if (leading.pitch % 12 != interval::kMajor7th ||
        soundingMaterialPitch(lines.ground, bar_tick - 1) % 12 != interval::kPerfect5th)
      continue;
    const int move = static_cast<int>(opening->pitch) - static_cast<int>(leading.pitch);
    if (move == interval::kMinor2nd || move == -interval::kMajor2nd)
      continue;
    if (move > -interval::kPerfect5th && middleHoldsNinth(out, bar_tick))
      continue;

    TonicArrivalLimits limits;
    limits.mode = req.mode;
    limits.floor = kPassV1BandLo;
    limits.ceiling = manual_ceiling;
    const std::optional<TonicArrival> arrival = chooseTonicArrival(lines, bar_tick, limits);
    if (!arrival)
      continue;
    for (std::size_t beat = 0; beat < arrival->top.size(); ++beat) {
      const Tick tick = bar_tick + static_cast<Tick>(beat) * kTicksPerBeat;
      for (PassacagliaVariation& variation : out.material.passacaglia_variations)
        repitchAt(&variation.notes, tick, arrival->top[beat]);
      for (TrioVoiceLine& counter : out.material.trio_voices)
        repitchAt(&counter.notes, tick, arrival->middle[beat]);
    }
    out.tonic_arrival_ticks.push_back(bar_tick);
  }
}

/**
 * @brief Hold descending steps of the upper voices over their bar heads and
 *        declare each as a suspension.
 *
 * Runs on the finished texture: every repair that may move an upper tone has
 * already run, so a declared tone is never moved afterwards. The establishing
 * cycle, the closing bar and every installed carrier's span are left alone, the
 * ground is only read, and no span changes its intent.
 *
 * @param out The fixture; two notes move per taken site and one pattern is added.
 * @param req The resolved request (bars, seed).
 */
void declareDelayedResolutions(HarnessFixture& out, const ResolvedRequest& req) {
  // The accent rule reads the metre.
  const HarmonicPlan plan = planInThreeFour(out.harmony);
  const std::vector<TextureVoice> texture = passacagliaTexture(out.material);
  const std::size_t upper_voices = texture.size() - 1;

  // The closing tonic arrives on its bar head, so the last bar offers no site.
  for (int bar = kPassacagliaCycleBars; bar + 1 < static_cast<int>(req.bars); ++bar) {
    const Tick suspension_tick = static_cast<Tick>(bar) * kTicksPerBar34;
    std::vector<DelayedResolutionSite> members;
    for (std::size_t held = 0; held < upper_voices; ++held) {
      DelayedResolutionSite site;
      if (admitDelayedResolution(out.voice_plan, plan, texture, held, suspension_tick, &site))
        members.push_back(site);
    }
    if (members.empty())
      continue;
    // One member per bar: the seed draws the offset, the cycle bar rotates it.
    const auto count = static_cast<std::uint32_t>(members.size());
    const std::uint32_t taken =
        (rng::seedChoice(req.seed, rng::SeedDecision::kPassacagliaDelayedResolution, count) +
         static_cast<std::uint32_t>(bar % kPassacagliaCycleBars)) %
        count;
    holdOverStrongBeat(members[taken]);
    out.material.suspension_patterns.push_back(members[taken].pattern);
  }
}

}  // namespace

// ---------------------------------------------------------------------------
// Chaconne: 3/4, 4-bar ground period (BWV1004 arch model).
//
// Ground (one dotted-half per bar): one of the seed-selected design variants
// in kChaconneGroundsMinor / kChaconneGroundsMajor. Variant 0 is the historical
// descending tetrachord (minor C3 Bb2 Ab2 G2 / major C3 B2 A2 G2); the other
// variants are a root-leap line and an ascending tetrachord. The variant is
// fixed for the whole piece, so the ground stays immutable within a piece.
//
// Harmony per cycle (one chord per bar): the chord root tracks the ground
// pitch class bar by bar. The variation start tones trace the bar's bass an
// octave up (C4-region), so each bar's wave opens on a chord-consonant tone.
// ---------------------------------------------------------------------------
HarnessFixture buildChaconneForm(const ResolvedRequest& req) {
  const bool minor = req.mode == detail::Mode::Minor;

  // Ground pitches (cycle-relative, one per bar): a seed-selected design
  // variant. Variant 0 is the historical descending-fourth C->G table.
  const std::size_t variant = detail::groundVariantIndex(req.seed);
  const auto& table =
      minor ? detail::kChaconneGroundsMinor[variant] : detail::kChaconneGroundsMajor[variant];
  const std::vector<std::uint8_t> ground_pitch(table.begin(), table.end());

  // Per-bar harmony + variation start tone for one 4-bar cycle.
  // CycleBar fields: {chord root pc, minor?, low tone (C4 region), ground pc}.
  // The ground pc is the ground note's pitch class for that bar; the chord root
  // tracks it, so every chord-tone anchor is consonant with the held ground.
  // Variant 0 keeps its historical literal plan (the major plan reads the bass
  // B as a V6 chord, which the generic root-tracking mapping does not produce);
  // the other variants derive the plan from the ground table.
  std::vector<CycleBar> plan;
  if (variant == 0 && minor) {
    // Minor: i (C) - VII (Bb) - VI (Ab) - V (G).
    plan = {
        {0, true, 60, 0},     // i  : ground C, start C4.
        {10, false, 58, 10},  // VII: ground Bb, start Bb3.
        {8, false, 56, 8},    // VI : ground Ab, start Ab3.
        {7, false, 55, 7},    // V  : ground G,  start G3.
    };
  } else if (variant == 0) {
    // Major: I (C) - V (G) - vi (A) - V (G).
    plan = {
        {0, false, 60, 0},   // I : ground C, start C4.
        {7, false, 55, 11},  // V6: ground B (chord G), start G3.
        {9, true, 57, 9},    // vi: ground A, start A3.
        {7, false, 55, 7},   // V : ground G, start G3.
    };
  } else {
    plan = planFromGround(table.data(), table.size(), minor);
  }
  markCycleDominantSevenths(plan, req.mode, /*triad_only_bars=*/{});

  return buildGroundVariationForm(req, kChaconneCycleBars, ground_pitch, plan);
}

// ---------------------------------------------------------------------------
// Passacaglia: 3/4, 8-bar ground period (BWV582 model).
//
// Ground (one dotted-half per bar): one of the seed-selected design variants
// in kPassacagliaGroundsMinor / kPassacagliaGroundsMajor. Variant 0 is the
// historical one-octave descent (minor = kGroundMinorDescent, the BWV582-style
// lament line; major = the diatonic C-major equivalent); the other variants are
// a leaping root-progression line and a lament with an upper-neighbour turn.
// The variant is fixed for the whole piece, so the ground stays immutable
// within a piece.
//
// Harmony per cycle (one chord per bar): the chord root tracks the ground pitch
// class per bar (the simplest valid mapping consistent with the bass), with the
// quality the diatonic triad quality on that scale degree.
// ---------------------------------------------------------------------------
HarnessFixture buildPassacagliaForm(const ResolvedRequest& req) {
  const bool minor = req.mode == detail::Mode::Minor;

  // Ground pitches (cycle-relative, one per bar): a seed-selected design
  // variant. Variant 0 is the historical descending lament line (minor variant
  // 0 mirrors kGroundMinorDescent).
  const std::size_t variant = detail::groundVariantIndex(req.seed);
  const auto& table =
      minor ? detail::kPassacagliaGroundsMinor[variant] : detail::kPassacagliaGroundsMajor[variant];
  const std::vector<std::uint8_t> ground_pitch(table.begin(), table.end());

  // Per-bar harmony + variation start tone for one 8-bar cycle, derived from
  // the ground table. The chord root equals the ground pitch class every bar
  // (quality = the diatonic triad quality on that degree: in minor the V is the
  // harmonic-minor major dominant and a bass B in major is treated as a major
  // root to stay consonant), so every chord-tone anchor is consonant with the
  // held ground; the variation start tone is the ground pitch lifted by octaves
  // into the C4-C5 region. For variant 0 this reproduces the historical plan
  // bar for bar.
  std::vector<CycleBar> plan = planFromGround(table.data(), table.size(), minor);
  // Every cycle closes with the cadential suspension installed below, always on
  // the same cycle-relative bar, and that is also the only bar of these grounds
  // whose root falls a fifth. The suspension has the prior claim on it.
  markCycleDominantSevenths(plan, req.mode,
                            /*triad_only_bars=*/{kPassacagliaCycleBars - 2});

  HarnessFixture out = buildPassacagliaThreeVoice(req, kPassacagliaCycleBars, ground_pitch, plan);
  const int manual_ceiling = std::min(static_cast<int>(organ_range::kManualHigh),
                                      upperVoiceCeiling(FormType::Passacaglia, req, ground_pitch));

  // Cadential 4-3 in the middle counter-line, prepared for one beat and resolved
  // after one; leadOn carries the line on. The immutable ground supplies the bass at
  // all three positions; the actual final variation bounds the upper register
  // so the inserted carrier cannot cross either neighbour.
  //
  // The ground restates the same bars throughout, so every cycle closes on the
  // cadence the last one closes on and each of those is a place this figure
  // belongs. A form built on repetition that states its one accented dissonance
  // only in the closing bar has no friction against the ground anywhere else,
  // and that friction is what a passacaglia is for. The chord is the same at
  // every one of these bars because the lookup is already cycle-relative.
  //
  // The closing cadence is offered the figure first. Installing a carrier splits
  // the span it sits in, and the last cadence is the one that must not lose its
  // dissonance to a split made earlier in the piece, so trying it first leaves
  // the shipped closing gesture unchanged whatever the earlier cycles take.
  std::vector<int> suspension_bars;
  suspension_bars.push_back(static_cast<int>(req.bars) - 2);
  for (int cycle_bar = kPassacagliaCycleBars - 2; cycle_bar < static_cast<int>(req.bars) - 2;
       cycle_bar += kPassacagliaCycleBars) {
    suspension_bars.push_back(cycle_bar);
  }

  for (const int sus_bar : suspension_bars) {
    const bool closing = sus_bar == static_cast<int>(req.bars) - 2;
    std::optional<CadenceDesign> design =
        closing ? designClose(out, req, plan, manual_ceiling)
                : designCadence(out, req, plan, manual_ceiling, sus_bar);
    // Where every way on brings a fault of its own the line rests instead.
    if (!design && !closing)
      design = designRestingCadence(out, req, plan, manual_ceiling, sus_bar);
    if (design)
      installCadence(*design, &out);
  }

  answerLeadingTonesOverTheBar(out, req, manual_ceiling);
  declareDelayedResolutions(out, req);
  return out;
}

}  // namespace bach::composer
