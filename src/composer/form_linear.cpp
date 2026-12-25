#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <vector>

#include "composer/cadenced_progression.h"
#include "composer/character_profile.h"
#include "composer/figuration.h"
#include "composer/form_builders.h"
#include "composer/motif_ops.h"
#include "composer/ornament_pass.h"
#include "composer/rule_helpers.h"
#include "composer/texture_helpers.h"
#include "core/basic_types.h"
#include "core/pitch_utils.h"
#include "core/seed_decision.h"

namespace bach::composer {

using detail::ChordSpec;
using detail::Mode;
using rng::seedChoice;
using rng::SeedDecision;

namespace {

constexpr std::size_t kBarSixteenths = 16;
constexpr std::size_t kCellSixteenths = 4;

/// @brief Lowest and highest pitch of one per-beat cell: the implied bass and top.
struct CellRange {
  int low = 0;
  int high = 0;
};

/// @brief Whether the implied bass or top leaps by a forbidden interval from one
///        cell to the next, or the two move in parallel perfects.
bool cellStreamsBreak(const CellRange& from, const CellRange& to, const HarmonicPlan& plan,
                      Tick from_tick, Tick to_tick) {
  return rule_helpers::isForbiddenMelodicLeap(static_cast<std::uint8_t>(from.low),
                                              static_cast<std::uint8_t>(to.low), plan, from_tick,
                                              to_tick) ||
         rule_helpers::isForbiddenMelodicLeap(static_cast<std::uint8_t>(from.high),
                                              static_cast<std::uint8_t>(to.high), plan, from_tick,
                                              to_tick) ||
         isParallelPerfectMotion(from.high, to.high, from.low, to.low);
}

CellRange cellRange(const std::vector<MaterialNote>& line, std::size_t cell) {
  const auto first = line.begin() + static_cast<std::ptrdiff_t>(cell * kCellSixteenths);
  const auto [low, high] = std::minmax_element(
      first, first + static_cast<std::ptrdiff_t>(kCellSixteenths),
      [](const MaterialNote& lhs, const MaterialNote& rhs) { return lhs.pitch < rhs.pitch; });
  return {static_cast<int>(low->pitch), static_cast<int>(high->pitch)};
}

enum class BarTexture : std::uint8_t { kReturningTone, kBrokenChord, kOther };

/// @brief Read a sixteenth bar as a returning tone under a moving one, a broken
///        chord, or neither (a run, or a mixture).
BarTexture barTexture(const std::vector<MaterialNote>& bar) {
  std::array<int, 128> uses{};
  for (const MaterialNote& note : bar)
    ++uses[note.pitch];
  std::array<bool, kBarSixteenths> returning{};
  int steps = 0;
  int skips = 0;
  for (std::size_t slot = 0; slot + 1 < kBarSixteenths; ++slot) {
    const int move = std::abs(static_cast<int>(bar[slot + 1].pitch) - bar[slot].pitch);
    steps += move == 1 || move == 2 ? 1 : 0;
    skips += move > 2 ? 1 : 0;
    // A tone holding three tenths of the bar, left for one note and taken again.
    if (slot + 2 < kBarSixteenths && move != 0 && bar[slot].pitch == bar[slot + 2].pitch &&
        uses[bar[slot].pitch] >= 5)
      returning[slot] = returning[slot + 1] = returning[slot + 2] = true;
  }
  constexpr int kMoves = static_cast<int>(kBarSixteenths) - 1;
  if (std::count(returning.begin(), returning.end(), true) * 100 >= 45 * (kMoves + 1))
    return BarTexture::kReturningTone;
  if (steps * 100 < 60 * kMoves && skips * 100 >= 55 * kMoves)
    return BarTexture::kBrokenChord;
  return BarTexture::kOther;
}

enum class RegisterSpread : std::uint8_t { kLowest, kHighest, kLowPair };

/// @brief Move one part of every cell of a bar down an octave.
std::vector<MaterialNote> spreadBar(const std::vector<MaterialNote>& bar, RegisterSpread spread) {
  std::vector<MaterialNote> out = bar;
  for (std::size_t cell = 0; cell * kCellSixteenths < bar.size(); ++cell) {
    const std::size_t first = cell * kCellSixteenths;
    if (spread == RegisterSpread::kLowPair) {
      std::size_t pair = first;
      for (std::size_t slot = first; slot + 1 < first + kCellSixteenths; ++slot) {
        if (bar[slot].pitch + bar[slot + 1].pitch < bar[pair].pitch + bar[pair + 1].pitch)
          pair = slot;
      }
      out = motif_ops::displaceOctave(out, pair, 2, -1);
      continue;
    }
    const CellRange range = cellRange(bar, cell);
    const int moved = spread == RegisterSpread::kLowest ? range.low : range.high;
    for (std::size_t slot = first; slot < first + kCellSixteenths; ++slot) {
      if (bar[slot].pitch == moved)
        out = motif_ops::displaceOctave(out, slot, 1, -1);
    }
  }
  return out;
}

struct BarFaults {
  int rule = 0;   // forbidden steps and broken implied streams, which validation rejects.
  int idiom = 0;  // repeated notes and over-wide steps.
};

/// @brief Faults of one bar with both its seams.
BarFaults barFaults(const std::vector<MaterialNote>& line, std::size_t bar,
                    const HarmonicPlan& plan) {
  constexpr int kWidestStep = 27;  // the widest step of Bach's six cello preludes.
  const std::size_t first = bar * kBarSixteenths;
  BarFaults faults;
  for (std::size_t idx = std::max<std::size_t>(first, 1); idx <= first + kBarSixteenths; ++idx) {
    const MaterialNote& from = line[idx - 1];
    const MaterialNote& to = line[idx];
    if (from.pitch == to.pitch || std::abs(static_cast<int>(to.pitch) - from.pitch) > kWidestStep)
      ++faults.idiom;
    if (rule_helpers::isForbiddenMelodicLeap(from.pitch, to.pitch, plan, from.start_tick,
                                             to.start_tick))
      ++faults.rule;
  }
  const std::size_t first_cell = first / kCellSixteenths;
  const std::size_t cells = kBarSixteenths / kCellSixteenths;
  for (std::size_t cell = std::max<std::size_t>(first_cell, 1); cell <= first_cell + cells;
       ++cell) {
    if (cellStreamsBreak(cellRange(line, cell - 1), cellRange(line, cell), plan,
                         line[(cell - 1) * kCellSixteenths].start_tick,
                         line[cell * kCellSixteenths].start_tick))
      ++faults.rule;
  }
  return faults;
}

/// @brief Whether a cell of the bar, or the one before it, spans more than an octave,
///        ends on its top and leaps further than an octave into the next cell, a
///        seam Bach's sixteenth cells never write.
bool leapsFromWideCellTop(const std::vector<MaterialNote>& line, std::size_t bar) {
  const std::size_t cells = kBarSixteenths / kCellSixteenths;
  const std::size_t first = bar * cells;
  for (std::size_t cell = first == 0 ? 0 : first - 1; cell < first + cells; ++cell) {
    const CellRange range = cellRange(line, cell);
    const std::size_t next = (cell + 1) * kCellSixteenths;
    const int last = line[next - 1].pitch;
    if (range.high - range.low > interval::kOctave && last == range.high &&
        std::abs(static_cast<int>(line[next].pitch) - last) > interval::kOctave)
      return true;
  }
  return false;
}

/// @brief Leaps (a major sixth or wider) at the bar's two seams, each 0 unless it leaps
///        there and the neighbour is a run or a mixed bar.
struct SeamLeaps {
  int entry = 0;
  int exit = 0;
};

SeamLeaps leapsBesideOtherTexture(const std::vector<MaterialNote>& line, std::size_t bar,
                                  const std::vector<BarTexture>& textures) {
  const auto leap_into = [&](std::size_t idx) {
    const int step = std::abs(static_cast<int>(line[idx].pitch) - line[idx - 1].pitch);
    return step >= interval::kMajor6th ? step : 0;
  };
  const std::size_t first = bar * kBarSixteenths;
  SeamLeaps leaps;
  if (bar > 0 && textures[bar - 1] == BarTexture::kOther)
    leaps.entry = leap_into(first);
  if (textures[bar + 1] == BarTexture::kOther)
    leaps.exit = leap_into(first + kBarSixteenths);
  return leaps;
}

/// @brief Whether the line keeps its wide steps within the shares Bach's cello
///        preludes reach at most: 20% past a fifth (BWV 1009), 8% past an octave (BWV 1010).
bool wideStepsWithinIdiom(const std::vector<MaterialNote>& line) {
  int past_fifth = 0;
  int past_octave = 0;
  for (std::size_t idx = 1; idx < line.size(); ++idx) {
    const int step = std::abs(static_cast<int>(line[idx].pitch) - line[idx - 1].pitch);
    past_fifth += step > interval::kPerfect5th ? 1 : 0;
    past_octave += step > interval::kOctave ? 1 : 0;
  }
  const int steps = static_cast<int>(line.size()) - 1;
  return past_fifth * 100 <= steps * 20 && past_octave * 100 <= steps * 8;
}

/// @brief Open the finished figuration into two registers in drawn bars.
///
/// Bars that return to one tone or break a chord have their lowest tone, their
/// highest tone or their lowest pair moved down an octave in every cell, so the
/// figure stays the piece's own and gains a second register. Returning tones are
/// opened more often than broken chords, by three to one or by about four to three.
/// A move that would leave the compass, gain a fault, leap from the top of a wide cell, add or
/// widen a leap beside a run or a mixed bar or pass the idiom's shares gives way to the next; with
/// none left the bar keeps its written form.
///
/// @param line Whole sixteenth bars, then the landing's held notes. The last bar is
///             left alone, as the landing was chosen against it.
/// @param plan Harmony the melodic predicates read.
/// @param seed Resolved request seed.
/// @param line_floor Lowest composed pitch inside the solo compass in this key.
void spreadRegister(std::vector<MaterialNote>& line, const HarmonicPlan& plan, std::uint32_t seed,
                    int line_floor) {
  // Odds in thousandths of a bar's draw, before the piece's and the texture's factors (tenths).
  constexpr std::uint32_t kLowestOdds = 45;
  constexpr std::uint32_t kHighestOdds = 95;
  constexpr std::uint32_t kLowPairOdds = 40;
  // A returning tone put lower is mostly reached against the leap, as in Bach; a chord tone is not.
  const bool pedal_piece = seedChoice(seed, SeedDecision::kLinearSpreadForm, 2u) == 0;
  const std::uint32_t returning_factor = pedal_piece ? 24 : 22;
  const std::uint32_t broken_factor = pedal_piece ? 8 : 16;
  const std::uint32_t piece_factor = 4 + seedChoice(seed, SeedDecision::kLinearSpreadRate, 13u);
  const std::size_t bars = line.size() / kBarSixteenths;
  // Read before any move, so a moved bar does not change how its neighbours count.
  std::vector<BarTexture> textures;
  textures.reserve(bars);
  for (std::size_t bar = 0; bar < bars; ++bar) {
    const auto first = line.begin() + static_cast<std::ptrdiff_t>(bar * kBarSixteenths);
    textures.push_back(barTexture({first, first + static_cast<std::ptrdiff_t>(kBarSixteenths)}));
  }
  for (std::size_t bar = 0; bar + 1 < bars; ++bar) {
    const auto first = line.begin() + static_cast<std::ptrdiff_t>(bar * kBarSixteenths);
    const std::vector<MaterialNote> written(first,
                                            first + static_cast<std::ptrdiff_t>(kBarSixteenths));
    const BarTexture texture = textures[bar];
    if (texture == BarTexture::kOther)
      continue;
    const std::uint32_t factor =
        piece_factor * (texture == BarTexture::kReturningTone ? returning_factor : broken_factor);
    const std::uint32_t draw =
        100 * seedChoice(seed, SeedDecision::kLinearSpread, 1000u, static_cast<std::uint32_t>(bar));
    if (draw >= factor * (kLowestOdds + kHighestOdds + kLowPairOdds))
      continue;
    const RegisterSpread drawn = draw < factor * kLowestOdds ? RegisterSpread::kLowest
                                 : draw < factor * (kLowestOdds + kHighestOdds)
                                     ? RegisterSpread::kHighest
                                     : RegisterSpread::kLowPair;
    const BarFaults before = barFaults(line, bar, plan);
    const SeamLeaps written_seams = leapsBesideOtherTexture(line, bar, textures);
    // The drawn part first, then the others: the first that keeps the line clean.
    for (const RegisterSpread spread :
         {drawn, RegisterSpread::kHighest, RegisterSpread::kLowest, RegisterSpread::kLowPair}) {
      const std::vector<MaterialNote> moved = spreadBar(written, spread);
      if (std::any_of(moved.begin(), moved.end(), [&](const MaterialNote& note) {
            return static_cast<int>(note.pitch) < line_floor;
          }))
        continue;
      std::copy(moved.begin(), moved.end(), first);
      const BarFaults after = barFaults(line, bar, plan);
      const SeamLeaps seams = leapsBesideOtherTexture(line, bar, textures);
      if (after.rule <= before.rule && after.idiom <= before.idiom &&
          seams.entry <= written_seams.entry && seams.exit <= written_seams.exit &&
          !leapsFromWideCellTop(line, bar) && wideStepsWithinIdiom(line))
        break;
      std::copy(written.begin(), written.end(), first);
    }
  }
}

}  // namespace

// ---------------------------------------------------------------------------
// CelloPrelude (BWV1007 Prelude style): a single monophonic running line laid
// out one bar at a time.
//
// The builder is a pure function of (seed, indices): no RNG, deterministic per
// (seed, mode, character, bars). It extends the proven CelloPrelude layout to
// an arbitrary snapped length (8..128 bars), shaping figure density / register
// / cadence from the ResolvedRequest arc.
//
// Progression: one chord per bar from buildCadencedProgression (4-bar blocks
// cycling the diatonic catalog, V -> I close). Figure: each bar is sixteen 16th
// notes (group_size = 4 -> four implicit cells per bar) forming a scalar wave
// -- the line opens on a chord tone, runs scalewise up the diatonic scale and
// folds back down, predominantly by step -- rather than wide bass-fifth-third
// broken chords on every note. The register depth of the solo suites comes from
// the open chord outline, whose bass sits on the low strings under the chord
// spread to the tenth, from the across-bar run sequences, and from the bariolage
// pedal dropped an octave. No written figure leaps wider than an octave; the wider
// leaps come from spreadRegister, which opens finished bars into two registers.
//
// A bar is its figure variant hung on an anchor. The anchor rotates through the
// members of the bar's chord and each figure draws its variant per bar, so a
// figure keeps its contour while its pitches move with the harmony; a bar the
// piece has already stated ranks behind every fresh candidate.
//
// The validator reconstructs two implicit voices from the cell (per-beat) min
// (bass stream) and max (top stream). For a scalar wave both streams move
// stepwise between cells, so implicit_voice_counterpoint stays clean; the cell
// span is never a clean P5/P8 held in parallel motion, so
// arpeggio_no_parallel_perfect never fires. The wave amplitude (how many scale
// degrees it climbs before folding) follows the arc density tier, and the
// register center lifts toward the climax.
// ---------------------------------------------------------------------------
HarnessFixture buildCelloPreludeForm(const ResolvedRequest& req) {
  HarnessFixture out;
  const int bars = static_cast<int>(req.bars);
  const Mode mode = req.mode;
  const Tick kSix = kTicksPerBeat / 4;  // sixteenth note.
  constexpr int kGroup = 4;             // four sixteenths per implicit cell.
  constexpr int kNotesPerBar = 16;      // sixteen sixteenths per bar.
  constexpr int kMaxLineLeap = 12;      // widest note-to-note leap a written figure takes.
  // The solo cello compass in this frame: the output transposes by the key
  // offset, so the line must sit that far inside it to sound within it.
  const int line_floor = string_range::kCelloLow - req.key_transposition_semitones;
  const int line_ceiling = string_range::kCelloHigh - req.key_transposition_semitones;

  std::vector<ChordSpec> chords =
      buildCadencedProgression(bars, req.seed, /*order=*/0u, mode, electsPicardy(mode, req.seed),
                               /*cello_implicit_safe=*/true);
  // The line closes on a single held tonic, which has no third to raise, so
  // the cello never elects a Picardy close.
  chords.back() = {0, mode == Mode::Minor};
  writeBarChords(out, chords, mode);

  const detail::CharacterProfile& profile = detail::characterProfile(req.character);

  out.material.arpeggio_template.group_size = kGroup;

  // Walk under the same local dominant policy used by the other form builders:
  // natural minor away from V, with the raised sixth/leading tone admitted only
  // while the active harmony is the major dominant. This removes the former
  // cello-only fixed harmonic-minor collection.
  auto walk = [&](int midi, int steps, bool harmonic) {
    const detail::ChordSpec local_chord =
        harmonic ? detail::ChordSpec{7, false} : detail::ChordSpec{0, true};
    int cur = midi;
    const int direction = steps < 0 ? -1 : 1;
    for (int step = 0; step < std::abs(steps); ++step) {
      cur = detail::melodicScaleStep(cur, direction, mode, &local_chord);
    }
    return cur;
  };

  // Each bar is a low-amplitude scalar OSCILLATION: the line repeatedly climbs
  // `amp` scale degrees and folds back, so over the 16 sixteenths it traces
  // several small there-and-back arcs around the bar anchor. The amplitude is
  // deliberately small (a third / a fourth) so the four per-beat cells' bass/top
  // (min/max) streams stay within ONE scale step of the anchor: the implicit
  // bass and top streams are nearly flat within the bar, so
  // implicit_voice_counterpoint never sees a tritone / major-seventh /
  // augmented-second cell-to-cell leap (which a wide monotonic run's
  // fast-climbing cell minima would otherwise produce at the diatonic B-F
  // tritone boundary). The motion is still wholly stepwise note-to-note (the
  // CelloPrelude/16/17 compact note language), so the model scorer's
  // large_leap_ratio stays ~0.

  // Register window low for a bar (the floor its anchor is realized above),
  // lifted an octave at the climax cycle. Shared by the per-bar walk and the
  // cadence-register simulation below so both agree on the octave.
  auto barWindowLo = [&](int bar_idx) {
    const std::size_t cyc = static_cast<std::size_t>(bar_idx / 4);
    const ArcPoint point = req.arc(std::min(cyc, req.cycle_count - 1));
    return 43 + ((point.register_shift >= 6) ? 12 : 0);
  };
  // The three triad tones of `bar_idx` (root, third, fifth), each realized in
  // that bar's window and climbed to the octave nearest `prev`: every anchor a
  // bar can open on.
  auto realizedAnchorsForBar = [&](int bar_idx, int prev, int(&cands)[3]) {
    const int root_pc = chords[static_cast<std::size_t>(bar_idx)].root_pc % 12;
    const int third_semi = chords[static_cast<std::size_t>(bar_idx)].minor ? 3 : 4;
    const int triad_pc[3] = {root_pc, (root_pc + third_semi) % 12, (root_pc + 7) % 12};
    const int wlo = barWindowLo(bar_idx);
    for (int tone = 0; tone < 3; ++tone) {
      int cand = wlo + (((triad_pc[tone] - wlo) % 12) + 12) % 12;
      while (cand + 12 - prev <= prev - cand)  // climb to the nearest octave.
        cand += 12;
      cands[tone] = cand;
    }
  };
  // Chord tone of `bar_idx` NEAREST `prev`, realized in that bar's window (the
  // same voice-leading rule the per-bar loop applies). Kept as a reusable
  // helper so the cadence landing can extend the anchor chain through the
  // final V and I bars without re-emitting them.
  auto nearestAnchorForBar = [&](int bar_idx, int prev) {
    int cands[3];
    realizedAnchorsForBar(bar_idx, prev, cands);
    int best = barWindowLo(bar_idx);
    int best_dist = 1 << 20;
    for (const int cand : cands) {
      const int dist = std::abs(cand - prev);
      if (dist < best_dist) {
        best_dist = dist;
        best = cand;
      }
    }
    return best;
  };
  // The cadence-landing tonic register: extend the voice-leading anchor chain
  // through the appended (not emitted) final V and I bars from the last
  // figuration bar's closing anchor, then take the tonic C nearest the tonic
  // bar's anchor. This is the register the pre-landing chain would have reached
  // had the two cadence bars run, so the held tonic voice-leads from the line's
  // close rather than snapping to the figuration bar's own octave.
  auto landingTonicFor = [&](int final_bar_anchor) {
    const int anchor_v = nearestAnchorForBar(bars - 2, final_bar_anchor);
    const int anchor_i = nearestAnchorForBar(bars - 1, anchor_v);
    int tonic = 48;  // tonic C nearest the tonic bar's anchor.
    while (tonic + 12 - anchor_i <= anchor_i - tonic)
      tonic += 12;
    return tonic;
  };

  // Voice-led anchor: each bar opens on a chord tone realized in the octave
  // nearest the previous bar's anchor, so the implicit bass/top streams never
  // jump an octave at the bar boundary (the failure mode of a fixed per-bar
  // register). Seeded in the cello's tenor range (~C3).
  int prev_anchor = 48;
  // Every figuration bar emitted so far, in order.
  std::vector<std::array<int, 16>> stated_bars;
  // Implicit bass/top extremes of the previous bar's final cell (-1 before
  // the first bar), used to vet each bar figure across the bar seam.
  int prev_cell_lo = -1;
  int prev_cell_hi = -1;
  // The previous bar's last sixteenth (-1 before the first bar), the note the
  // next bar's first note follows across the bar line.
  int prev_last = -1;
  // Stop two bars short: the final two bars are the cadential landing appended
  // below (a held leading tone then the tonic), not sixteenth figuration. The
  // last iteration (bar == bars - 3) is the final audible figuration bar, so
  // its closing anchor is the register the landing voice-leads from.
  for (int bar = 0; bar < bars - 2; ++bar) {
    const std::size_t cycle = static_cast<std::size_t>(bar / 4);
    const ArcPoint arc = req.arc(std::min(cycle, req.cycle_count - 1));

    // Effective density tier after the character density bias (clamped 0..3). The
    // tier widens the oscillation slightly toward the climax (a third at the calm
    // tiers, a fourth at the peak) and the register center lifts an octave at the
    // climax; both shapes keep every per-cell min/max within one scale step of
    // the anchor, so the implicit-voice streams stay leap-free at any tier.
    int tier = static_cast<int>(arc.density_tier) + profile.density_bias;
    tier = std::max(0, std::min(3, tier));
    // Figure reach in scale degrees: the per-cell oscillation climbs `reach`
    // degrees above the anchor before folding back. The seed draws it per bar:
    // a fourth (3) at odds of three in four near the climax and one in four at
    // the calm tiers, a third (2) otherwise, so the line opens up toward the peak.
    // Every cell uses the SAME reach, so the implicit bass/top streams stay
    // constant within the bar regardless of reach.
    const int reach = seedChoice(req.seed, SeedDecision::kLinearReach, 4u,
                                 static_cast<std::uint32_t>(bar)) < (tier >= 2 ? 3u : 1u)
                          ? 3
                          : 2;

    const int root_pc = chords[static_cast<std::size_t>(bar)].root_pc % 12;
    const bool harmonic = (mode == Mode::Minor) && (root_pc == 7);  // V wants the leading tone.

    // Register window: the cello's tenor range, lifted by a whole octave at the
    // climax so the line brightens toward the peak. The window low is the floor
    // the anchor is realized above; quantizing the lift to an octave keeps every
    // pitch class diatonic.
    const int oct_shift = (arc.register_shift >= 6) ? 12 : 0;
    const int window_lo = 43 + oct_shift;  // ~G2 (+oct at climax).

    // Anchor candidates = the three triad tones realized in this bar's register
    // window, each climbed to the octave nearest prev_anchor. The seed rotates
    // which chord member leads, so the figure moves with the harmony instead of
    // resting on the tone two chords share; the nearest tone alone held one
    // anchor through most progressions.
    int cand_anchors[3];
    realizedAnchorsForBar(bar, prev_anchor, cand_anchors);
    const int anchor_turn =
        static_cast<int>((seedChoice(req.seed, SeedDecision::kLinearAnchor, 3u) +
                          static_cast<std::uint32_t>(bar) + static_cast<std::uint32_t>(cycle)) %
                         3u);
    // How far a tone climbs out of the register: above the window's octave and
    // above the previous anchor. Climbing tones go last, lowest first, and serve
    // only a bar no other tone can hold cleanly.
    const auto climb = [&](int tone) {
      const int cand = cand_anchors[tone];
      return cand > window_lo + 12 && cand > prev_anchor ? cand - prev_anchor : 0;
    };
    int anchor_order[3];
    for (int turn = 0; turn < 3; ++turn)
      anchor_order[turn] = (anchor_turn + turn) % 3;
    std::stable_sort(anchor_order, anchor_order + 3,
                     [&](int lhs, int rhs) { return climb(lhs) < climb(rhs); });
    int anchor = cand_anchors[anchor_order[0]];
    // Forward-seam pitches into the cadential landing, set only for the final
    // figuration bar's anchor candidate under test (< 0 skips the seam check).
    int landing_lo = -1;  // the landing leading tone (implicit bass of the trill).
    int landing_hi = -1;  // the landing tonic (implicit top of the trill).

    // The bar figure rotates per BAR among five textures the solo-cello
    // prelude mixes: the small oscillation cell, scale runs, broken thirds, a
    // pedal-point bariolage and an open chord outline. A single oscillation
    // cell looped all piece long concentrated the interval-bigram surface on a
    // handful of pendulum
    // bigrams (x|-x); the corpus bigram mass lives on step chains and varied
    // figures, so the rotation is what restores it. Each candidate's implicit
    // bass/top streams (per-cell min/max, including the boundary to the
    // previous bar's last cell) are vetted against the same forbidden-leap
    // and parallel-perfect predicates the validator applies; an unsafe figure
    // falls through to the next, and the oscillation cell -- whose streams
    // are constant within the bar by construction -- is the final fallback.
    static constexpr int kCellShapes[3][4] = {
        {0, 1, -1, 1},   // rising arc: anchor, +1, reach, +1 (-1 marks reach).
        {0, -1, 1, -1},  // fold-back: anchor, reach, +1, reach.
        {0, 1, 0, -1},   // under-then-over: anchor, +1, anchor, reach.
    };
    auto oscillation_at = [&](std::array<int, 16>& p, int cell_reach, int phase) {
      // The shape rotates per CELL from the bar's phase: all three shapes share
      // the same tone set {anchor, +1, reach}, so every cell's implicit
      // min/max extremes are identical regardless of shape and the validator
      // streams are unchanged -- but one shape looped four times per bar
      // stamps the same three-four interval bigrams twelve times, which is
      // exactly the pendulum concentration the corpus bigram surface never
      // reaches.
      for (int cell = 0; cell < 4; ++cell) {
        const int* shape = kCellShapes[(phase + cell) % 3];
        for (int idx = 0; idx < 4; ++idx) {
          const int degree = shape[idx] < 0 ? cell_reach : shape[idx];
          p[static_cast<std::size_t>(cell * 4 + idx)] = walk(anchor, degree, harmonic);
        }
      }
    };
    auto run_triangle_bar = [&](std::array<int, 16>& p, bool swap_halves) {
      // Two half-bar scale-run arches (climb four steps, fold back), the
      // second shifted one scale degree above the first (or the two swapped).
      // The original full-bar arch climbed seven degrees, moving the
      // implicit cell extremes four degrees between cells -- enough to trip
      // the forbidden-leap vet on most anchors, so the figure was silently
      // rejected on two thirds of its turns and the rotation collapsed back
      // to the pendulum figures. Half-bar arches keep the extremes within two
      // degrees (reliably safe) while still supplying the mixed ascending /
      // descending step chains the corpus bigram mass lives on.
      int arch_a[8];
      int arch_b[8];
      for (int idx = 0; idx < 8; ++idx) {
        const int degree = (idx < 5) ? idx : 8 - idx;  // 0 1 2 3 4 3 2 1
        arch_a[idx] = walk(anchor, degree, harmonic);
        arch_b[idx] = walk(anchor, degree + 1, harmonic);
      }
      for (int idx = 0; idx < 8; ++idx) {
        p[static_cast<std::size_t>(idx)] = swap_halves ? arch_b[idx] : arch_a[idx];
        p[static_cast<std::size_t>(8 + idx)] = swap_halves ? arch_a[idx] : arch_b[idx];
      }
    };
    // The low bass the outline and the run sequence start from: pitch class
    // `pc` at or above an octave under the anchor, lifted an octave below the floor.
    const auto low_tone = [&](int pc) {
      const int base = anchor - 12;
      const int bass = base + ((pc - base) % 12 + 12) % 12;
      return bass < line_floor ? bass + 12 : bass;
    };
    auto run_sequence_bar = [&](std::array<int, 16>& p, bool falling) {
      // A scale across the bar from the low root, rising (or falling) in four-note
      // runs that each start two degrees past the last. The bar spans nine
      // degrees while every step is a second, and the cell extremes advance a
      // third per cell, so neither implied stream leaps by a fifth or a tritone.
      const int bass = low_tone(root_pc);
      for (int slot = 0; slot < kNotesPerBar; ++slot) {
        const int degree = (slot / 4) * 2 + slot % 4;
        p[static_cast<std::size_t>(slot)] = walk(bass, falling ? 9 - degree : degree, harmonic);
      }
    };
    // Open chord outline: a bass on the low strings and the bar's chord spread
    // above it to the tenth, with the step under the tenth as a neighbour. Each
    // two-beat unit pairs a cell rising from the bass with one falling back, so a
    // beat spans more than an octave, no step exceeds kMaxLineLeap and no cell
    // ends on the tenth. The cell extremes are the implied bass and top streams.
    // Slots are chord members over the bass: 0 bass, 3 third, 5 fifth (the sixth
    // over a first-inversion bass), 8 octave, 9 the step under the tenth, 10 tenth.
    static constexpr int kOutlineCells[2][2][4] = {
        {{0, 5, 10, 9}, {8, 5, 3, 5}},   // the top falls a third, the bass a third.
        {{0, 5, 10, 9}, {10, 9, 8, 5}},  // the top steps back down to the fifth.
    };
    // The outline's bass, or -1 for a chord the scale does not spell (left to
    // the other figures). A diminished triad takes its third as the bass, since
    // root to fifth is a diminished fifth.
    auto outline_bass = [&]() {
      const int root = low_tone(root_pc);
      const int third = walk(root, 2, harmonic);
      if (third - root != (chords[static_cast<std::size_t>(bar)].minor ? 3 : 4))
        return -1;
      return walk(root, 4, harmonic) - root == 6 ? low_tone(third % 12) : root;
    };
    auto outline_bar = [&](std::array<int, 16>& p, int bass, int variant) {
      const bool diminished = bass % 12 != root_pc;
      const auto member = [&](int slot) {
        if (slot == 0)
          return bass;
        const int steps = slot == 3 ? 2 : slot == 5 ? (diminished ? 5 : 4) : slot - 1;
        return walk(bass, steps, harmonic);
      };
      const int shape = variant / 2;
      const int lead = variant % 2;  // 1: the falling cell opens the bar.
      for (int cell = 0; cell < 4; ++cell) {
        const int* cells = kOutlineCells[shape][(cell + lead) % 2];
        for (int idx = 0; idx < 4; ++idx)
          p[static_cast<std::size_t>(cell * 4 + idx)] = member(cells[idx]);
      }
    };
    auto broken_thirds_bar = [&](std::array<int, 16>& p, int row) {
      // Broken-third chains (c-e-d-f): each cell plays degrees
      // (s, s+2, s+1, s+3) with the cell start s drifting across the bar by
      // one of four rows. This is the corpus's third-skip vocabulary -- the (third, -step)
      // / (step, -third) bigram families -- which the three stepwise figures
      // above cannot produce; without it the line's interval mass sits almost
      // entirely on seconds while the reference keeps the majority of its
      // transitions on skips and leaps. Cell extremes are (s, s+3) and every
      // row moves s one degree per cell, so the implicit streams move at most
      // one degree per cell seam; every row opens on the anchor.
      static constexpr int kStartRows[4][4] = {
          {0, 1, 2, 1},   // wave.
          {0, 1, 2, 3},   // rising sequence.
          {0, 1, 0, -1},  // wave dipping under the anchor.
          {0, -1, 0, 1},  // dip first.
      };
      for (int cell = 0; cell < 4; ++cell) {
        const int s = kStartRows[row][cell];
        const int degs[4] = {s, s + 2, s + 1, s + 3};
        for (int idx = 0; idx < 4; ++idx) {
          p[static_cast<std::size_t>(cell * 4 + idx)] = walk(anchor, degs[idx], harmonic);
        }
      }
    };
    // BWV1007-style bariolage: a constant pedal under an upper tone that walks
    // down one scale degree per beat. The implicit bass stream is the pedal
    // (constant); the top stream is stepwise. Three pedal registers:
    //   0: the pedal on the anchor, the upper line a seventh down to a fourth above;
    //   1: the pedal an octave below the anchor, the upper line walking down from
    //      the anchor, so every pedal leap stays within kMaxLineLeap;
    //   2: as 1, but the first beat stays in the anchor's register and the
    //      pedal enters on beat two, for when the incoming seam is too wide.
    // A dropped register closes a fourth below the anchor, a note no other figure
    // ends on, so it vets that closing seam itself and returns false where it
    // fails: into the landing, by size (the landing vets read only the interval
    // class); otherwise into every opening the next bar can take -- each of its
    // anchors, or that anchor's dropped pedal -- by the forbidden-leap predicate,
    // and by size through the window, since without a lift the next anchor is
    // within a tritone of this one.
    auto pedal_bariolage_bar = [&](std::array<int, 16>& p, int variant) {
      if (variant == 0) {
        for (int cell = 0; cell < 4; ++cell) {
          const int top = walk(anchor, 6 - cell, harmonic);
          const int under = walk(anchor, 5 - cell, harmonic);
          p[static_cast<std::size_t>(cell * 4 + 0)] = anchor;
          p[static_cast<std::size_t>(cell * 4 + 1)] = top;
          p[static_cast<std::size_t>(cell * 4 + 2)] = under;
          p[static_cast<std::size_t>(cell * 4 + 3)] = top;
        }
        return true;
      }
      const int pedal = anchor - 12;
      if (pedal < line_floor)
        return false;
      const bool opens_low = variant == 1;
      if (opens_low && prev_last >= 0 && std::abs(prev_last - pedal) > kMaxLineLeap)
        return false;
      const int closing = walk(anchor, -3, harmonic);
      if (landing_lo >= 0) {
        if (std::abs(closing - landing_lo) > kMaxLineLeap ||
            std::abs(closing - (landing_hi - 1)) > kMaxLineLeap)
          return false;
      } else {
        if (barWindowLo(bar + 1) > window_lo)
          return false;
        int next_anchors[3];
        realizedAnchorsForBar(bar + 1, anchor, next_anchors);
        const Tick next_bar_tick = static_cast<Tick>(bar + 1) * kTicksPerBar;
        for (const int next_anchor : next_anchors) {
          for (const int opening : {next_anchor, next_anchor - 12}) {
            if (rule_helpers::isForbiddenMelodicLeap(
                    static_cast<std::uint8_t>(closing), static_cast<std::uint8_t>(opening),
                    out.harmony, next_bar_tick - kSix, next_bar_tick))
              return false;
          }
        }
      }
      for (int cell = 0; cell < 4; ++cell) {
        const int top = walk(anchor, -cell, harmonic);
        const int under = walk(anchor, -cell - 1, harmonic);
        const bool upper_only = cell == 0 && !opens_low;
        p[static_cast<std::size_t>(cell * 4 + 0)] = upper_only ? top : pedal;
        p[static_cast<std::size_t>(cell * 4 + 1)] = upper_only ? under : top;
        p[static_cast<std::size_t>(cell * 4 + 2)] = upper_only ? top : under;
        p[static_cast<std::size_t>(cell * 4 + 3)] = upper_only ? under : top;
      }
      return true;
    };
    // Forbidden note-to-note leaps the line itself would sound, and leaps
    // wider than kMaxLineLeap: every step in the bar, the seam from the previous
    // bar's last note, and (final figuration bar) the step into both the
    // written leading tone and the trill's opening note.
    auto note_faults = [&](const std::array<int, 16>& p) {
      int faults = 0;
      const Tick bar_tick = static_cast<Tick>(bar) * kTicksPerBar;
      for (int slot = 0; slot < kNotesPerBar; ++slot) {
        const int from = slot == 0 ? prev_last : p[static_cast<std::size_t>(slot - 1)];
        const Tick to_tick = bar_tick + static_cast<Tick>(slot) * kSix;
        const int to = p[static_cast<std::size_t>(slot)];
        if (from >= 0 && (std::abs(to - from) > kMaxLineLeap ||
                          rule_helpers::isForbiddenMelodicLeap(
                              static_cast<std::uint8_t>(from), static_cast<std::uint8_t>(to),
                              out.harmony, to_tick - kSix, to_tick))) {
          ++faults;
        }
      }
      if (landing_lo >= 0) {
        const Tick to_tick = bar_tick + kTicksPerBar;
        for (const int landing : {landing_hi - 1, landing_lo}) {
          if (std::abs(landing - p[15]) > kMaxLineLeap ||
              rule_helpers::isForbiddenMelodicLeap(static_cast<std::uint8_t>(p[15]),
                                                   static_cast<std::uint8_t>(landing), out.harmony,
                                                   to_tick - kSix, to_tick)) {
            ++faults;
          }
        }
        // An octave onto the held leading tone ranks behind every other approach.
        if (std::abs(p[15] - (landing_hi - 1)) == 12)
          ++faults;
      }
      return faults;
    };
    // Vet a candidate bar exactly the way the validator's implicit-voice rules
    // read it: per-cell min/max streams, adjacent-cell forbidden leaps
    // (including the seam from the previous bar's last cell), implicit parallel
    // perfects, and the solo compass -- for the cadential landing too, whose
    // trill spans the lower turn note (tonic - 3) up to the tonic.
    auto cells_safe = [&](const std::array<int, 16>& p) {
      int lo[4];
      int hi[4];
      for (int cell = 0; cell < 4; ++cell) {
        lo[cell] = 127;
        hi[cell] = 0;
        for (int k = 0; k < 4; ++k) {
          const int pitch = p[static_cast<std::size_t>(cell * 4 + k)];
          lo[cell] = std::min(lo[cell], pitch);
          hi[cell] = std::max(hi[cell], pitch);
        }
        if (lo[cell] < line_floor || hi[cell] > line_ceiling) {
          return false;
        }
      }
      if (landing_lo >= 0 && (landing_hi - 3 < line_floor || landing_hi > line_ceiling))
        return false;
      int pl = prev_cell_lo;
      int ph = prev_cell_hi;
      for (int cell = 0; cell < 4; ++cell) {
        if (pl >= 0) {
          const Tick from_tick = cell == 0 ? static_cast<Tick>(bar - 1) * kTicksPerBar
                                           : static_cast<Tick>(bar) * kTicksPerBar +
                                                 static_cast<Tick>(cell - 1) * kTicksPerBeat;
          const Tick to_tick =
              static_cast<Tick>(bar) * kTicksPerBar + static_cast<Tick>(cell) * kTicksPerBeat;
          if (cellStreamsBreak({pl, ph}, {lo[cell], hi[cell]}, out.harmony, from_tick, to_tick))
            return false;
        }
        pl = lo[cell];
        ph = hi[cell];
      }
      // Forward seam into the cadential landing (final figuration bar only). The
      // landing writes a full-bar leading tone then the tonic; the ornament pass
      // expands the held leading tone into a cadential trill. The first landing
      // cell the validator reconstructs has its implicit bass at the trill's
      // opening pitch -- the lower turn note (tonic - 3) or the leading tone
      // (tonic - 1), captured here as landing_lo -- and its top at the tonic
      // (landing_hi). The last figuration cell's bass/top extremes must voice-
      // lead into them without a forbidden leap; from a C bass the out-of-scale
      // sixth turn note is an augmented second, exactly the seam this rejects.
      if (landing_lo >= 0) {
        const Tick from_tick = static_cast<Tick>(bar) * kTicksPerBar + 3 * kTicksPerBeat;
        const Tick to_tick = static_cast<Tick>(bar + 1) * kTicksPerBar;
        if (rule_helpers::isForbiddenMelodicLeap(static_cast<std::uint8_t>(lo[3]),
                                                 static_cast<std::uint8_t>(landing_lo), out.harmony,
                                                 from_tick, to_tick) ||
            rule_helpers::isForbiddenMelodicLeap(static_cast<std::uint8_t>(hi[3]),
                                                 static_cast<std::uint8_t>(landing_hi), out.harmony,
                                                 from_tick, to_tick)) {
          return false;
        }
      }
      return true;
    };
    std::array<int, 16> pitches{};
    bool placed = false;
    // The figure preference walks with bar AND cycle: a plain bar % 4 stride
    // is 4-periodic and would hand every cycle's first bar (the 4-bar grid)
    // the same figure, freezing the cycle-opening contour the rotation
    // exists to vary. The character orders the first four figures before the
    // rotation walks them (the outline follows them in every order), so the same
    // bar reaches for a different texture
    // per character; the uniform sixteenth flow is the form's identity, so
    // texture is the only axis on which the characters can differ here.
    // Unsigned arithmetic: a seed at or above 2^31 cast to int is negative, and
    // a negative preference would leave every figure branch unmatched.
    const int pref = static_cast<int>(detail::figureChoice(
        req.character, 5,
        req.seed + static_cast<std::uint32_t>(bar) + static_cast<std::uint32_t>(cycle)));
    // Per-bar variant rotations, each from its own seed-drawn offset. They walk
    // bar alone, the anchor and the figure preference bar + cycle, so no two
    // decisions of one bar turn together. The character offsets each rotation:
    // independent draws from a few members coincide, the offset keeps them apart.
    const auto rotation = [&](SeedDecision decision, std::uint32_t count) {
      return static_cast<int>((seedChoice(req.seed, decision, count) +
                               static_cast<std::uint32_t>(req.character) +
                               static_cast<std::uint32_t>(bar)) %
                              count);
    };
    const int osc_turn = rotation(SeedDecision::kLinearCellPhase, 3u);
    const int arch_turn = rotation(SeedDecision::kLinearArchOrder, 4u);
    const int row_turn = rotation(SeedDecision::kLinearThirdsRow, 4u);
    const int pedal_turn = rotation(SeedDecision::kLinearPedalTurn, 2u);
    const int outline_turn = rotation(SeedDecision::kLinearOutlineTurn, 4u);
    // Whether the piece has already stated this bar. Two repeats stay fresh, as
    // the idiom keeps them: an echo of the bar just heard, and the opening bar
    // returning among the last four figuration bars.
    auto already_stated = [&](const std::array<int, 16>& p) {
      for (std::size_t idx = 0; idx < stated_bars.size(); ++idx) {
        const bool echo = idx + 1 == stated_bars.size();
        const bool reprise = idx == 0 && bar >= bars - 6;
        if (stated_bars[idx] == p && !echo && !reprise)
          return true;
      }
      return false;
    };
    // The cell-safe candidate with the fewest faulty note steps, kept for the
    // case where none is both clean and fresh. A clean bar the piece has
    // already stated is recorded here too, so restating ranks behind every
    // fresh candidate and never leaves the bar empty.
    int best_faults = kNotesPerBar + 3;
    int best_oidx = -1;
    std::array<int, 16> best_pitches{};
    int anchor_idx = 0;
    bool restated = false;  // the last candidate was clean but already stated.
    auto accept = [&]() {
      restated = false;
      if (!cells_safe(pitches))
        return false;
      const int faults = note_faults(pitches);
      if (faults < best_faults) {
        best_faults = faults;
        best_oidx = anchor_idx;
        best_pitches = pitches;
      }
      restated = faults == 0 && already_stated(pitches);
      return faults == 0 && !restated;
    };
    // The dropped pedal registers come first, in a seed-drawn order: they carry
    // the line's depth and clear their seam vets least often. The anchor-level
    // pedal follows, so every available register is tried before the figure
    // falls through.
    auto try_bariolage = [&]() {
      for (int turn = 0; turn < 3; ++turn) {
        const int variant = turn < 2 ? 1 + (pedal_turn + turn) % 2 : 0;
        if (pedal_bariolage_bar(pitches, variant) && accept())
          return true;
      }
      return false;
    };
    // Bariolage follows the oscillation in the walk, so it is the first
    // fallback of the plainest figure. Each figure offers its drawn variant and
    // walks on to its others only past a bar already stated; `every_variant`
    // walks them all regardless.
    auto try_figures = [&](bool every_variant) {
      auto try_variants = [&](int count, const auto& write) {
        for (int turn = 0; turn < count; ++turn) {
          write(turn);
          if (accept())
            return true;
          if (!every_variant && !restated)
            return false;
        }
        return false;
      };
      for (int attempt = 0; attempt < 5; ++attempt) {
        bool fresh = false;
        switch ((pref + attempt) % 5) {
          case 0:
            // Three cell phases at the drawn reach, then at the other one.
            fresh = try_variants(6, [&](int turn) {
              oscillation_at(pitches, turn < 3 ? reach : 5 - reach, (osc_turn + turn) % 3);
            });
            break;
          case 1:
            fresh = try_bariolage();
            break;
          case 2:
            // The two half-bar arches, then the rising and falling sequences.
            fresh = try_variants(4, [&](int turn) {
              const int variant = (arch_turn + turn) % 4;
              if (variant < 2)
                run_triangle_bar(pitches, variant != 0);
              else
                run_sequence_bar(pitches, variant == 3);
            });
            break;
          case 3:
            fresh = try_variants(
                4, [&](int turn) { broken_thirds_bar(pitches, (row_turn + turn) % 4); });
            break;
          default: {
            const int bass = outline_bass();
            fresh = bass >= 0 && try_variants(4, [&](int turn) {
                      outline_bar(pitches, bass, (outline_turn + turn) % 4);
                    });
            break;
          }
        }
        if (fresh)
          return true;
      }
      return false;
    };
    // Final figuration bar: the closing cell must also voice-lead into the
    // cadential landing. From the harmonic-minor sixth every figure's seam into
    // the landing leading tone is an augmented second, so a nearer anchor alone
    // cannot always clear it -- a farther chord tone can. The landing's held
    // leading tone becomes a cadential trill whose opening (the lower turn note
    // tonic - 3, or the leading tone tonic - 1) the ornament pass keys to
    // placementHash(seed, bar, voice). It sits in the penultimate (dominant) bar
    // -- bar index bars - 2 -- on the solo flow line (voice 0), so the seam is
    // vetted against that exact opening.
    const bool final_figuration_bar = bar == bars - 3;
    const VoiceId solo_flow_voice = 0;
    const bool opens_on_turn =
        final_figuration_bar && cadenceTrillOpensVonUnten(req.seed, bars - 2, solo_flow_voice);
    auto use_anchor = [&](int oidx) {
      anchor_idx = oidx;
      anchor = cand_anchors[anchor_order[oidx]];
      if (final_figuration_bar) {
        landing_hi = landingTonicFor(anchor);
        landing_lo = landing_hi - (opens_on_turn ? 3 : 1);
      }
    };
    // Realized triad-tone anchors in the drawn order, the four figures per
    // anchor; a later chord tone only when no figure on an earlier one is fresh.
    // Restating a clean bar ranks ahead of climbing for a fresh one.
    for (int oidx = 0; oidx < 3 && !placed; ++oidx) {
      if (best_faults == 0 && climb(anchor_order[oidx]) > 0)
        break;
      use_anchor(oidx);
      placed = try_figures(/*every_variant=*/false);
    }
    // No drawn variant is clean on any anchor: walk every variant. That reaches
    // the third-wide oscillation, which cannot outline the tritone a fourth-wide
    // one does from the sixth degree.
    for (int oidx = 0; oidx < 3 && !placed && best_faults != 0; ++oidx) {
      use_anchor(oidx);
      placed = try_figures(/*every_variant=*/true);
    }
    if (!placed && best_oidx >= 0) {
      use_anchor(best_oidx);
      pitches = best_pitches;
      placed = true;
    }
    if (!placed) {
      use_anchor(0);
      oscillation_at(pitches, reach, osc_turn);  // constant-stream fallback.
    }
    for (int slot = 0; slot < kNotesPerBar; ++slot) {
      MaterialNote mn;
      mn.start_tick = static_cast<Tick>(bar) * kTicksPerBar + static_cast<Tick>(slot) * kSix;
      mn.duration = kSix;
      mn.pitch = static_cast<std::uint8_t>(pitches[static_cast<std::size_t>(slot)]);
      out.material.arpeggio_template.notes.push_back(mn);
    }
    prev_cell_lo = std::min({pitches[12], pitches[13], pitches[14], pitches[15]});
    prev_cell_hi = std::max({pitches[12], pitches[13], pitches[14], pitches[15]});
    prev_last = pitches[15];
    prev_anchor = anchor;  // voice-lead the next bar from this bar's anchor.
    stated_bars.push_back(pitches);
  }

  // Cadential landing: the final two bars stop the sixteenth flow with a
  // full-bar leading tone over the design-valued V bar (the long cadential
  // trill -- the only ornament the solo line takes) resolving to a full-bar
  // tonic. No approach run: the two held notes form only a dropped partial
  // cell for the implicit-voice analysis, so the cell streams end on the last
  // sixteenth bar's extremes without a seam leap. The tonic register extends
  // the anchor chain through the final V and I bars (the same value the final
  // figuration bar vetted its closing seam against), so the landing does not
  // leap and matches the seam the figuration bar was chosen to satisfy.
  {
    const int final_tonic = landingTonicFor(prev_anchor);
    appendCompactCadentialLanding(out.material.arpeggio_template.notes,
                                  static_cast<Tick>(bars - 2) * kTicksPerBar, 2 * kTicksPerBar,
                                  final_tonic - 1, final_tonic);
  }
  // Last, so no choice above reads a moved tone and the wide-step shares count the landing's seams.
  spreadRegister(out.material.arpeggio_template.notes, out.harmony, req.seed, line_floor);

  // VoicePlan: one ArpeggioFlow span covering the whole piece on voice 0.
  out.voice_plan.num_voices = 1;
  Span span;
  span.id = 0;
  span.start_tick = 0;
  span.end_tick = static_cast<Tick>(bars) * kTicksPerBar;
  span.voice = 0;
  span.intent = VoiceIntent::ArpeggioFlow;
  span.subdivision = Subdivision::Quarter;  // unused by verbatim replay.
  out.voice_plan.spans.push_back(span);

  return out;
}

}  // namespace bach::composer
