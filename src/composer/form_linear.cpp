#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <optional>
#include <vector>

#include "composer/cadenced_progression.h"
#include "composer/cello_figures.h"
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

using cello::BarKind;
using cello::BarPitches;
using cello::BarVerdict;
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

/// @brief Whether a bar is a run or a mixture, which keeps to one register.
bool staysInOneRegister(BarKind kind) {
  return kind == BarKind::kScale || kind == BarKind::kMixed;
}

/// @brief Whether a bar skips at most three times, as a returning tone beside its own
///        neighbours does. In the cello preludes 2 of 76 seams beside such a bar pass an octave.
bool movesMostlyByStep(const BarPitches& bar) {
  constexpr int kMostSkips = 3;
  int skips = 0;
  for (std::size_t slot = 1; slot < bar.size(); ++slot)
    skips += std::abs(bar[slot] - bar[slot - 1]) > interval::kMajor2nd ? 1 : 0;
  return skips <= kMostSkips;
}

/// @brief The pitch class the harmony at `tick` makes a leading tone, or -1.
int leadingPcAt(const HarmonicPlan& plan, Tick tick) {
  const rule_helpers::TonalContext context = rule_helpers::tonalContextAt(plan, tick);
  return context.has_active_leading_tone ? context.leading_tone_pc : -1;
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

/// @brief Whether a move takes some strikes of a bar's commonest tone (the lowest of equals) and
///        leaves others: a returning tone heard in two octaves reads as a broken chord.
bool splitsHeldTone(const std::vector<MaterialNote>& written,
                    const std::vector<MaterialNote>& moved) {
  std::array<int, 128> strikes{};
  for (const MaterialNote& note : written)
    ++strikes[note.pitch];
  const auto held = std::max_element(strikes.begin(), strikes.end()) - strikes.begin();
  int left = 0;
  for (std::size_t slot = 0; slot < written.size(); ++slot)
    left += written[slot].pitch == held && moved[slot].pitch == held ? 1 : 0;
  return left != 0 && left != strikes[static_cast<std::size_t>(held)];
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
///        there and the neighbour keeps to one register.
struct SeamLeaps {
  int entry = 0;
  int exit = 0;
};

SeamLeaps leapsBesideOneRegister(const std::vector<MaterialNote>& line, std::size_t bar,
                                 const std::vector<bool>& one_register) {
  const auto leap_into = [&](std::size_t idx) {
    const int step = std::abs(static_cast<int>(line[idx].pitch) - line[idx - 1].pitch);
    return step >= interval::kMajor6th ? step : 0;
  };
  const std::size_t first = bar * kBarSixteenths;
  SeamLeaps leaps;
  if (bar > 0 && one_register[bar - 1])
    leaps.entry = leap_into(first);
  if (one_register[bar + 1])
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

/// @brief Running leaps of a line, from its counts by bar.
int runningLeaps(const std::vector<cello::LeapCounts>& leaps) {
  int running = 0;
  for (const cello::LeapCounts& counts : leaps)
    running += counts.running;
  return running;
}

/// @brief Open the finished figuration into two registers in drawn bars.
///
/// Bars that return to one tone or break a chord have their lowest tone, their
/// highest tone or their lowest pair moved down an octave in every cell, so the
/// figure stays the piece's own and gains a second register. Returning tones are
/// opened more often than broken chords, by three to one or by about four to three.
/// A move that would split a returning tone, leave the compass, gain a fault, leap from the top of
/// a wide cell, add or widen a leap beside a run, a mixed bar or one that moves mostly by step,
/// take the answer from a leading tone, pass the idiom's shares or crowd its leaps gives way to the
/// next; with none left the bar keeps its written form.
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
  std::vector<BarKind> kinds;
  kinds.reserve(bars);
  std::vector<bool> one_register;
  one_register.reserve(bars);
  std::vector<int> pitches;
  pitches.reserve(line.size());
  for (const MaterialNote& note : line)
    pitches.push_back(note.pitch);
  std::vector<cello::LeapCounts> leaps;
  leaps.reserve(bars);
  std::vector<int> leading_pcs;
  leading_pcs.reserve(bars);
  for (std::size_t bar = 0; bar < bars; ++bar) {
    BarPitches sounding{};
    std::copy_n(pitches.begin() + static_cast<std::ptrdiff_t>(bar * kBarSixteenths),
                sounding.size(), sounding.begin());
    kinds.push_back(cello::readBarKind(sounding));
    one_register.push_back(staysInOneRegister(kinds.back()) || movesMostlyByStep(sounding));
    leaps.push_back(cello::countLeaps(pitches, bar));
    leading_pcs.push_back(leadingPcAt(plan, line[bar * kBarSixteenths].start_tick));
  }
  // A tenth of the notes, the share of BWV 1010.
  const int most_running = static_cast<int>(bars * kBarSixteenths) / 10;
  for (std::size_t bar = 0; bar + 1 < bars; ++bar) {
    const auto first = line.begin() + static_cast<std::ptrdiff_t>(bar * kBarSixteenths);
    const std::vector<MaterialNote> written(first,
                                            first + static_cast<std::ptrdiff_t>(kBarSixteenths));
    const BarKind kind = kinds[bar];
    if (staysInOneRegister(kind))
      continue;
    const std::uint32_t factor =
        piece_factor * (kind == BarKind::kReturningTone ? returning_factor : broken_factor);
    const std::uint32_t draw =
        100 * seedChoice(seed, SeedDecision::kLinearSpread, 1000u, static_cast<std::uint32_t>(bar));
    if (draw >= factor * (kLowestOdds + kHighestOdds + kLowPairOdds))
      continue;
    const RegisterSpread drawn = draw < factor * kLowestOdds ? RegisterSpread::kLowest
                                 : draw < factor * (kLowestOdds + kHighestOdds)
                                     ? RegisterSpread::kHighest
                                     : RegisterSpread::kLowPair;
    const BarFaults before = barFaults(line, bar, plan);
    const SeamLeaps written_seams = leapsBesideOneRegister(line, bar, one_register);
    const int written_running = runningLeaps(leaps);
    const std::size_t bar_before = bar == 0 ? 0 : bar - 1;
    const int written_open = cello::openLeadingTones(pitches, leading_pcs, bar_before, bar);
    const auto write = [&](const std::vector<MaterialNote>& notes) {
      std::copy(notes.begin(), notes.end(), first);
      for (std::size_t slot = 0; slot < notes.size(); ++slot)
        pitches[bar * kBarSixteenths + slot] = notes[slot].pitch;
      for (std::size_t heard = bar_before; heard <= bar + 1; ++heard)
        leaps[heard] = cello::countLeaps(pitches, heard);
    };
    // The drawn part first, then the others: the first that keeps the line clean.
    for (const RegisterSpread spread :
         {drawn, RegisterSpread::kHighest, RegisterSpread::kLowest, RegisterSpread::kLowPair}) {
      const std::vector<MaterialNote> moved = spreadBar(written, spread);
      if (kind == BarKind::kReturningTone && splitsHeldTone(written, moved))
        continue;
      if (std::any_of(moved.begin(), moved.end(), [&](const MaterialNote& note) {
            return static_cast<int>(note.pitch) < line_floor;
          }))
        continue;
      write(moved);
      const BarFaults after = barFaults(line, bar, plan);
      const SeamLeaps seams = leapsBesideOneRegister(line, bar, one_register);
      if (after.rule <= before.rule && after.idiom <= before.idiom &&
          seams.entry <= written_seams.entry && seams.exit <= written_seams.exit &&
          !leapsFromWideCellTop(line, bar) && wideStepsWithinIdiom(line) &&
          runningLeaps(leaps) <= std::max(written_running, most_running) &&
          cello::openLeadingTones(pitches, leading_pcs, bar_before, bar) <= written_open &&
          cello::alternationWithinIdiom(leaps, bar_before, bar + 1))
        break;
      write(written);
    }
  }
}

}  // namespace

// ---------------------------------------------------------------------------
// CelloPrelude (BWV1007 Prelude style): a single monophonic running line laid
// out one bar at a time.
//
// The builder is a pure function of (seed, indices): no RNG state, deterministic per
// (seed, mode, character, bars). It extends the proven CelloPrelude layout to
// an arbitrary snapped length (8..128 bars), shaping figure density / register
// / cadence from the ResolvedRequest arc.
//
// Progression: one chord per bar from buildCadencedProgression (4-bar blocks
// cycling the diatonic catalog, V -> I close). Each bar is sixteen 16th notes
// (group_size = 4 -> four implicit cells per bar): two half-bar figures hung on
// one anchor, which rotates through the members of the bar's chord. The figures
// are the piece's own (cello::PieceFigures): runs, returning tones, broken chords
// and mixtures in the proportions the piece drew, some of them heard again. No
// written figure leaps wider than an octave; the wider leaps come from
// spreadRegister, which opens finished bars into two registers.
//
// The validator reconstructs two implicit voices from the cell (per-beat) min
// (bass stream) and max (top stream), so every candidate bar is judged on those
// streams as well as on its own steps. A bar no figure can fill cleanly falls
// back to a small oscillation around the anchor, whose streams stand still.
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
  cello::PieceFigures figures(req.seed, req.character);
  // Every figuration bar emitted so far, in order.
  std::vector<BarPitches> stated_bars;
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

    // Effective density tier after the character density bias (clamped 0..3).
    int tier = static_cast<int>(arc.density_tier) + profile.density_bias;
    tier = std::max(0, std::min(3, tier));
    // The fallback oscillation climbs `reach` degrees: a fourth at odds of three in
    // four near the climax and one in four at the calm tiers, a third otherwise.
    const int reach = seedChoice(req.seed, SeedDecision::kLinearReach, 4u,
                                 static_cast<std::uint32_t>(bar)) < (tier >= 2 ? 3u : 1u)
                          ? 3
                          : 2;

    const ChordSpec& chord = chords[static_cast<std::size_t>(bar)];
    const bool harmonic =
        (mode == Mode::Minor) && (chord.root_pc == 7);  // V wants the leading tone.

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
    // above the previous anchor. Climbing tones are tried last, lowest first.
    const auto climb = [&](int tone) {
      const int cand = cand_anchors[tone];
      return cand > window_lo + 12 && cand > prev_anchor ? cand - prev_anchor : 0;
    };
    std::array<int, 3> anchor_order{};
    for (int turn = 0; turn < 3; ++turn)
      anchor_order[static_cast<std::size_t>(turn)] = (anchor_turn + turn) % 3;
    std::stable_sort(anchor_order.begin(), anchor_order.end(),
                     [&](int lhs, int rhs) { return climb(lhs) < climb(rhs); });
    const std::array<int, 3> anchors = {cand_anchors[anchor_order[0]],
                                        cand_anchors[anchor_order[1]],
                                        cand_anchors[anchor_order[2]]};
    // Forward-seam pitches into the cadential landing, set only for the final
    // figuration bar's candidate under test (< 0 skips the seam check).
    int landing_lo = -1;  // the landing leading tone (implicit bass of the trill).
    int landing_hi = -1;  // the landing tonic (implicit top of the trill).

    static constexpr int kCellShapes[3][4] = {
        {0, 1, -1, 1},   // rising arc: anchor, +1, reach, +1 (-1 marks reach).
        {0, -1, 1, -1},  // fold-back: anchor, reach, +1, reach.
        {0, 1, 0, -1},   // under-then-over: anchor, +1, anchor, reach.
    };
    // The fallback figure: four small there-and-back cells around the anchor. The shapes
    // share one tone set, so the implicit streams stand still while the cells differ.
    const auto oscillation_at = [&](int anchor, int cell_reach, int phase) {
      BarPitches p{};
      for (int cell = 0; cell < 4; ++cell) {
        const int* shape = kCellShapes[(phase + cell) % 3];
        for (int idx = 0; idx < 4; ++idx) {
          const int degree = shape[idx] < 0 ? cell_reach : shape[idx];
          p[static_cast<std::size_t>(cell * 4 + idx)] = walk(anchor, degree, harmonic);
        }
      }
      return p;
    };
    // Weighted faults of the bar's steps, its opening seam and (final figuration bar) the
    // steps into both the written leading tone and the trill's opening note. Forbidden
    // leaps and leaps wider than kMaxLineLeap outweigh any number of repeated notes.
    const auto note_faults = [&](const BarPitches& p) {
      constexpr int kLeapFault = kNotesPerBar + 1;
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
          faults += kLeapFault;
        }
        faults += to == from ? 1 : 0;
      }
      if (landing_lo >= 0) {
        const Tick to_tick = bar_tick + kTicksPerBar;
        for (const int landing : {landing_hi - 1, landing_lo}) {
          if (std::abs(landing - p[15]) > kMaxLineLeap ||
              rule_helpers::isForbiddenMelodicLeap(static_cast<std::uint8_t>(p[15]),
                                                   static_cast<std::uint8_t>(landing), out.harmony,
                                                   to_tick - kSix, to_tick)) {
            faults += kLeapFault;
          }
        }
        // An octave onto the held leading tone ranks behind every other approach.
        if (std::abs(p[15] - (landing_hi - 1)) == 12)
          faults += kLeapFault;
      }
      return faults;
    };
    // Vet a candidate bar exactly the way the validator's implicit-voice rules
    // read it: per-cell min/max streams, adjacent-cell forbidden leaps
    // (including the seam from the previous bar's last cell), implicit parallel
    // perfects, and the solo compass -- for the cadential landing too, whose
    // trill spans the lower turn note (tonic - 3) up to the tonic.
    const auto cells_safe = [&](const BarPitches& p) {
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
    // Whether the piece has already stated this bar. Two repeats stay fresh, as
    // the idiom keeps them: an echo of the bar just heard, and the opening bar
    // returning among the last four figuration bars.
    const auto already_stated = [&](const BarPitches& p) {
      for (std::size_t idx = 0; idx < stated_bars.size(); ++idx) {
        const bool echo = idx + 1 == stated_bars.size();
        const bool reprise = idx == 0 && bar >= bars - 6;
        if (stated_bars[idx] == p && !echo && !reprise)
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
    const auto aim_landing = [&](int anchor) {
      if (final_figuration_bar) {
        landing_hi = landingTonicFor(anchor);
        landing_lo = landing_hi - (opens_on_turn ? 3 : 1);
      }
    };
    const auto judge = [&](const BarPitches& candidate, int anchor) {
      aim_landing(anchor);
      if (!cells_safe(candidate) || note_faults(candidate) != 0)
        return BarVerdict::kRefused;
      return already_stated(candidate) ? BarVerdict::kStated : BarVerdict::kFresh;
    };
    const int leading_pc = leadingPcAt(out.harmony, static_cast<Tick>(bar) * kTicksPerBar);
    const cello::BarFrame frame = {anchors,       chord,     mode,      line_floor,
                                   window_lo - 2, prev_last, leading_pc};
    std::optional<cello::ChosenBar> chosen = figures.choose(frame, judge);
    if (!chosen) {
      // The oscillation with the fewest faults, a fresh one before one already stated.
      const int osc_turn = static_cast<int>(
          (seedChoice(req.seed, SeedDecision::kLinearCellPhase, 3u) +
           static_cast<std::uint32_t>(req.character) + static_cast<std::uint32_t>(bar)) %
          3u);
      chosen = {oscillation_at(anchors[0], reach, osc_turn), anchors[0]};
      int least = std::numeric_limits<int>::max();
      for (int turn = 0; turn < 6; ++turn) {
        const int anchor = anchors[static_cast<std::size_t>(turn % 3)];
        const int hung = turn < 3 ? anchor : cello::anchorTowardLine(anchor, prev_last);
        aim_landing(anchor);
        for (int shape = 0; shape < 6; ++shape) {
          const BarPitches candidate =
              oscillation_at(hung, shape < 3 ? reach : 5 - reach, (osc_turn + shape) % 3);
          if (!cells_safe(candidate))
            continue;
          const int cost = 2 * note_faults(candidate) + (already_stated(candidate) ? 1 : 0);
          if (cost < least) {
            least = cost;
            chosen = {candidate, anchor};
          }
        }
      }
    }
    const BarPitches& pitches = chosen->pitches;
    figures.append(prev_last, pitches, leading_pc);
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
    prev_anchor = chosen->anchor;  // voice-lead the next bar from this bar's anchor.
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
    out.aimed_trill_ticks.push_back(static_cast<Tick>(bars - 2) * kTicksPerBar);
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
