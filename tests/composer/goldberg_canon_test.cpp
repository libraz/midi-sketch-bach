// Goldberg full 30-variation set with canons. These tests cover the
// canon-extended buildGoldbergVariationsForm builder (form_cantus.cpp), which
// realizes a BWV988-style aria + N variations (+ da capo) with every third
// variation (3, 6, ..., 27) a canon at a rising imitation interval, the final
// variation (30) a two-tune Quodlibet, and a three-voice layout
// (V0 principal / V1 canon follower / V2 immutable ground) strictly ordered by
// register.
//
// Canon correctness is guaranteed by construction and asserted STRUCTURALLY
// (the comes is the diatonic transposition of the dux, delayed one bar and
// truncated at the block end). There is no canon identity provenance bit with
// dedicated Goldberg carrier provenance.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "composer/aria_bass_relief.h"
#include "composer/composer.h"
#include "composer/figuration.h"
#include "composer/form_builders.h"
#include "composer/form_director.h"
#include "composer/rule_helpers.h"
#include "composer/texture_helpers.h"
#include "composer/validator.h"
#include "core/basic_types.h"
#include "declared_suspension_test_util.h"

namespace bach::composer {
namespace {

constexpr RuleIdMask bit(RuleBit b) {
  return ruleBitMask(b);
}

HarnessFixture build(bool minor, std::uint16_t target_bars, std::uint32_t seed) {
  ComposeRequest req;
  req.form = FormType::GoldbergVariations;
  req.is_minor = minor;
  req.character = SubjectCharacter::Severe;
  req.target_bars = target_bars;
  req.seed = seed;
  HarnessFixture fx;
  EXPECT_EQ(buildFormFixture(req, &fx), FormDirectorStatus::Ok);
  return fx;
}

constexpr std::array<std::uint32_t, 4> kSeeds = {{1, 5, 42, 99}};

// Whether a pitch belongs to the key: the major scale, or in minor the natural
// minor with the raised sixth and seventh the dominant spells.
bool inKey(int pitch, detail::Mode mode) {
  const int pcl = pitch % 12;
  if (mode == detail::Mode::Major)
    return detail::inScale(pitch, mode);
  return detail::inScale(pitch, mode) || pcl == 9 || pcl == 11;
}

// The harmony the plan declares at a tick, as the spelling helpers read it.
detail::ChordSpec chordAt(const HarmonicPlan& plan, Tick tick) {
  const ChordEvent* active = &plan.chords.front();
  for (const ChordEvent& chord : plan.chords) {
    if (chord.start_tick <= tick)
      active = &chord;
  }
  return {active->root_pc, active->quality == ChordQuality::Minor};
}

// Block index of the b-th 4-bar block (0 = aria).
constexpr int kCycleBars = 4;
Tick blockStart(int blk) {
  return static_cast<Tick>(blk * kCycleBars) * kTicksPerBar;
}

bool isCanonBlock(std::size_t blk, std::size_t num_blocks) {
  return blk >= 1 && blk + 1 < num_blocks &&
         goldbergVariationKind(blk - 1) == GoldbergVariationKind::Canon;
}

// The aria's half-note layout as the da capo restates it. The coda's dominant
// may take the closing beat of the penultimate bar, so that beat's split-off
// quarter is not part of the layout.
std::vector<MaterialNote> halfNoteLayout(const std::vector<MaterialNote>& notes) {
  std::vector<MaterialNote> layout;
  for (const MaterialNote& note : notes) {
    if (note.start_tick % (kTicksPerBeat * 2) == 0)
      layout.push_back(note);
  }
  return layout;
}

// The soggetto states six notes in each bar; the comes enters one bar late.
constexpr std::size_t kDuxAttacks = 24;
constexpr std::size_t kComesAttacks = 18;

std::vector<MaterialNote> noteValues(const std::vector<const MaterialNote*>& line) {
  std::vector<MaterialNote> notes;
  for (const MaterialNote* note : line)
    notes.push_back(*note);
  return notes;
}

// The attacks the soggetto states in `line`: its notes, and one more for every strong beat a
// note is tied over, since no tone of the soggetto itself passes a strong beat.
std::size_t statedAttacks(const std::vector<MaterialNote>& line) {
  constexpr Tick kHalfBar = kTicksPerBar / 2;
  std::size_t attacks = line.size();
  for (const MaterialNote& note : line)
    attacks += (note.start_tick + note.duration - 1) / kHalfBar - note.start_tick / kHalfBar;
  return attacks;
}

// N = 128 (the cap) yields exactly aria + 30 variations + da capo = 32 blocks,
// 4 + 120 + 4 bars. The canons sit at variations 3, 6, ..., 27; variation 30 is
// the figuration peak.
// --- Full-set structure -----------------------------------------------------

TEST(GoldbergCanon, FullSetIsThirtyTwoBlocksWithCanonsAtEveryThird) {
  for (bool minor : {false, true}) {
    const HarnessFixture fx = build(minor, 128, 1);
    const auto& blocks = fx.material.goldberg_variations;
    // 128 / 4 = 32 blocks: aria (block 0) + 30 variations (blocks 1..30) + da
    // capo (block 31).
    ASSERT_EQ(blocks.size(), 32u) << "minor=" << minor;

    // Aria and da capo are the m=2 layout (8 half notes, density 0).
    EXPECT_EQ(blocks.front().notes.size(), 8u);
    EXPECT_EQ(blocks.front().density_level, 0);
    EXPECT_EQ(halfNoteLayout(blocks.back().notes).size(), 8u);
    EXPECT_EQ(blocks.back().density_level, 0);
    EXPECT_TRUE(fx.material.passacaglia_ground.empty());
    EXPECT_TRUE(fx.material.passacaglia_variations.empty());
    EXPECT_TRUE(fx.material.trio_voices.empty());
    // The aria bass is declared as one line covering every bar but the terminal
    // coda's, so it holds at least the four-bar cycle's worth of tones.
    ASSERT_GE(fx.material.goldberg_aria_bass.size(), 32u);

    // Variation v (1-based) == block v. v % 3 == 0 && v < 30 is a canon.
    for (int v = 1; v <= 30; ++v) {
      const GoldbergVariationKind kind = goldbergVariationKind(static_cast<std::size_t>(v - 1));
      if (v % 3 == 0 && v < 30) {
        EXPECT_EQ(kind, GoldbergVariationKind::Canon) << "variation " << v;
      } else if (v == 30) {
        EXPECT_EQ(kind, GoldbergVariationKind::Quodlibet);
      } else {
        EXPECT_EQ(kind, GoldbergVariationKind::Figuration) << "variation " << v;
      }
    }
  }
}

TEST(GoldbergCanon, DaCapoRestatesAriaUntilItsExplicitTerminalCoda) {
  const HarnessFixture fx = build(false, 128, 1);
  const auto& aria = fx.material.goldberg_variations.front().notes;
  const std::vector<MaterialNote> da_capo =
      halfNoteLayout(fx.material.goldberg_variations.back().notes);
  ASSERT_EQ(aria.size(), da_capo.size());
  const Tick shift = blockStart(31);
  const Tick approach = blockStart(32) - kTicksPerBar - kTicksPerBeat;
  ASSERT_GE(aria.size(), 2u);
  for (std::size_t i = 0; i + 2 < aria.size(); ++i) {
    EXPECT_EQ(da_capo[i].pitch, aria[i].pitch);
    if (da_capo[i].start_tick + da_capo[i].duration != approach)
      EXPECT_EQ(da_capo[i].duration, aria[i].duration);
    EXPECT_EQ(da_capo[i].start_tick, aria[i].start_tick + shift);
  }
  // The da capo retains the aria's m=2 rhythm, but its final bar is the
  // explicit terminal coda: dominant G resolves to tonic C rather than
  // repeating a ground that may end on V or vi.
  EXPECT_EQ(da_capo[aria.size() - 2].start_tick, aria[aria.size() - 2].start_tick + shift);
  EXPECT_EQ(da_capo.back().start_tick, aria.back().start_tick + shift);
  EXPECT_EQ(da_capo[aria.size() - 2].pitch % 12, 7);
  EXPECT_EQ(da_capo.back().pitch % 12, 0);
  // A split-off closing beat sounds a tone of the coda's dominant.
  for (const MaterialNote& note : fx.material.goldberg_variations.back().notes) {
    if (note.start_tick % (kTicksPerBeat * 2) == 0)
      continue;
    EXPECT_EQ(note.start_tick, approach);
    EXPECT_TRUE(note.pitch % 12 == 7 || note.pitch % 12 == 11 || note.pitch % 12 == 2)
        << static_cast<int>(note.pitch);
  }
}

TEST(GoldbergCanon, AriaBassMutationFailsDedicatedImmutableRule) {
  const HarnessFixture fx = build(false, 128, 1);
  ComposeResult result = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
  bool mutated = false;
  for (std::size_t i = 0; i < result.notes.size(); ++i) {
    if (result.provenance[i].satisfied_rules & bit(RuleBit::GoldbergBassReplayed)) {
      ++result.notes[i].pitch;
      mutated = true;
      break;
    }
  }
  ASSERT_TRUE(mutated);
  const ValidationReport report =
      Validator{}.validate(result.notes, result.provenance, fx.harmony, fx.material);
  bool found = false;
  for (const auto& failure : report.failures)
    found = found || failure.rule_id == "goldberg_aria_bass_immutable";
  EXPECT_TRUE(found);
}

TEST(GoldbergCanon, MissingAriaBassCarrierFailsClosed) {
  const HarnessFixture fx = build(false, 128, 1);
  std::vector<NoteEvent> notes;
  std::vector<NoteProvenance> provenance;
  const ValidationReport report = Validator{}.validate(notes, provenance, fx.harmony, fx.material);
  bool found = false;
  for (const auto& failure : report.failures)
    found = found || failure.rule_id == "goldberg_aria_bass_immutable";
  EXPECT_TRUE(found);
}

// Variation 30 is the densest figuration tier (design secondary peak), distinct
// from the arc climax block.
TEST(GoldbergCanon, Variation30IsQuodlibetPeak) {
  const HarnessFixture fx = build(false, 128, 1);
  const auto& blocks = fx.material.goldberg_variations;
  ASSERT_EQ(blocks.size(), 32u);
  EXPECT_EQ(goldbergVariationKind(29), GoldbergVariationKind::Quodlibet);
  // Block 30 combines dense principal figuration with a middle-register tune.
  const auto& v30 = blocks[30];
  EXPECT_EQ(v30.density_level, 2) << "variation 30 must be the densest figuration tier";
  // 4 bars x 4 beats x 4 sixteenths = 64 notes.
  EXPECT_EQ(v30.notes.size(), 64u);
  std::size_t inner_notes = 0;
  for (const auto& note : fx.material.goldberg_inner_voice) {
    if (note.start_tick >= blockStart(30) && note.start_tick < blockStart(31))
      ++inner_notes;
  }
  EXPECT_EQ(inner_notes, 16u);
}

TEST(GoldbergCanon, ArcDensityIncludesQuarterEighthAndSixteenthFiguration) {
  const HarnessFixture fx = build(false, 128, 1);
  bool found_quarters = false;
  bool found_eighths = false;
  bool found_sixteenths = false;
  for (int v = 1; v <= 30; ++v) {
    if (goldbergVariationKind(static_cast<std::size_t>(v - 1)) == GoldbergVariationKind::Canon)
      continue;
    const auto& notes = fx.material.goldberg_variations[static_cast<std::size_t>(v)].notes;
    ASSERT_FALSE(notes.empty()) << "variation " << v;
    found_quarters = found_quarters || notes.front().duration == kTicksPerBeat;
    found_eighths = found_eighths || notes.front().duration == kTicksPerBeat / 2;
    found_sixteenths = found_sixteenths || notes.front().duration == kTicksPerBeat / 4;
  }
  EXPECT_TRUE(found_quarters);
  EXPECT_TRUE(found_eighths);
  EXPECT_TRUE(found_sixteenths);
}

// Full set validates cleanly and is deterministic across the seed x mode matrix.
TEST(GoldbergCanon, FullSetValidatesCleanAndDeterministic) {
  for (bool minor : {false, true}) {
    for (std::uint32_t seed : kSeeds) {
      const HarnessFixture a = build(minor, 128, seed);
      const HarnessFixture b = build(minor, 128, seed);
      const ComposeResult ra = Composer{}.run(a.material, a.harmony, a.voice_plan);
      const ComposeResult rb = Composer{}.run(b.material, b.harmony, b.voice_plan);
      EXPECT_EQ(ra.validation.status, ValidationStatus::Ok)
          << "minor=" << minor << " seed=" << seed << " first="
          << (ra.validation.failures.empty() ? "" : ra.validation.failures.front().rule_id);
      EXPECT_TRUE(ra.validation.failures.empty());
      ASSERT_EQ(ra.notes.size(), rb.notes.size()) << "minor=" << minor << " seed=" << seed;
      for (std::size_t i = 0; i < ra.notes.size(); ++i) {
        EXPECT_EQ(ra.notes[i].pitch, rb.notes[i].pitch) << "note " << i;
        EXPECT_EQ(ra.notes[i].start_tick, rb.notes[i].start_tick) << "note " << i;
        EXPECT_EQ(ra.notes[i].duration, rb.notes[i].duration) << "note " << i;
        EXPECT_EQ(ra.notes[i].voice, rb.notes[i].voice) << "note " << i;
      }
    }
  }
}

// --- Canon structural assertions --------------------------------------------

// For every canon variation, the comes is the diatonic transposition of the dux
// by the canon's interval -- the same letter distance on every note, each note
// inflected as its own bar's harmony spells the key -- delayed exactly one bar
// and truncated at the block end, and every note of both lines is in the key.
// Canons through the fourth imitate below; fifth-and-wider canons imitate above.
TEST(GoldbergCanon, ComesIsTheDiatonicTranspositionDelayedAndTruncated) {
  for (bool minor : {false, true}) {
    for (std::uint32_t seed : kSeeds) {
      const detail::Mode mode = minor ? detail::Mode::Minor : detail::Mode::Major;
      const HarnessFixture fx = build(minor, 128, seed);
      const auto& blocks = fx.material.goldberg_variations;
      ASSERT_EQ(blocks.size(), 32u);
      const auto& inner = fx.material.goldberg_inner_voice;
      ASSERT_FALSE(inner.empty()) << "minor=" << minor;

      for (int v = 3; v < 30; v += 3) {
        const int blk = v;  // block index == variation number.
        const auto& principal = blocks[static_cast<std::size_t>(blk)].notes;
        const int canon_number = v / 3;
        const int imitation_degrees = canon_number - 1;
        const bool imitate_above = imitation_degrees >= 4;
        const Tick block_end = blockStart(blk + 1);

        std::vector<const MaterialNote*> block_inner;
        for (const auto& note : inner) {
          if (note.start_tick >= blockStart(blk) && note.start_tick < block_end)
            block_inner.push_back(&note);
        }
        const std::vector<const MaterialNote*>* dux = nullptr;
        const std::vector<const MaterialNote*>* comes = nullptr;
        std::vector<const MaterialNote*> block_principal;
        for (const auto& note : principal)
          block_principal.push_back(&note);
        if (imitate_above) {
          dux = &block_inner;
          comes = &block_principal;
        } else {
          dux = &block_principal;
          comes = &block_inner;
        }
        ASSERT_EQ(statedAttacks(noteValues(*dux)), kDuxAttacks)
            << "variation " << v << " dux note count";
        ASSERT_EQ(statedAttacks(noteValues(*comes)), kComesAttacks)
            << "variation " << v << " comes note count";
        EXPECT_GE(comes->front()->start_tick, blockStart(blk) + kTicksPerBar)
            << "variation " << v << " comes must start one bar late";

        // Letters between the lines: the interval plus one octave up, or two down.
        const int expected_letters = imitation_degrees + (imitate_above ? 7 : -14);
        for (const auto* line : {dux, comes}) {
          for (const MaterialNote* note : *line) {
            EXPECT_TRUE(inKey(note->pitch, mode))
                << "seed " << seed << " variation " << v << " pitch "
                << static_cast<int>(note->pitch) << " is outside the key";
          }
        }
        for (std::size_t k = 0; k < comes->size(); ++k) {
          const MaterialNote& ld = *(*dux)[k];
          const MaterialNote& fo = *(*comes)[k];
          // Delay: exactly one bar.
          EXPECT_EQ(fo.start_tick, ld.start_tick + kTicksPerBar)
              << "variation " << v << " note " << k << " onset delay";
          EXPECT_EQ(fo.duration, ld.duration) << "variation " << v << " note " << k << " duration";
          EXPECT_EQ(
              detail::diatonicLetter(fo.pitch, 0, mode) - detail::diatonicLetter(ld.pitch, 0, mode),
              expected_letters)
              << "seed " << seed << " variation " << v << " note " << k << " diatonic interval";
          const detail::ChordSpec harmony = chordAt(fx.harmony, fo.start_tick);
          EXPECT_TRUE(
              detail::inSpelledScale(fo.pitch, 0, mode, detail::chordPcMaskInKey(harmony, 0, mode)))
              << "seed " << seed << " variation " << v << " note " << k
              << " is not spelled for its own bar's harmony";
          if (imitate_above)
            EXPECT_GT(fo.pitch, ld.pitch) << "variation " << v << " comes must be above";
          else
            EXPECT_LT(fo.pitch, ld.pitch) << "variation " << v << " comes must be below";
        }
      }
    }
  }
}

// A tie replaces an attack the soggetto would strike again, in the leader and one bar later in the
// answer. It stands only where one of the two is a suspension that holds as composed, and no tone
// tied in the other is a dissonance.
TEST(GoldbergCanon, TiedTonesComeInPairsAroundADeclaredSuspension) {
  std::size_t declared = 0;
  for (bool minor : {false, true}) {
    for (std::uint32_t seed : kSeeds) {
      const HarnessFixture fx = build(minor, 128, seed);
      const ComposeResult result = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
      const std::string where = "minor=" + std::to_string(minor) + " seed=" + std::to_string(seed);
      EXPECT_TRUE(result.validation.failures.empty()) << where;
      const std::vector<SuspensionPattern>& patterns = fx.material.suspension_patterns;
      EXPECT_EQ(test::holdingSuspensions(fx.harmony, result.notes, patterns).size(),
                patterns.size())
          << where;
      // A free block between the canons holds single tones; they have no answer to pair with.
      std::vector<SuspensionPattern> canonic;
      std::copy_if(patterns.begin(), patterns.end(), std::back_inserter(canonic),
                   [&](const SuspensionPattern& pattern) {
                     return isCanonBlock(
                         static_cast<std::size_t>(pattern.suspension_tick / blockStart(1)),
                         fx.material.goldberg_variations.size());
                   });
      declared += canonic.size();

      const VoiceOnsetIndex sounding(result.notes);
      std::set<std::pair<int, Tick>> tied;
      for (int v = 3; v < 30; v += 3) {
        const std::vector<MaterialNote>& principal =
            fx.material.goldberg_variations[static_cast<std::size_t>(v)].notes;
        for (int voice : {0, 1}) {
          for (const MaterialNote& note :
               voice == 0 ? principal : fx.material.goldberg_inner_voice) {
            if (note.start_tick < blockStart(v) || note.start_tick >= blockStart(v + 1))
              continue;
            // The cell's own tones never pass a strong beat.
            const Tick strong = (note.start_tick / (kTicksPerBeat * 2) + 1) * kTicksPerBeat * 2;
            if (note.start_tick + note.duration > strong)
              tied.insert({voice, strong});
          }
        }
      }
      for (const SuspensionPattern& pattern : canonic) {
        EXPECT_EQ(tied.count({static_cast<int>(pattern.voice), pattern.suspension_tick}), 1u)
            << where << " tick " << pattern.suspension_tick;
      }
      for (const auto& [voice, tick] : tied) {
        const int canon = static_cast<int>(tick / blockStart(1)) / 3;
        const int leader = canon >= 5 ? 1 : 0;
        const Tick partner_tick = voice == leader ? tick + kTicksPerBar : tick - kTicksPerBar;
        const std::string at =
            where + " voice " + std::to_string(voice) + " tick " + std::to_string(tick);
        EXPECT_EQ(tied.count({1 - voice, partner_tick}), 1u) << at << " has no partner";
        const auto declares = [&](int held, Tick when) {
          return std::any_of(patterns.begin(), patterns.end(), [&](const SuspensionPattern& entry) {
            return static_cast<int>(entry.voice) == held && entry.suspension_tick == when;
          });
        };
        EXPECT_TRUE(declares(voice, tick) || declares(1 - voice, partner_tick)) << at;
        if (declares(voice, tick))
          continue;
        const int bass = sounding.pitchAt(2, tick);
        const int held = sounding.pitchAt(static_cast<VoiceId>(voice), tick);
        for (VoiceId other : {VoiceId{0}, VoiceId{1}, VoiceId{2}}) {
          const int pitch = sounding.pitchAt(other, tick);
          if (static_cast<int>(other) == voice || pitch == 0)
            continue;
          EXPECT_TRUE(rule_helpers::isBassSensitiveConsonance(static_cast<std::uint8_t>(held),
                                                              static_cast<std::uint8_t>(pitch),
                                                              static_cast<std::uint8_t>(bass)))
              << at << " against voice " << static_cast<int>(other);
        }
      }
    }
  }
  EXPECT_GT(declared, 0u);
}

// Outside the canons the declared suspensions are the tones the middle line of a free block holds
// over a bar head, each for each: a 4-3 that holds as composed and resolves by step, before the
// coda's approach, into no perfect-motion fault. A block holds one such tone at most, and the next
// free block with a middle line none.
TEST(GoldbergCanon, FreeBlocksHoldTheMiddleLineOverBarHeadsAsDeclaredFourThrees) {
  std::array<int, 2> ties{};  // major, minor
  int closing_block_ties = 0;
  int blocks_after_a_tie = 0;
  for (bool minor : {false, true}) {
    for (std::uint16_t bars : {20, 128}) {
      for (std::uint32_t seed = 1; seed <= 12; ++seed) {
        const HarnessFixture fx = build(minor, bars, seed);
        const ComposeResult result = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
        const auto& blocks = fx.material.goldberg_variations;
        const std::vector<SuspensionPattern> holding =
            test::holdingSuspensions(fx.harmony, result.notes, fx.material.suspension_patterns);
        const Tick approach = static_cast<Tick>(bars - 1) * kTicksPerBar - kTicksPerBeat;
        std::ptrdiff_t tied = 0;
        std::map<std::size_t, int> ties_of_block;
        for (const MaterialNote& note : fx.material.goldberg_inner_voice) {
          const std::size_t blk = static_cast<std::size_t>(note.start_tick / blockStart(1));
          if (!isCanonBlock(blk, blocks.size()))
            ties_of_block.try_emplace(blk, 0);
          const Tick bar_head = (note.start_tick / kTicksPerBar + 1) * kTicksPerBar;
          if (isCanonBlock(blk, blocks.size()) || note.start_tick + note.duration <= bar_head)
            continue;
          const std::string where =
              "minor=" + std::to_string(minor) + " bars=" + std::to_string(bars) +
              " seed=" + std::to_string(seed) + " tick " + std::to_string(bar_head);
          const auto held =
              std::find_if(holding.begin(), holding.end(), [&](const SuspensionPattern& pattern) {
                return pattern.voice == 1 && pattern.suspension_tick == bar_head;
              });
          if (held == holding.end()) {
            ADD_FAILURE() << where << " holds a tone no suspension declares";
            continue;
          }
          ++tied;
          ++ties_of_block[blk];
          ++ties[minor ? 1 : 0];
          closing_block_ties += blk + 1 == blocks.size() ? 1 : 0;
          EXPECT_EQ(held->type, SuspensionType::Sus4_3) << where;
          EXPECT_NE(bar_head % blockStart(1), 0u) << where;
          EXPECT_EQ(held->resolution_tick, note.start_tick + note.duration) << where;
          EXPECT_LE(held->resolution_tick - bar_head, static_cast<Tick>(kTicksPerBeat / 2))
              << where;
          EXPECT_LT(held->resolution_tick, approach) << where;
          const Tick arrival = held->resolution_tick;
          const auto& top = blocks[blk].notes;
          const auto& bass = fx.material.goldberg_aria_bass;
          EXPECT_EQ(perfectMotionRank(soundingMaterialPitch(top, arrival - 1),
                                      soundingMaterialPitch(top, arrival), held->suspension_pitch,
                                      held->resolution_pitch),
                    kMotionRankClean)
              << where << " with the top";
          EXPECT_EQ(perfectMotionRank(held->suspension_pitch, held->resolution_pitch,
                                      soundingMaterialPitch(bass, arrival - 1),
                                      soundingMaterialPitch(bass, arrival)),
                    kMotionRankClean)
              << where << " with the bass";
          const int step = held->suspension_pitch - held->resolution_pitch;
          EXPECT_TRUE(step == 1 || step == 2) << where;
        }
        int before = 0;
        for (const auto& [blk, count] : ties_of_block) {
          EXPECT_LE(count, before > 0 ? 0 : 1)
              << "minor=" << minor << " bars=" << bars << " seed=" << seed << " block " << blk;
          blocks_after_a_tie += before > 0 ? 1 : 0;
          before = count;
        }
        const auto& patterns = fx.material.suspension_patterns;
        EXPECT_EQ(std::count_if(patterns.begin(), patterns.end(),
                                [&](const SuspensionPattern& pattern) {
                                  return !isCanonBlock(static_cast<std::size_t>(
                                                           pattern.suspension_tick / blockStart(1)),
                                                       blocks.size());
                                }),
                  tied)
            << "minor=" << minor << " bars=" << bars << " seed=" << seed
            << " declares a suspension outside the canons that no middle tone is tied into";
      }
    }
  }
  RecordProperty("major_ties", ties[0]);
  RecordProperty("minor_ties", ties[1]);
  RecordProperty("closing_block_ties", closing_block_ties);
  EXPECT_GT(ties[0], 0);
  EXPECT_GT(ties[1], 0);
  EXPECT_GT(closing_block_ties, 0);
  EXPECT_GT(blocks_after_a_tie, 0);
}

TEST(GoldbergCanon, EveryCanonHasADistinctPitchSequence) {
  const HarnessFixture fx = build(false, 128, 1);
  std::set<std::vector<int>> pitch_sequences;
  for (int v = 3; v < 30; v += 3) {
    const Tick end = blockStart(v + 1);
    std::vector<int> sequence;
    for (const auto& note : fx.material.goldberg_variations[static_cast<std::size_t>(v)].notes)
      sequence.push_back(static_cast<int>(note.pitch));
    sequence.push_back(-1);  // preserve the physical voice boundary.
    for (const auto& note : fx.material.goldberg_inner_voice) {
      if (note.start_tick >= blockStart(v) && note.start_tick < end)
        sequence.push_back(static_cast<int>(note.pitch));
    }
    EXPECT_TRUE(pitch_sequences.insert(sequence).second)
        << "canon variation " << v << " duplicates an earlier pitch sequence";
  }
  EXPECT_EQ(pitch_sequences.size(), 9u);
}

// The middle voice carries the canon follower, the Quodlibet's second tune and
// the held harmony of the free variations, so the set is heard in three voices
// rather than as an outer pair with an occasional companion.
//
// It is not a wall either. It rests through the aria and its da capo -- the two
// blocks that frame the set, entering in the da capo only for the closing
// cadence -- and steps aside for the block before each imitative one, so a
// canon's pair enters against a texture that has just thinned. Both halves are
// asserted: a filled block that fell silent and a resting block that started
// sounding are each a departure from that design.
TEST(GoldbergCanon, MiddleVoiceFillsEveryBlockButTheFrameAndTheOnesThatWithdraw) {
  constexpr int kBlocks = 32;  // 128 / 4.
  constexpr int kDaCapo = 31;  // Present at >= 24 bars.
  auto isImitative = [](int blk) {
    if (blk < 1 || blk > 30)
      return false;
    return (blk % 3 == 0 && blk < 30) || blk == 30;  // Canons 3..27, Quodlibet 30.
  };
  auto expectsMiddleVoice = [&](int blk) {
    if (blk == 0 || blk == kDaCapo)
      return false;  // The aria frame keeps its own two-voice scoring.
    if (isImitative(blk))
      return true;
    return !isImitative(blk + 1);  // Withdraw before an imitative entry.
  };

  const HarnessFixture fx = build(false, 128, 1);
  const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);

  const Tick approach = blockStart(kBlocks) - kTicksPerBar - kTicksPerBeat;
  int closing = 0;
  std::array<int, kBlocks> v1_per_block{};
  for (const auto& n : r.notes) {
    if (n.voice != 1)
      continue;
    if (n.start_tick >= approach) {
      ++closing;
      continue;
    }
    const int blk = static_cast<int>(n.start_tick / (static_cast<Tick>(kCycleBars) * kTicksPerBar));
    ASSERT_GE(blk, 0);
    ASSERT_LT(blk, kBlocks);
    ++v1_per_block[static_cast<std::size_t>(blk)];
  }
  int filled = 0;
  for (int blk = 0; blk < kBlocks; ++blk) {
    const int notes = v1_per_block[static_cast<std::size_t>(blk)];
    if (expectsMiddleVoice(blk)) {
      EXPECT_GT(notes, 0) << "block " << blk << " lost its middle voice";
      ++filled;
    } else {
      EXPECT_EQ(notes, 0) << "block " << blk << " must stay in two voices";
    }
  }
  // Aria, da capo and the ten blocks that withdraw are the two-voice blocks.
  EXPECT_EQ(filled, 20);
  // The cadence: the coda's dominant, then the tonic third.
  EXPECT_EQ(closing, 2);
}

// The middle voice sounds for a clear majority of the set, at every length and
// on both modes.
//
// A three-voice texture whose middle voice rests through most of it is heard as
// two voices, so the share of the piece that voice is sounding for is the thing
// to hold, not the count of blocks that declare it. Measured as duration rather
// than note count: the middle voice holds long tones by design and would score
// well on a count while filling nothing.
TEST(GoldbergCanon, MiddleVoiceSoundsForAClearMajorityOfTheSet) {
  constexpr double kSoundingFloor = 0.50;
  for (bool minor : {false, true}) {
    for (std::uint16_t bars : {12, 20, 64, 128}) {
      for (std::uint32_t seed : kSeeds) {
        const HarnessFixture fx = build(minor, bars, seed);
        const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
        Tick sounding = 0;
        for (const auto& note : r.notes) {
          if (note.voice == 1)
            sounding += note.duration;
        }
        const Tick total = static_cast<Tick>(bars) * kTicksPerBar;
        const double share = static_cast<double>(sounding) / static_cast<double>(total);
        EXPECT_GE(share, kSoundingFloor)
            << "minor=" << minor << " bars=" << bars << " seed=" << seed
            << " middle voice sounds for only " << share << " of the set";
      }
    }
  }
}

// The immutable aria ground (V2) returns its four-bar harmonic cycle bar for bar
// until the final bar, which is deliberately replaced by the terminal tonic
// coda. The surface a return is stated on changes; the skeleton under it does
// not, so every bar head is still the ground tone of its cycle position.
TEST(GoldbergCanon, GroundReturnsItsCycleUntilTerminalCoda) {
  for (bool minor : {false, true}) {
    const HarnessFixture fx = build(minor, 128, 1);
    const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
    std::map<Tick, std::uint8_t> ground;
    for (std::size_t i = 0; i < r.notes.size(); ++i) {
      if (r.provenance[i].satisfied_rules & bit(RuleBit::GoldbergBassReplayed)) {
        ground.emplace(r.notes[i].start_tick, r.notes[i].pitch);
        EXPECT_EQ(r.notes[i].voice, 2) << "ground must be the lowest voice V2";
      }
    }
    ASSERT_FALSE(fx.material.goldberg_aria_bass.empty());
    // The aria states the cycle plainly in the first four bars, so its bar heads
    // at index (bar % 4) * 8 are the skeleton every later return comes back to.
    for (int bar = 0; bar < 127; ++bar) {
      const auto it = ground.find(static_cast<Tick>(bar) * kTicksPerBar);
      ASSERT_NE(it, ground.end()) << "bar " << bar;
      EXPECT_EQ(it->second,
                fx.material.goldberg_aria_bass[static_cast<std::size_t>(bar % 4) * 8].pitch)
          << "minor=" << minor << " bar " << bar;
    }
  }
}

// A return of the aria bass is not a byte copy of the statement four bars
// earlier: consecutive four-bar blocks are laid out on different surfaces, so
// the same cycle position comes back articulated differently.
TEST(GoldbergCanon, ConsecutiveGroundReturnsDifferInSurface) {
  const HarnessFixture fx = build(false, 128, 1);
  auto bar_signature = [&](int bar) {
    std::vector<std::array<Tick, 3>> shape;
    const Tick start = static_cast<Tick>(bar) * kTicksPerBar;
    for (const auto& note : fx.material.goldberg_aria_bass) {
      if (note.start_tick >= start && note.start_tick < start + kTicksPerBar) {
        shape.push_back({note.start_tick - start, note.duration, static_cast<Tick>(note.pitch)});
      }
    }
    return shape;
  };
  for (int bar = 0; bar + 4 < 127; bar += 4) {
    EXPECT_NE(bar_signature(bar), bar_signature(bar + 4))
        << "bars " << bar << " and " << (bar + 4) << " state the cycle identically";
  }
}

// --- Voice ordering ---------------------------------------------------------

// At every shared onset tick the voices are register-ordered V0 >= V1 >= V2, so
// the validator's voice_crossing rule -- which reads the order off the notes and
// fails an inversion -- never fires.
//
// Two voices may MEET on one pitch, and the canon design lets them rather than
// pay for the separation with a true parallel octave. At a wide canon's bar head
// the comes is pinned under the top of the keyboard and the dux above the
// arpeggiating bass, the leader band holds one representative of each chord
// tone, and no assembly of those tones -- with the soggetto's own alternation
// opened as well -- is free of both a parallel and a touch. A meeting costs a
// pair its audible independence for a single onset; a parallel octave is the
// cardinal prohibition, and the octave gate is closed for this form.
//
// Counted, not merely allowed, and the two kinds counted apart: touching the
// immutable ground is the heavier one and the design takes it last, after the
// cell's shape has been spent. A change that starts merging voices anywhere
// still fails here.
TEST(GoldbergCanon, VoicesOrderedByRegisterAndMeetRarely) {
  std::size_t upper_meetings = 0;
  std::size_t ground_meetings = 0;
  for (bool minor : {false, true}) {
    for (std::uint32_t seed : kSeeds) {
      const HarnessFixture fx = build(minor, 128, seed);
      const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
      // Group sounding pitches by onset tick per voice.
      std::map<Tick, std::array<int, 3>> sounding;  // -1 = silent.
      for (auto& kv : sounding)
        (void)kv;
      for (const auto& n : r.notes) {
        if (n.voice > 2)
          continue;
        auto& slot = sounding[n.start_tick];
        // Initialize lazily on first touch.
        if (slot[0] == 0 && slot[1] == 0 && slot[2] == 0) {
          slot = {-1, -1, -1};
        }
        slot[n.voice] = n.pitch;
      }
      for (const auto& [tick, pitches] : sounding) {
        if (pitches[0] >= 0 && pitches[1] >= 0) {
          EXPECT_GE(pitches[0], pitches[1]) << "V0<V1 at tick " << tick;
          if (pitches[0] == pitches[1])
            ++upper_meetings;
        }
        if (pitches[1] >= 0 && pitches[2] >= 0) {
          EXPECT_GE(pitches[1], pitches[2]) << "V1<V2 at tick " << tick;
          if (pitches[1] == pitches[2])
            ++ground_meetings;
        }
        if (pitches[0] >= 0 && pitches[2] >= 0)
          EXPECT_GT(pitches[0], pitches[2]) << "V0<=V2 at tick " << tick;
      }
    }
  }
  std::printf("[goldberg] meetings across the sweep: upper=%zu ground=%zu\n", upper_meetings,
              ground_meetings);
  EXPECT_LE(upper_meetings, 0u) << "the canon design started merging the upper voices";
  EXPECT_LE(ground_meetings, 2u) << "the canon design started landing on the ground";
}

// --- Mid sizes and minimum --------------------------------------------------

// N = 64: 16 blocks (aria + 14 variations + da capo). Canons at variations 3,
// 6, 9, 12 (all < 30 and divisible by 3 within the 14 variations); da capo
// present (>= 24).
TEST(GoldbergCanon, MidSizeKindsAndDaCapo) {
  const HarnessFixture fx = build(false, 64, 1);
  const auto& blocks = fx.material.goldberg_variations;
  ASSERT_EQ(blocks.size(), 16u);  // 64 / 4.
  // Da capo present: last block is the m=2 aria.
  EXPECT_EQ(halfNoteLayout(blocks.back().notes).size(), 8u);
  EXPECT_EQ(blocks.back().density_level, 0);
  // Variations 1..14 (blocks 1..14); da capo block is block 15.
  for (int v = 1; v <= 14; ++v) {
    const bool expect_canon = (v % 3 == 0 && v < 30);
    EXPECT_EQ(
        goldbergVariationKind(static_cast<std::size_t>(v - 1)) == GoldbergVariationKind::Canon,
        expect_canon)
        << "variation " << v;
  }
  // The realized canon follower exists (variations 3,6,9,12 are canons).
  EXPECT_FALSE(fx.material.goldberg_inner_voice.empty());

  const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
  EXPECT_EQ(r.validation.status, ValidationStatus::Ok)
      << (r.validation.failures.empty() ? "" : r.validation.failures.front().rule_id);
}

// N = 12 (the minimum): aria + 2 variations, no da capo (< 24), and NO canon
// (the first canon is variation 3, which does not exist for K = 2). The builder
// degrades gracefully: no trio_voices, clean validation.
TEST(GoldbergCanon, MinimumSizeHasNoCanonAndGracefulDegrade) {
  for (bool minor : {false, true}) {
    const HarnessFixture fx = build(minor, 12, 1);
    const auto& blocks = fx.material.goldberg_variations;
    ASSERT_EQ(blocks.size(), 3u);  // 12 / 4 = aria + 2 variations.
    // No da capo (< 24): the last block is a figuration variation, not the aria.
    EXPECT_GT(blocks.back().notes.size(), 8u) << "no da capo below 24 bars";
    // Variations 1 and 2 only; neither is a canon.
    EXPECT_EQ(goldbergVariationKind(0u), GoldbergVariationKind::Figuration);
    EXPECT_EQ(goldbergVariationKind(1u), GoldbergVariationKind::Figuration);
    // No canon, so nothing on the middle voice may move at a follower's pace.
    // The soggetto a canon imitates states six notes to the bar; the held
    // harmony of a free variation states at most two, and never before the aria
    // is over. Both are asserted, because the middle voice is one line carrying
    // whichever material its block calls for -- an empty line no longer says
    // "no follower here", but a line that never moves faster than the half note
    // still does.
    ASSERT_FALSE(fx.material.goldberg_inner_voice.empty()) << "minor=" << minor;
    // The closing cadence's approach beat is the coda's, not the line's pace.
    const Tick approach = blockStart(3) - kTicksPerBar - kTicksPerBeat;
    std::map<Tick, int> inner_per_bar;
    for (const auto& note : fx.material.goldberg_inner_voice) {
      EXPECT_GE(note.start_tick, blockStart(1))
          << "minor=" << minor << " the aria must keep its two voices";
      if (note.start_tick != approach)
        ++inner_per_bar[note.start_tick / kTicksPerBar];
    }
    for (const auto& [bar, count] : inner_per_bar) {
      EXPECT_LE(count, 2) << "minor=" << minor << " bar " << bar
                          << " states the middle voice at a canon follower's pace";
    }

    const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
    EXPECT_EQ(r.validation.status, ValidationStatus::Ok)
        << "minor=" << minor << " first="
        << (r.validation.failures.empty() ? "" : r.validation.failures.front().rule_id);
    EXPECT_TRUE(r.validation.failures.empty());
  }
}

// Below the da capo threshold the last variation carries the closing cadence
// over the coda bass. An imitative block cannot take it -- its comes would have
// to follow the dux into the cadence bar -- so a set whose third variation is
// also its last ends on a free variation, and every length that snaps to 16
// bars composes clean.
TEST(GoldbergCanon, SetWithoutDaCapoEndsOnAFreeVariation) {
  for (bool minor : {false, true}) {
    for (std::uint16_t bars : {14, 15, 16, 17}) {
      for (std::uint32_t seed = 1; seed <= 5; ++seed) {
        for (SubjectCharacter character : {SubjectCharacter::Severe, SubjectCharacter::Playful,
                                           SubjectCharacter::Noble, SubjectCharacter::Restless}) {
          ComposeRequest req;
          req.form = FormType::GoldbergVariations;
          req.is_minor = minor;
          req.character = character;
          req.target_bars = bars;
          req.seed = seed;
          HarnessFixture fx;
          ASSERT_EQ(buildFormFixture(req, &fx), FormDirectorStatus::Ok);
          const auto& blocks = fx.material.goldberg_variations;
          ASSERT_EQ(blocks.size(), 4u);
          // The last block's middle voice holds harmony at no more than two
          // tones to the bar; a canon follower would state six.
          const Tick approach = blockStart(4) - kTicksPerBar - kTicksPerBeat;
          std::map<Tick, int> inner_per_bar;
          for (const auto& note : fx.material.goldberg_inner_voice) {
            if (note.start_tick >= blockStart(3) && note.start_tick != approach)
              ++inner_per_bar[note.start_tick / kTicksPerBar];
          }
          for (const auto& [bar, count] : inner_per_bar) {
            EXPECT_LE(count, 2) << "minor=" << minor << " bars " << bars << " seed " << seed
                                << " bar " << bar << " states a canon follower in the last block";
          }
          const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
          EXPECT_TRUE(r.validation.failures.empty())
              << "minor=" << minor << " bars " << bars << " seed " << seed << " first="
              << (r.validation.failures.empty() ? "" : r.validation.failures.front().rule_id);
        }
      }
    }
  }
}

// Where the third variation is not the last, it stays a strict canon: at 20
// bars the comes is the dux delayed one bar in every note it states.
TEST(GoldbergCanon, CanonBeforeAFinalFreeVariationKeepsItsComes) {
  for (bool minor : {false, true}) {
    const detail::Mode mode = minor ? detail::Mode::Minor : detail::Mode::Major;
    const HarnessFixture fx = build(minor, 20, 1);
    ASSERT_EQ(fx.material.goldberg_variations.size(), 5u);
    const auto& dux = fx.material.goldberg_variations[3].notes;  // Unison canon: V0 leads.
    std::vector<MaterialNote> comes;
    for (const auto& note : fx.material.goldberg_inner_voice) {
      if (note.start_tick >= blockStart(3) && note.start_tick < blockStart(4))
        comes.push_back(note);
    }
    ASSERT_EQ(statedAttacks(dux), kDuxAttacks);
    ASSERT_EQ(statedAttacks(comes), kComesAttacks);
    for (std::size_t idx = 0; idx < comes.size(); ++idx) {
      EXPECT_EQ(comes[idx].start_tick, dux[idx].start_tick + kTicksPerBar) << "note " << idx;
      EXPECT_EQ(comes[idx].duration, dux[idx].duration) << "note " << idx;
      EXPECT_EQ(detail::diatonicLetter(dux[idx].pitch, 0, mode) -
                    detail::diatonicLetter(comes[idx].pitch, 0, mode),
                14)
          << "minor=" << minor << " note " << idx << " unison canon two octaves below";
    }
  }
}

// The variation in the last slot before the cadence or the da capo runs its
// figuration over the aria bass's arpeggio; at every length the relief leaves
// no true parallel there, so these requests compose instead of being refused.
TEST(GoldbergCanon, LastVariationBeforeTheCloseComposesClean) {
  for (std::uint16_t bars : {12, 28, 100}) {
    for (std::uint32_t seed : {1u, 3u}) {
      const HarnessFixture fx = build(/*minor=*/true, bars, seed);
      const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
      EXPECT_TRUE(r.validation.failures.empty())
          << "bars " << bars << " seed " << seed << " first="
          << (r.validation.failures.empty() ? "" : r.validation.failures.front().rule_id);
    }
  }
}

// --- Contour departures ------------------------------------------------------

constexpr std::array<SubjectCharacter, 4> kCharacters = {
    {SubjectCharacter::Severe, SubjectCharacter::Playful, SubjectCharacter::Noble,
     SubjectCharacter::Restless}};

HarnessFixture buildFor(SubjectCharacter character, bool minor, std::uint32_t seed,
                        std::uint16_t target_bars = 0) {
  ComposeRequest req;
  req.form = FormType::GoldbergVariations;
  req.is_minor = minor;
  req.character = character;
  req.seed = seed;
  req.target_bars = target_bars;
  HarnessFixture fx;
  EXPECT_EQ(buildFormFixture(req, &fx), FormDirectorStatus::Ok);
  return fx;
}

// The pitches of each bar of a line, in tick order.
std::vector<std::vector<int>> pitchesByBar(const std::vector<MaterialNote>& notes) {
  std::vector<std::vector<int>> bars;
  for (const MaterialNote& note : notes) {
    const std::size_t bar = static_cast<std::size_t>(note.start_tick / kTicksPerBar);
    if (bars.size() <= bar)
      bars.resize(bar + 1);
    bars[bar].push_back(static_cast<int>(note.pitch));
  }
  return bars;
}

// A bar's pitch order free of its chord and its rhythm: each tone as its rank
// among the bar's distinct pitches, with a re-articulated tone counted once.
std::vector<int> rankContour(const std::vector<int>& pitches) {
  std::vector<int> distinct = pitches;
  std::sort(distinct.begin(), distinct.end());
  distinct.erase(std::unique(distinct.begin(), distinct.end()), distinct.end());
  std::vector<int> contour;
  for (const int pitch : pitches) {
    const int rank = static_cast<int>(std::lower_bound(distinct.begin(), distinct.end(), pitch) -
                                      distinct.begin());
    if (contour.empty() || contour.back() != rank)
      contour.push_back(rank);
  }
  return contour;
}

// The aria bass as each block's contour states it, before any bar gives up a leading tone. The
// tonic bar of a block never strikes one, so its order and rhythm are read there and set on the
// other three grounds.
std::vector<MaterialNote> statedAriaBass(const HarnessFixture& fx, detail::Mode mode) {
  const std::vector<MaterialNote>& bass = fx.material.goldberg_aria_bass;
  std::vector<MaterialNote> stated = bass;
  std::map<Tick, std::vector<std::size_t>> notes_of_bar;
  for (std::size_t idx = 0; idx < bass.size(); ++idx)
    notes_of_bar[bass[idx].start_tick / kTicksPerBar].push_back(idx);
  for (const auto& [bar, notes] : notes_of_bar) {
    const std::vector<std::size_t>& tonic = notes_of_bar[bar - bar % kCycleBars];
    const int root = bass[notes.front()].pitch;
    const int tonic_root = bass[tonic.front()].pitch;
    const detail::ChordSpec chord = chordAt(fx.harmony, bar * kTicksPerBar);
    const int third = root + (chord.minor ? 3 : 4);
    const int passing = detail::melodicScaleStep(root, 1, mode, &chord);
    EXPECT_EQ(notes.size(), tonic.size()) << "bar " << bar;
    for (std::size_t idx = 0; idx < notes.size() && idx < tonic.size(); ++idx) {
      const int over = bass[tonic[idx]].pitch - tonic_root;
      EXPECT_TRUE(over == 0 || over == 2 || over == 3 || over == 4 || over == 7) << "bar " << bar;
      const int pitch = over == 0 ? root : over == 7 ? root + 7 : over == 2 ? passing : third;
      stated[notes[idx]].pitch = static_cast<std::uint8_t>(pitch);
    }
  }
  return stated;
}

std::vector<MaterialNote> upperLine(const HarnessFixture& fx) {
  std::vector<MaterialNote> line;
  for (const PassacagliaVariation& variation : fx.material.goldberg_variations)
    line.insert(line.end(), variation.notes.begin(), variation.notes.end());
  return line;
}

bool strikesUnderAHeldLeadingTone(const HarnessFixture& fx, const MaterialNote& struck) {
  if (struck.pitch % 12 != 11)
    return false;
  const auto held = [&](const MaterialNote& note) {
    return note.pitch % 12 == 11 && note.start_tick < struck.start_tick &&
           struck.start_tick < note.start_tick + note.duration;
  };
  const std::vector<MaterialNote> upper = upperLine(fx);
  const std::vector<MaterialNote>& middle = fx.material.goldberg_inner_voice;
  return std::any_of(upper.begin(), upper.end(), held) ||
         std::any_of(middle.begin(), middle.end(), held);
}

// The bars whose stated bass strikes a leading tone under a voice that holds one: the only ones
// that may sound another line. The aria, its return and the closing bars never do.
std::set<Tick> barsAtFault(const HarnessFixture& fx, const std::vector<MaterialNote>& stated) {
  const Tick blocks = static_cast<Tick>(fx.material.goldberg_variations.size());
  const Tick end = blocks >= 6 ? (blocks - 1) * kCycleBars : blocks * kCycleBars - 2;
  std::set<Tick> bars;
  for (const MaterialNote& note : stated) {
    const Tick bar = note.start_tick / kTicksPerBar;
    if (bar >= kCycleBars && bar < end && strikesUnderAHeldLeadingTone(fx, note))
      bars.insert(bar);
  }
  return bars;
}

// The bars at fault that sound another line than the stated one: the only ones held to the wider
// limits.
std::set<Tick> barsRelieved(const HarnessFixture& fx, detail::Mode mode) {
  const std::vector<MaterialNote>& bass = fx.material.goldberg_aria_bass;
  const std::vector<MaterialNote> stated = statedAriaBass(fx, mode);
  std::set<Tick> bars;
  for (const Tick bar : barsAtFault(fx, stated)) {
    for (std::size_t idx = 0; idx < bass.size(); ++idx) {
      if (bass[idx].start_tick / kTicksPerBar == bar && bass[idx].pitch != stated[idx].pitch)
        bars.insert(bar);
    }
  }
  return bars;
}

// Every aria-bass bar opens on its ground tone, closes on it, and stays inside
// the fifth above it, whatever order it walks the bar in. A bar that gives up a
// leading tone may walk from a fourth below its ground tone to a sixth above, in minor a
// minor one.
TEST(GoldbergCanon, AriaBassBarsKeepTheGroundUnderEveryContour) {
  for (const SubjectCharacter character : kCharacters) {
    for (bool minor : {false, true}) {
      for (std::uint32_t seed = 1; seed <= 4; ++seed) {
        const HarnessFixture fx = buildFor(character, minor, seed);
        const std::vector<std::vector<int>> bars = pitchesByBar(fx.material.goldberg_aria_bass);
        ASSERT_GE(bars.size(), 4u);
        const std::set<Tick> relieved =
            barsRelieved(fx, minor ? detail::Mode::Minor : detail::Mode::Major);
        for (std::size_t bar = 0; bar < bars.size(); ++bar) {
          ASSERT_FALSE(bars[bar].empty());
          const int ground_tone = bars[bar % 4].front();
          EXPECT_EQ(bars[bar].front(), ground_tone)
              << "minor=" << minor << " seed=" << seed << " bar " << bar;
          EXPECT_EQ(bars[bar].back(), ground_tone)
              << "minor=" << minor << " seed=" << seed << " bar " << bar;
          for (const int pitch : bars[bar]) {
            const bool freed = relieved.count(static_cast<Tick>(bar)) > 0;
            EXPECT_GE(pitch, freed ? std::max(36, ground_tone - 5) : ground_tone)
                << "seed=" << seed << " bar " << bar;
            EXPECT_LE(pitch, ground_tone + (freed ? (minor ? 8 : 9) : 7))
                << "seed=" << seed << " bar " << bar;
          }
        }
      }
    }
  }
}

// The bass does not walk every bar in one order: a piece states more than one
// contour, and which bars take which depends on the seed.
TEST(GoldbergCanon, AriaBassContourVariesWithinAPieceAndAcrossSeeds) {
  for (const SubjectCharacter character : kCharacters) {
    std::set<std::vector<std::vector<int>>> pieces;
    for (std::uint32_t seed = 1; seed <= 4; ++seed) {
      const HarnessFixture fx = buildFor(character, /*minor=*/false, seed);
      std::vector<std::vector<int>> piece;
      for (const std::vector<int>& bar : pitchesByBar(fx.material.goldberg_aria_bass))
        piece.push_back(rankContour(bar));
      const std::set<std::vector<int>> distinct(piece.begin(), piece.end());
      EXPECT_GE(distinct.size(), 2u)
          << "character " << static_cast<int>(character) << " seed " << seed;
      pieces.insert(piece);
    }
    EXPECT_GE(pieces.size(), 2u) << "character " << static_cast<int>(character);
  }
}

// The free variations draw their beat anchors over more than one contour, and
// the seed decides which bar takes which. Read off the beat onsets of the free
// figuration blocks, short of the cadential landing in the last two bars.
TEST(GoldbergCanon, FigurationAnchorContourVariesAcrossSeeds) {
  for (const SubjectCharacter character : kCharacters) {
    std::set<std::vector<int>> shapes;
    std::set<std::vector<std::vector<int>>> pieces;
    for (std::uint32_t seed = 1; seed <= 8; ++seed) {
      const HarnessFixture fx = buildFor(character, /*minor=*/false, seed);
      const auto& blocks = fx.material.goldberg_variations;
      const Tick landing_start = blockStart(static_cast<int>(blocks.size())) - 2 * kTicksPerBar;
      std::vector<std::vector<int>> piece;
      for (std::size_t blk = 1; blk < blocks.size(); ++blk) {
        if (goldbergVariationKind(blk - 1) != GoldbergVariationKind::Figuration)
          continue;
        std::map<Tick, std::vector<int>> anchors;
        for (const MaterialNote& note : blocks[blk].notes) {
          if (note.start_tick % kTicksPerBeat == 0 && note.start_tick < landing_start)
            anchors[note.start_tick / kTicksPerBar].push_back(static_cast<int>(note.pitch));
        }
        for (const auto& bar : anchors) {
          if (bar.second.size() != 4)
            continue;
          piece.push_back(rankContour(bar.second));
          shapes.insert(piece.back());
        }
      }
      pieces.insert(piece);
    }
    EXPECT_GE(shapes.size(), 2u) << "character " << static_cast<int>(character);
    EXPECT_GE(pieces.size(), 2u) << "character " << static_cast<int>(character);
  }
}

// Every contour the bass and the figuration take is admitted against the same
// readings the rest of the block is designed with, so the set still validates
// for every character, mode and seed.
TEST(GoldbergCanon, ContourDeparturesValidateClean) {
  for (const SubjectCharacter character : kCharacters) {
    for (bool minor : {false, true}) {
      for (std::uint32_t seed = 1; seed <= 4; ++seed) {
        const HarnessFixture fx = buildFor(character, minor, seed);
        const ComposeResult r = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
        EXPECT_EQ(r.validation.status, ValidationStatus::Ok)
            << "character " << static_cast<int>(character) << " minor=" << minor << " seed=" << seed
            << " first="
            << (r.validation.failures.empty() ? "" : r.validation.failures.front().rule_id);
      }
    }
  }
}

// Whatever surface spreads a bar and whatever order the bar walks, the bass
// sounds its ground tone on the first and third beats and a chord tone of the
// bar on the fourth: the tone that leads over the barline is never the passing
// tone, which would otherwise sit under the upper voices as an accented
// dissonance and, where the ground rises by step, anticipate the next bar.
// A bar that gives up a leading tone may take the fifth or the sixth of its ground tone there,
// below it.
TEST(GoldbergCanon, AriaBassKeepsChordTonesOnTheAccentsUnderEverySurface) {
  for (const SubjectCharacter character : kCharacters) {
    for (bool minor : {false, true}) {
      for (std::uint16_t target_bars : {0, 128}) {
        for (std::uint32_t seed = 1; seed <= 4; ++seed) {
          ComposeRequest req;
          req.form = FormType::GoldbergVariations;
          req.is_minor = minor;
          req.character = character;
          req.target_bars = target_bars;
          req.seed = seed;
          HarnessFixture fx;
          ASSERT_EQ(buildFormFixture(req, &fx), FormDirectorStatus::Ok);
          const std::vector<MaterialNote>& bass = fx.material.goldberg_aria_bass;
          ASSERT_FALSE(bass.empty());
          const Tick end = bass.back().start_tick + bass.back().duration;
          const std::set<Tick> relieved =
              barsRelieved(fx, minor ? detail::Mode::Minor : detail::Mode::Major);
          std::size_t cursor = 0;
          int ground_tone = 0;
          for (Tick tick = 0; tick < end; tick += kTicksPerBeat) {
            while (cursor + 1 < bass.size() && bass[cursor + 1].start_tick <= tick)
              ++cursor;
            const int pitch = static_cast<int>(bass[cursor].pitch);
            const int beat = static_cast<int>((tick % kTicksPerBar) / kTicksPerBeat);
            if (beat == 0)
              ground_tone = pitch;
            const int above = pitch - ground_tone;
            if (beat == 2) {
              EXPECT_EQ(above, 0) << "minor=" << minor << " bars=" << target_bars
                                  << " seed=" << seed << " tick " << tick;
            } else if (beat == 3) {
              const bool freed = relieved.count(tick / kTicksPerBar) > 0;
              EXPECT_TRUE(above == 3 || above == 4 || above == 7 ||
                          (freed && above >= -5 && above <= (minor ? -4 : -3)))
                  << "minor=" << minor << " bars=" << target_bars << " seed=" << seed << " tick "
                  << tick << " sounds " << above << " over its ground tone";
            }
          }
        }
      }
    }
  }
}

// The leading tones of a bar's tones that sound under a voice holding one, by their place in the
// bar; a tone struck twice in a row has one place.
std::set<std::size_t> struckPlaces(const HarnessFixture& fx, const std::vector<MaterialNote>& bass,
                                   Tick bar) {
  std::set<std::size_t> places;
  std::size_t place = 0;
  int before = -1;
  for (const MaterialNote& note : bass) {
    if (note.start_tick / kTicksPerBar != bar)
      continue;
    place += before >= 0 && before != note.pitch ? 1 : 0;
    before = note.pitch;
    if (strikesUnderAHeldLeadingTone(fx, note))
      places.insert(place);
  }
  return places;
}

// A bar whose stated bass strikes the leading tone under a voice that holds it takes a line with
// fewer such strokes, or stays; every other bar is as its contour states it. The rhythm is the
// stated one, and the new line stays under the middle voice. Where a bar can lose only some of its
// strokes and offers a choice, it keeps the later ones.
TEST(GoldbergCanon, AriaBassLeavesTheLeadingToneToTheVoiceThatHoldsIt) {
  std::array<int, 2> at_fault{};
  std::array<int, 2> relieved{};
  int partly = 0;
  int choices = 0;
  for (const SubjectCharacter character : kCharacters) {
    for (bool minor : {false, true}) {
      const detail::Mode mode = minor ? detail::Mode::Minor : detail::Mode::Major;
      for (std::uint16_t bars : {20, 128}) {
        for (std::uint32_t seed = 1; seed <= 4; ++seed) {
          const HarnessFixture fx = buildFor(character, minor, seed, bars);
          const std::vector<MaterialNote>& bass = fx.material.goldberg_aria_bass;
          const std::vector<MaterialNote> stated = statedAriaBass(fx, mode);
          const std::vector<MaterialNote> upper = upperLine(fx);
          const std::vector<MaterialNote>& middle = fx.material.goldberg_inner_voice;
          const std::set<Tick> faults = barsAtFault(fx, stated);
          std::set<Tick> changed;
          ASSERT_EQ(bass.size(), stated.size());
          for (std::size_t idx = 0; idx < bass.size(); ++idx) {
            if (bass[idx].pitch != stated[idx].pitch)
              changed.insert(bass[idx].start_tick / kTicksPerBar);
          }
          const std::string piece = "character " + std::to_string(static_cast<int>(character)) +
                                    " minor=" + std::to_string(minor) +
                                    " bars=" + std::to_string(bars) +
                                    " seed=" + std::to_string(seed) + " bar ";
          at_fault[minor ? 1 : 0] += static_cast<int>(faults.size());
          relieved[minor ? 1 : 0] += static_cast<int>(changed.size());
          for (const Tick bar : changed) {
            EXPECT_EQ(faults.count(bar), 1u) << piece << bar;
            const std::set<std::size_t> before = struckPlaces(fx, stated, bar);
            const std::set<std::size_t> after = struckPlaces(fx, bass, bar);
            EXPECT_LT(after.size(), before.size()) << piece << bar;
            partly += after.empty() ? 0 : 1;
            for (Tick tick = bar * kTicksPerBar; tick < (bar + 1) * kTicksPerBar;
                 tick += kTicksPerBeat / 4) {
              const int inner = soundingMaterialPitch(middle, tick);
              if (inner >= 0) {
                EXPECT_LT(soundingMaterialPitch(bass, tick), inner) << piece << bar;
              }
            }
            const std::vector<AriaBassLine> lines =
                admittedAriaBassLines({&upper, &middle}, stated, mode, static_cast<int>(bar));
            ASSERT_FALSE(lines.empty()) << piece << bar;
            const int fewest =
                std::min_element(lines.begin(), lines.end(),
                                 [](const AriaBassLine& lhs, const AriaBassLine& rhs) {
                                   return lhs.strokes < rhs.strokes;
                                 })
                    ->strokes;
            for (const AriaBassLine& line : lines) {
              std::set<std::size_t> kept;
              for (const std::size_t place : before) {
                if (line.tones[place] % 12 == 11)
                  kept.insert(place);
              }
              if (line.strokes == fewest) {
                EXPECT_GE(after, kept) << piece << bar;
                choices += kept != after ? 1 : 0;
              }
            }
          }
        }
      }
    }
  }
  std::printf("[goldberg] bars at fault %d and %d, relieved %d and %d, in part %d\n", at_fault[0],
              at_fault[1], relieved[0], relieved[1], partly);
  std::printf("[goldberg] lines that keep an earlier stroke than the one taken: %d\n", choices);
  for (const int count : relieved)
    EXPECT_GT(count, 0);
  EXPECT_GT(partly, 0);
  EXPECT_GT(choices, 0);
}

std::vector<NoteEvent> soundedOver(const HarnessFixture& fx,
                                   const std::vector<MaterialNote>& bass) {
  std::vector<NoteEvent> notes;
  const std::vector<MaterialNote> upper = upperLine(fx);
  VoiceId voice = 0;
  for (const std::vector<MaterialNote>* line : {&upper, &fx.material.goldberg_inner_voice, &bass}) {
    for (const MaterialNote& tone : *line) {
      NoteEvent note;
      note.start_tick = tone.start_tick;
      note.duration = tone.duration;
      note.pitch = tone.pitch;
      note.voice = voice;
      notes.push_back(note);
    }
    ++voice;
  }
  return notes;
}

// Every suspension declared over the stated bass still holds over the one that sounds. The last
// reading puts a clashing tone under one resolution, which the count must notice.
TEST(GoldbergCanon, AriaBassReliefKeepsEveryDeclaredSuspension) {
  std::size_t declared = 0;
  bool clash_read = false;
  for (bool minor : {false, true}) {
    for (std::uint16_t bars : {20, 128}) {
      for (std::uint32_t seed = 1; seed <= 12; ++seed) {
        const HarnessFixture fx = build(minor, bars, seed);
        const std::vector<MaterialNote> stated =
            statedAriaBass(fx, minor ? detail::Mode::Minor : detail::Mode::Major);
        std::vector<MaterialNote> bass = fx.material.goldberg_aria_bass;
        const std::vector<SuspensionPattern>& patterns = fx.material.suspension_patterns;
        const auto holding = [&](const std::vector<MaterialNote>& under) {
          return test::holdingSuspensions(fx.harmony, soundedOver(fx, under), patterns).size();
        };
        const std::size_t before = holding(stated);
        EXPECT_EQ(holding(bass), before)
            << "minor=" << minor << " bars=" << bars << " seed=" << seed;
        declared += before;
        if (before == 0 || clash_read)
          continue;
        const std::vector<SuspensionPattern> held =
            test::holdingSuspensions(fx.harmony, soundedOver(fx, bass), patterns);
        for (MaterialNote& note : bass) {
          const Tick resolution = held.front().resolution_tick;
          if (note.start_tick <= resolution && resolution < note.start_tick + note.duration)
            note.pitch = static_cast<std::uint8_t>(36 + (held.front().resolution_pitch + 1) % 12);
        }
        EXPECT_LT(holding(bass), before);
        clash_read = true;
      }
    }
  }
  EXPECT_GT(declared, 0u);
  EXPECT_TRUE(clash_read);
}

// Seeds congruent mod kGroundVariantCount pick the same goldberg ground. The
// ground is the bar-head tone; the tones between heads follow a seed-reached
// contour, so only the heads are compared.
TEST(GoldbergCanon, CongruentSeedsShareGround) {
  // A surface sets how many notes a bar holds, so heads are found by tick.
  const auto bar_heads = [](const HarnessFixture& fx) {
    std::vector<int> heads;
    for (const MaterialNote& note : fx.material.goldberg_aria_bass) {
      if (note.start_tick % kTicksPerBar == 0)
        heads.push_back(note.pitch);
    }
    return heads;
  };
  for (bool minor : {false, true}) {
    const std::vector<int> heads_a = bar_heads(build(minor, 0, 1));
    const std::vector<int> heads_b = bar_heads(build(minor, 0, 4));
    ASSERT_FALSE(heads_a.empty());
    EXPECT_EQ(heads_a, heads_b) << "minor " << minor;
  }
}

}  // namespace
}  // namespace bach::composer
