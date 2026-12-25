// Linear per-bar form builder tests: cello prelude (BWV1007 monophonic
// arpeggio flow) and trio sonata (three independent voices).
//
// Covers the full design matrix for both real builders:
//   seeds {1, 5, 42, 99} x {Major, Minor} x bars {natural, 2x natural, 128}.
// Asserts, per cell:
//   - the full Composer validates Ok (no failures);
//   - the build is deterministic (identical notes for identical inputs);
//   - the note span ends at bars * kTicksPerBar;
//   - cello stays monophonic (no overlapping onsets / single voice);
//   - trio carries three distinct voices, the pedal voice walks in quarters
//     and eighths in the low register (holding its root only under a declared
//     suspension), density rises toward the climax cycle, and its shipped
//     surface holds no true parallel perfect at any union onset;
//   - the final bar's harmony is the tonic.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "composer/arc.h"
#include "composer/cello_figures.h"
#include "composer/composer.h"
#include "composer/figuration.h"
#include "composer/form_director.h"
#include "composer/rule_helpers.h"
#include "composer/suspension_declaration.h"
#include "composer/texture_helpers.h"
#include "core/basic_types.h"
#include "core/pitch_utils.h"

namespace bach::composer {
namespace {

constexpr std::array<std::uint32_t, 4> kSeeds = {{1, 5, 42, 99}};
constexpr std::array<bool, 2> kMinorFlags = {{false, true}};

// Resolve the three test lengths for a form: natural, 2x natural, and 128
// (each still passes through resolveBars snap/clamp inside the director).
std::array<std::uint16_t, 3> testLengths(FormType form) {
  const FormSpec& spec = formSpec(form);
  return {{spec.natural_bars, static_cast<std::uint16_t>(spec.natural_bars * 2), 128}};
}

ComposeResult build(FormType form, std::uint32_t seed, bool is_minor, std::uint16_t bars,
                    HarnessFixture* fixture_out) {
  ComposeRequest req;
  req.form = form;
  req.seed = seed;
  req.is_minor = is_minor;
  req.target_bars = bars;
  HarnessFixture fixture;
  EXPECT_EQ(buildFormFixture(req, &fixture), FormDirectorStatus::Ok);
  if (fixture_out != nullptr)
    *fixture_out = fixture;
  return Composer{}.run(fixture.material, fixture.harmony, fixture.voice_plan);
}

std::string firstFailure(const ComposeResult& r) {
  return r.validation.failures.empty() ? std::string{} : r.validation.failures.front().rule_id;
}

bool hasRule(const ValidationReport& report, const std::string& rule_id) {
  for (const ValidationFailure& failure : report.failures) {
    if (failure.rule_id == rule_id)
      return true;
  }
  return false;
}

// Resolve the realized bar count the director snapped a target to (the
// HarmonicPlan carries one chord per bar).
int realizedBars(const HarnessFixture& fx) {
  return static_cast<int>(fx.harmony.chords.size());
}

// Assert that no true parallel perfect survives anywhere in a composed result.
// Every voice pair is read into every union onset -- every tick at which any
// voice attacks, which is the grain an external reading of the score pairs the
// voices at, and the grain a rest is heard across. `where` names the case.
void expectNoParallelPerfect(const ComposeResult& result, const std::string& where) {
  const auto sounding = [&](VoiceId voice, Tick at) -> int {
    int pitch = -1;
    Tick best = 0;
    bool found = false;
    for (const auto& note : result.notes) {
      if (note.voice != voice || note.start_tick > at || at >= note.start_tick + note.duration)
        continue;
      if (!found || note.start_tick > best) {
        found = true;
        best = note.start_tick;
        pitch = note.pitch;
      }
    }
    return pitch;
  };
  std::vector<Tick> onsets;
  VoiceId voices = 0;
  for (const auto& note : result.notes) {
    onsets.push_back(note.start_tick);
    voices = std::max(voices, static_cast<VoiceId>(note.voice + 1));
  }
  std::sort(onsets.begin(), onsets.end());
  onsets.erase(std::unique(onsets.begin(), onsets.end()), onsets.end());
  for (std::size_t idx = 1; idx < onsets.size(); ++idx) {
    for (VoiceId upper = 0; upper < voices; ++upper) {
      for (VoiceId lower = static_cast<VoiceId>(upper + 1); lower < voices; ++lower) {
        const int up_prev = sounding(upper, onsets[idx - 1]);
        const int up_curr = sounding(upper, onsets[idx]);
        const int lo_prev = sounding(lower, onsets[idx - 1]);
        const int lo_curr = sounding(lower, onsets[idx]);
        if (up_prev < 0 || up_curr < 0 || lo_prev < 0 || lo_curr < 0)
          continue;
        EXPECT_FALSE(formsStrictPerfectParallel(up_prev, up_curr, lo_prev, lo_curr))
            << where << " v" << static_cast<int>(upper) << "/v" << static_cast<int>(lower)
            << " parallel perfect at tick " << onsets[idx] << " (" << up_prev << "->" << up_curr
            << " over " << lo_prev << "->" << lo_curr << ")";
      }
    }
  }
}

// --- CelloPrelude -----------------------------------------------------------

TEST(FormLinearCello, ValidatesCleanAcrossMatrix) {
  for (std::uint32_t seed : kSeeds) {
    for (bool minor : kMinorFlags) {
      for (std::uint16_t bars : testLengths(FormType::CelloPrelude)) {
        HarnessFixture fx;
        const ComposeResult r = build(FormType::CelloPrelude, seed, minor, bars, &fx);
        EXPECT_EQ(r.validation.status, ValidationStatus::Ok)
            << "seed=" << seed << " minor=" << minor << " bars=" << bars
            << " first=" << firstFailure(r);
        EXPECT_TRUE(r.validation.failures.empty())
            << "seed=" << seed << " minor=" << minor << " bars=" << bars
            << " first=" << firstFailure(r);
        EXPECT_FALSE(r.notes.empty());
      }
    }
  }
}

// Seeds at or above 2^31 are ordinary input: the WASM and CLI surfaces both
// draw a full 32-bit random seed when the caller passes 0. Rotations selected
// from the seed must therefore stay in unsigned space, or the figure and cell
// tables get indexed with a negative remainder.
TEST(FormLinearCello, ValidatesCleanForSeedsAboveSignedRange) {
  constexpr std::array<std::uint32_t, 4> kHighSeeds = {
      {2147483648u, 2147483651u, 3684138832u, 4294967295u}};
  for (std::uint32_t seed : kHighSeeds) {
    for (bool minor : kMinorFlags) {
      for (std::uint16_t bars : testLengths(FormType::CelloPrelude)) {
        const ComposeResult r = build(FormType::CelloPrelude, seed, minor, bars, nullptr);
        EXPECT_EQ(r.validation.status, ValidationStatus::Ok)
            << "seed=" << seed << " minor=" << minor << " bars=" << bars
            << " first=" << firstFailure(r);
        EXPECT_TRUE(r.validation.failures.empty())
            << "seed=" << seed << " minor=" << minor << " bars=" << bars
            << " first=" << firstFailure(r);
        EXPECT_FALSE(r.notes.empty());
      }
    }
  }
}

TEST(FormLinearCello, IsDeterministic) {
  for (std::uint32_t seed : kSeeds) {
    for (bool minor : kMinorFlags) {
      const std::uint16_t bars = testLengths(FormType::CelloPrelude)[1];
      const ComposeResult a = build(FormType::CelloPrelude, seed, minor, bars, nullptr);
      const ComposeResult b = build(FormType::CelloPrelude, seed, minor, bars, nullptr);
      ASSERT_EQ(a.notes.size(), b.notes.size()) << "seed=" << seed << " minor=" << minor;
      for (std::size_t i = 0; i < a.notes.size(); ++i) {
        EXPECT_EQ(a.notes[i].start_tick, b.notes[i].start_tick);
        EXPECT_EQ(a.notes[i].pitch, b.notes[i].pitch);
        EXPECT_EQ(a.notes[i].voice, b.notes[i].voice);
      }
    }
  }
}

TEST(FormLinearCello, SpanEndsAtBarBoundaryAndIsMonophonic) {
  for (std::uint32_t seed : kSeeds) {
    for (bool minor : kMinorFlags) {
      for (std::uint16_t bars : testLengths(FormType::CelloPrelude)) {
        HarnessFixture fx;
        const ComposeResult r = build(FormType::CelloPrelude, seed, minor, bars, &fx);
        ASSERT_FALSE(r.notes.empty());
        const int actual_bars = realizedBars(fx);
        const Tick piece_end = static_cast<Tick>(actual_bars) * kTicksPerBar;

        // Notes sorted by onset; last note must end at the final bar boundary,
        // and no two notes may overlap (monophonic single voice).
        std::vector<NoteEvent> notes = r.notes;
        std::sort(notes.begin(), notes.end(), [](const NoteEvent& x, const NoteEvent& y) {
          return x.start_tick < y.start_tick;
        });
        const NoteEvent& last = notes.back();
        EXPECT_EQ(last.start_tick + last.duration, piece_end)
            << "seed=" << seed << " minor=" << minor << " bars=" << bars;
        for (std::size_t i = 0; i + 1 < notes.size(); ++i) {
          EXPECT_EQ(notes[i].voice, 0) << "Flow is monophonic";
          EXPECT_LE(notes[i].start_tick + notes[i].duration, notes[i + 1].start_tick)
              << "overlap at i=" << i << " seed=" << seed;
        }
      }
    }
  }
}

TEST(FormLinearCello, FinalBarHarmonyIsTonic) {
  for (std::uint32_t seed : kSeeds) {
    for (bool minor : kMinorFlags) {
      for (std::uint16_t bars : testLengths(FormType::CelloPrelude)) {
        HarnessFixture fx;
        build(FormType::CelloPrelude, seed, minor, bars, &fx);
        ASSERT_FALSE(fx.harmony.chords.empty());
        EXPECT_EQ(fx.harmony.chords.back().root_pc, 0)
            << "seed=" << seed << " minor=" << minor << " bars=" << bars;
      }
    }
  }
}

// The cello line mixes running figuration with returning tones (the
// BWV1007 note language): most adjacent sixteenths move by a step or small
// skip, and the bars opened into two registers add deliberate leaps between
// them. Across the six solo-cello preludes a work takes 0.09 to 0.205 of its
// steps past a fifth; the 0.20 ceiling keeps the line inside that envelope while
// still guarding the catastrophic broken-chord regression (constant 7-16
// semitone root-fifth-third jumps on every note, leap share ~0.5+).
TEST(FormLinearCello, StepsStayDominantOverLeaps) {
  for (std::uint32_t seed : kSeeds) {
    for (bool minor : kMinorFlags) {
      for (std::uint16_t bars : testLengths(FormType::CelloPrelude)) {
        const ComposeResult r = build(FormType::CelloPrelude, seed, minor, bars, nullptr);
        std::vector<NoteEvent> notes = r.notes;
        std::sort(notes.begin(), notes.end(), [](const NoteEvent& x, const NoteEvent& y) {
          return x.start_tick < y.start_tick;
        });
        int leaps = 0;
        for (std::size_t idx = 1; idx < notes.size(); ++idx) {
          const int interval =
              static_cast<int>(notes[idx].pitch) - static_cast<int>(notes[idx - 1].pitch);
          if (std::abs(interval) > 7)
            ++leaps;
        }
        const double leap_ratio =
            notes.size() > 1 ? static_cast<double>(leaps) / static_cast<double>(notes.size() - 1)
                             : 0.0;
        EXPECT_LE(leap_ratio, 0.20) << "seed=" << seed << " minor=" << minor << " bars=" << bars;
      }
    }
  }
}

// Every note-to-note step of the composed line, bar seams included, is free of
// the forbidden melodic leaps (tritone, major seventh, augmented second in
// minor). The figure vet reads single notes as well as the per-cell streams, so
// a figure whose cells are smooth but whose notes leap never ships.
TEST(FormLinearCello, EveryNoteStepAvoidsForbiddenLeaps) {
  for (SubjectCharacter character : {SubjectCharacter::Severe, SubjectCharacter::Playful,
                                     SubjectCharacter::Noble, SubjectCharacter::Restless}) {
    for (std::uint32_t seed : kSeeds) {
      for (bool minor : kMinorFlags) {
        for (std::uint16_t bars : testLengths(FormType::CelloPrelude)) {
          ComposeRequest req;
          req.form = FormType::CelloPrelude;
          req.seed = seed;
          req.is_minor = minor;
          req.target_bars = bars;
          req.character = character;
          HarnessFixture fx;
          ASSERT_EQ(buildFormFixture(req, &fx), FormDirectorStatus::Ok);
          const ComposeResult result = Composer{}.run(fx.material, fx.harmony, fx.voice_plan);
          std::vector<NoteEvent> notes = result.notes;
          std::sort(notes.begin(), notes.end(), [](const NoteEvent& x, const NoteEvent& y) {
            return x.start_tick < y.start_tick;
          });
          for (std::size_t idx = 1; idx < notes.size(); ++idx) {
            EXPECT_FALSE(rule_helpers::isForbiddenMelodicLeap(
                notes[idx - 1].pitch, notes[idx].pitch, fx.harmony, notes[idx - 1].start_tick,
                notes[idx].start_tick))
                << "character=" << static_cast<int>(character) << " seed=" << seed
                << " minor=" << minor << " bars=" << bars << " tick " << notes[idx].start_tick
                << " (" << static_cast<int>(notes[idx - 1].pitch) << "->"
                << static_cast<int>(notes[idx].pitch) << ")";
          }
        }
      }
    }
  }
}

std::vector<NoteEvent> celloLine(SubjectCharacter character, std::uint32_t seed, bool minor,
                                 std::uint16_t bars) {
  ComposeRequest req;
  req.form = FormType::CelloPrelude;
  req.seed = seed;
  req.is_minor = minor;
  req.target_bars = bars;
  req.character = character;
  HarnessFixture fx;
  EXPECT_EQ(buildFormFixture(req, &fx), FormDirectorStatus::Ok);
  std::vector<NoteEvent> notes = Composer{}.run(fx.material, fx.harmony, fx.voice_plan).notes;
  std::sort(notes.begin(), notes.end(),
            [](const NoteEvent& x, const NoteEvent& y) { return x.start_tick < y.start_tick; });
  return notes;
}

constexpr std::array<SubjectCharacter, 4> kCharacters = {
    {SubjectCharacter::Severe, SubjectCharacter::Playful, SubjectCharacter::Noble,
     SubjectCharacter::Restless}};

// The solo-suite preludes span an octave or more in most bars and reach the
// low strings; the figures hung an octave lower and the bars opened into two
// registers give this line that depth. Across the sweep a share of the
// sixteenth bars spans an octave, and most pieces reach below B2 without
// leaving the cello's compass.
TEST(FormLinearCello, LineReachesTheLowStrings) {
  int wide_bars = 0;
  int figuration_bars = 0;
  int low_pieces = 0;
  int pieces = 0;
  for (SubjectCharacter character : kCharacters) {
    for (std::uint32_t seed : kSeeds) {
      for (bool minor : kMinorFlags) {
        const std::vector<NoteEvent> notes = celloLine(character, seed, minor, 32);
        ASSERT_FALSE(notes.empty());
        std::map<Tick, std::pair<int, int>> bar_range;
        std::map<Tick, int> bar_notes;
        int lowest = 127;
        for (const NoteEvent& note : notes) {
          const Tick bar = note.start_tick / kTicksPerBar;
          auto [iter, inserted] = bar_range.try_emplace(bar, note.pitch, note.pitch);
          iter->second.first = std::min(iter->second.first, static_cast<int>(note.pitch));
          iter->second.second = std::max(iter->second.second, static_cast<int>(note.pitch));
          ++bar_notes[bar];
          lowest = std::min(lowest, static_cast<int>(note.pitch));
        }
        for (const auto& [bar, range] : bar_range) {
          if (bar_notes[bar] != 16)
            continue;  // the held cadential landing is not figuration.
          ++figuration_bars;
          if (range.second - range.first >= 12)
            ++wide_bars;
        }
        EXPECT_GE(lowest, 36) << "seed=" << seed << " minor=" << minor;
        ++pieces;
        if (lowest < 47)
          ++low_pieces;
      }
    }
  }
  ASSERT_GT(figuration_bars, 0);
  EXPECT_GE(static_cast<double>(wide_bars) / static_cast<double>(figuration_bars), 0.05)
      << wide_bars << "/" << figuration_bars << " bars span an octave";
  EXPECT_GE(low_pieces * 4, pieces * 3) << low_pieces << "/" << pieces << " pieces go below B2";
}

// The sixteenth bars of a piece: sixteen pitches per bar, the held landing left out.
std::vector<std::vector<int>> figurationBars(const std::vector<NoteEvent>& notes) {
  std::map<Tick, std::vector<int>> bars;
  for (const NoteEvent& note : notes)
    bars[note.start_tick / kTicksPerBar].push_back(note.pitch);
  std::vector<std::vector<int>> out;
  for (const auto& [bar, pitches] : bars) {
    if (pitches.size() == 16)
      out.push_back(pitches);
  }
  return out;
}

cello::BarPitches barPitches(const std::vector<int>& bar) {
  cello::BarPitches out{};
  std::copy_n(bar.begin(), out.size(), out.begin());
  return out;
}

// The scale letter of a pitch in C, counted across octaves: raised and lowered sixths
// and sevenths of the minor share a letter.
int letterOf(int pitch, bool minor) {
  constexpr std::array<int, 12> kMajorLetters = {{0, 0, 1, 1, 2, 3, 3, 4, 4, 5, 5, 6}};
  constexpr std::array<int, 12> kMinorLetters = {{0, 0, 1, 2, 2, 3, 3, 4, 5, 5, 6, 6}};
  const auto pitch_class = static_cast<std::size_t>(pitch % 12);
  return 7 * (pitch / 12) + (minor ? kMinorLetters : kMajorLetters)[pitch_class];
}

// A half bar as a figure: its seven steps, counted in scale letters.
using HalfSteps = std::array<int, 7>;

HalfSteps halfSteps(const std::vector<int>& bar, std::size_t half, bool minor) {
  HalfSteps steps{};
  for (std::size_t idx = 0; idx < steps.size(); ++idx)
    steps[idx] = letterOf(bar[half * 8 + idx + 1], minor) - letterOf(bar[half * 8 + idx], minor);
  return steps;
}

// Every character in both modes reaches a bar wider than an octave at medium
// length, the span the solo-suite preludes take in most of their wide bars.
TEST(FormLinearCello, EveryCharacterSpansMoreThanAnOctave) {
  for (SubjectCharacter character : kCharacters) {
    for (bool minor : kMinorFlags) {
      int widest = 0;
      for (std::uint32_t seed : kSeeds) {
        for (const std::vector<int>& bar : figurationBars(celloLine(character, seed, minor, 32))) {
          const auto [lo, hi] = std::minmax_element(bar.begin(), bar.end());
          widest = std::max(widest, *hi - *lo);
        }
      }
      EXPECT_GT(widest, 12) << "character=" << static_cast<int>(character) << " minor=" << minor;
    }
  }
}

// The seed reaches the figures themselves: six seeds in a row trace six different
// outlines, and few of their half-bar figures are heard in more than one of the six.
// Bach's six cello preludes keep nine tenths of their half-bar figures to themselves.
TEST(FormLinearCello, SeedsVaryTheOutline) {
  for (SubjectCharacter character : kCharacters) {
    for (bool minor : kMinorFlags) {
      for (std::uint32_t first_seed : {1u, 6u, 12u}) {
        std::set<std::vector<int>> outlines;
        std::map<HalfSteps, int> pieces_with;
        for (std::uint32_t seed = first_seed; seed < first_seed + 6; ++seed) {
          std::vector<int> outline;
          std::set<HalfSteps> own;
          for (const std::vector<int>& bar :
               figurationBars(celloLine(character, seed, minor, 32))) {
            for (std::size_t slot = 1; slot < bar.size(); ++slot)
              outline.push_back((bar[slot] > bar[slot - 1]) - (bar[slot] < bar[slot - 1]));
            own.insert(halfSteps(bar, 0, minor));
            own.insert(halfSteps(bar, 1, minor));
          }
          outlines.insert(std::move(outline));
          for (const HalfSteps& figure : own)
            ++pieces_with[figure];
        }
        const std::string where = "character=" + std::to_string(static_cast<int>(character)) +
                                  " minor=" + std::to_string(minor) +
                                  " first seed=" + std::to_string(first_seed);
        EXPECT_EQ(outlines.size(), 6u) << where;
        const auto shared = std::count_if(pieces_with.begin(), pieces_with.end(),
                                          [](const auto& entry) { return entry.second > 1; });
        EXPECT_LE(static_cast<std::size_t>(shared) * 10, pieces_with.size())
            << where << ": " << shared << " of " << pieces_with.size();
      }
    }
  }
}

// A returning-tone bar sounds one tone at every other place, now and then leaving one out:
// nine such bars in ten hold it at six or more of the eight.
TEST(FormLinearCello, ReturningToneHoldsEveryOtherPlace) {
  std::size_t returning_bars = 0;
  std::size_t held_bars = 0;
  for (SubjectCharacter character : kCharacters) {
    for (std::uint32_t seed = 1; seed <= 12; ++seed) {
      for (bool minor : kMinorFlags) {
        for (const std::vector<int>& bar : figurationBars(celloLine(character, seed, minor, 32))) {
          if (cello::readBarKind(barPitches(bar)) != cello::BarKind::kReturningTone)
            continue;
          ++returning_bars;
          int most_held = 0;
          for (const int tone : bar) {
            int held = 0;
            for (std::size_t half = 0; half < 2; ++half) {
              std::array<int, 2> places{};
              for (std::size_t slot = 0; slot < 8; ++slot)
                places[slot % 2] += bar[half * 8 + slot] == tone ? 1 : 0;
              held += std::max(places[0], places[1]);
            }
            most_held = std::max(most_held, held);
          }
          held_bars += most_held >= 6 ? 1 : 0;
        }
      }
    }
  }
  ASSERT_GT(returning_bars, 0u);
  EXPECT_GE(held_bars * 10, returning_bars * 9) << held_bars << " of " << returning_bars;
}

// Whether a bar is the fallback oscillation: four cells over one anchor, the step above it
// and one reach, in three rotating shapes. Read off the finished line, where one opened into
// two registers no longer shows.
bool isOscillation(const std::vector<int>& bar) {
  constexpr int kRoles[3][4] = {{0, 1, 2, 1}, {0, 2, 1, 2}, {0, 1, 0, 2}};
  for (std::size_t phase = 0; phase < 3; ++phase) {
    std::array<int, 3> tones = {{-1, -1, -1}};
    bool matches = true;
    for (std::size_t slot = 0; slot < bar.size() && matches; ++slot) {
      int& tone = tones[static_cast<std::size_t>(kRoles[(phase + slot / 4) % 3][slot % 4])];
      if (tone < 0)
        tone = bar[slot];
      matches = tone == bar[slot];
    }
    if (matches && tones[0] < tones[1] && tones[1] < tones[2])
      return true;
  }
  return false;
}

// Every kind of bar is heard across the sweep, and the oscillation a bar falls back to
// when no figure fits stays under one bar in two hundred.
TEST(FormLinearCello, EveryKindSoundsAndTheFallbackStaysRare) {
  std::array<std::size_t, cello::kBarKindCount> kinds{};
  std::size_t total = 0;
  std::size_t oscillations = 0;
  for (SubjectCharacter character : kCharacters) {
    for (std::uint32_t seed = 1; seed <= 16; ++seed) {
      for (bool minor : kMinorFlags) {
        for (const std::vector<int>& bar : figurationBars(celloLine(character, seed, minor, 64))) {
          ++total;
          ++kinds[static_cast<std::size_t>(cello::readBarKind(barPitches(bar)))];
          oscillations += isOscillation(bar) ? 1 : 0;
        }
      }
    }
  }
  for (std::size_t kind = 0; kind < kinds.size(); ++kind)
    EXPECT_GE(kinds[kind] * 10, total) << "kind " << kind;
  EXPECT_LE(oscillations * 200, total) << oscillations << " of " << total;
}

TEST(CelloFigures, BarKindIsReadFromItsMoves) {
  using cello::BarKind;
  using cello::readBarKind;
  // Nine places of sixteen under a tone left and taken again; then seven, a run.
  EXPECT_EQ(readBarKind({48, 50, 48, 52, 48, 50, 48, 52, 48, 53, 55, 57, 59, 60, 62, 64}),
            BarKind::kReturningTone);
  EXPECT_EQ(readBarKind({48, 50, 48, 52, 48, 50, 48, 53, 55, 48, 50, 52, 53, 55, 57, 59}),
            BarKind::kScale);
  // Nine steps of fifteen moves are a run; eight, with seven skips, a mixture.
  EXPECT_EQ(readBarKind({48, 50, 52, 53, 55, 57, 59, 60, 62, 64, 60, 64, 67, 64, 60, 55}),
            BarKind::kScale);
  EXPECT_EQ(readBarKind({48, 50, 52, 53, 55, 57, 59, 60, 62, 65, 60, 64, 67, 64, 60, 55}),
            BarKind::kMixed);
  // Nine skips of fifteen moves break a chord.
  EXPECT_EQ(readBarKind({48, 52, 55, 60, 64, 67, 64, 60, 55, 52, 50, 52, 53, 55, 57, 59}),
            BarKind::kBrokenChord);
}

// A leap is alternating inside a swing between two near-still tones, running when it neither
// swings nor goes out for one note and back.
TEST(CelloFigures, LeapsAreCountedByTheirFigure) {
  const auto counts = [](const std::vector<int>& line) {
    const cello::LeapCounts found = cello::countLeaps(line, 0);
    return std::pair<int, int>(found.alternating, found.running);
  };
  // Three leaps of a swing; a third of drift on one side still counts, a fourth ends it.
  EXPECT_EQ(counts({48, 60, 48, 60, 62, 64}), std::make_pair(3, 0));
  EXPECT_EQ(counts({48, 60, 52, 64, 65, 67}), std::make_pair(2, 0));
  EXPECT_EQ(counts({48, 60, 48, 65, 67, 69}), std::make_pair(0, 1));
  // One note out and back is neither; a leap that goes on is running.
  EXPECT_EQ(counts({48, 50, 62, 50, 52, 53}), std::make_pair(0, 0));
  EXPECT_EQ(counts({48, 50, 62, 64, 65, 67}), std::make_pair(0, 1));
  // A leap counts in the bar it lands in.
  std::vector<int> line(17, 48);
  line.back() = 60;
  EXPECT_EQ(cello::countLeaps(line, 0).running, 0);
  EXPECT_EQ(cello::countLeaps(line, 1).running, 1);
}

// Eleven bars hold 28 alternating leaps and forty-one hold 36, wherever the bar lies in them.
TEST(CelloFigures, AlternationIsCappedByTheStretchOfBars) {
  std::vector<cello::LeapCounts> bars(60);
  bars[20].alternating = 14;
  bars[30].alternating = 14;
  EXPECT_TRUE(cello::alternationWithinIdiom(bars, 20, 20));
  EXPECT_TRUE(cello::alternationWithinIdiom(bars, 30, 30));
  bars[25].alternating = 1;
  for (std::size_t bar = 20; bar <= 30; ++bar)
    EXPECT_FALSE(cello::alternationWithinIdiom(bars, bar, bar)) << bar;
  bars[25].alternating = 0;
  bars[60 - 1].alternating = 8;
  EXPECT_TRUE(cello::alternationWithinIdiom(bars, 59, 59));
  bars[59].alternating = 9;
  EXPECT_FALSE(cello::alternationWithinIdiom(bars, 59, 59));
  // One bar further apart, no forty-one bars hold all three.
  bars[20].alternating = 0;
  bars[18].alternating = 14;
  EXPECT_TRUE(cello::alternationWithinIdiom(bars, 59, 59));
}

// A bar can add a leap to the one before it: the stretch that ends there is read as well.
TEST(CelloFigures, AlternationIsReadAroundEveryBarThatChanged) {
  std::vector<cello::LeapCounts> bars(13);
  bars[1].alternating = 28;
  EXPECT_TRUE(cello::alternationWithinIdiom(bars, 11, 12));
  bars[11].alternating = 1;
  EXPECT_TRUE(cello::alternationWithinIdiom(bars, 12, 12));
  EXPECT_FALSE(cello::alternationWithinIdiom(bars, 11, 12));
}

// Each aligned block of six seeds draws the six mixes and each of five the five return
// shares, and no two characters share either at one seed.
TEST(CelloFigures, DrawsRepeatOnlyAcrossSeedBlocks) {
  const std::size_t mixes = cello::kKindMixes.size();
  const std::size_t shares = cello::kReturnPercents.size();
  for (SubjectCharacter character : kCharacters) {
    for (std::uint32_t block : {0u, 1u, 7u, 1000u, 700000000u}) {
      std::set<std::size_t> drawn_mixes;
      std::set<std::size_t> drawn_shares;
      for (std::uint32_t pos = 0; pos < mixes; ++pos)
        drawn_mixes.insert(
            cello::drawPiece(block * static_cast<std::uint32_t>(mixes) + pos, character).mix);
      for (std::uint32_t pos = 0; pos < shares; ++pos)
        drawn_shares.insert(
            cello::drawPiece(block * static_cast<std::uint32_t>(shares) + pos, character).returns);
      EXPECT_EQ(drawn_mixes.size(), mixes) << "block " << block;
      EXPECT_EQ(drawn_shares.size(), shares) << "block " << block;
    }
  }
  for (std::uint32_t seed = 0; seed < 64; ++seed) {
    std::set<std::size_t> drawn_mixes;
    std::set<std::size_t> drawn_shares;
    for (SubjectCharacter character : kCharacters) {
      const cello::PieceDraw drawn = cello::drawPiece(seed, character);
      drawn_mixes.insert(drawn.mix);
      drawn_shares.insert(drawn.returns);
    }
    EXPECT_EQ(drawn_mixes.size(), kCharacters.size()) << "seed " << seed;
    EXPECT_EQ(drawn_shares.size(), kCharacters.size()) << "seed " << seed;
  }
}

// A line of figures over I-vi-IV-V in C major, each bar judged on its own steps only.
std::vector<std::vector<int>> figureLine(std::uint32_t seed, SubjectCharacter character, int bars) {
  constexpr std::array<detail::ChordSpec, 4> kChords = {
      {{0, false}, {9, true}, {5, false}, {7, false}}};
  constexpr std::array<std::array<int, 3>, 4> kAnchors = {
      {{{48, 52, 55}}, {{57, 48, 52}}, {{53, 57, 48}}, {{55, 47, 50}}}};
  cello::PieceFigures figures(seed, character);
  std::vector<std::vector<int>> line;
  int previous = -1;
  int wide_steps = 0;
  for (int bar = 0; bar < bars; ++bar) {
    const auto place = static_cast<std::size_t>(bar % 4);
    const int leading_pc = place == 3 ? 11 : -1;
    const cello::BarFrame frame = {kAnchors[place], kChords[place], detail::Mode::Major, 36, 41,
                                   previous,        leading_pc};
    const auto judge = [&](const cello::BarPitches& pitches, int /*anchor*/) {
      int from = previous;
      for (const int pitch : pitches) {
        const int step = std::abs(pitch - from);
        if (pitch < 36 || pitch > 81 ||
            (from >= 0 && (step == 0 || step == 6 || step == 11 || step > 12)))
          return cello::BarVerdict::kRefused;
        from = pitch;
      }
      return cello::BarVerdict::kFresh;
    };
    const auto chosen = figures.choose(frame, judge);
    EXPECT_TRUE(chosen.has_value()) << "seed " << seed << " bar " << bar;
    if (!chosen)
      break;
    figures.append(previous, chosen->pitches, leading_pc);
    wide_steps += cello::stepsPastFifth(previous, chosen->pitches);
    EXPECT_FALSE(cello::pastWideStepCap(wide_steps, 16 * (bar + 1)))
        << "seed " << seed << " bar " << bar << ": " << wide_steps;
    line.emplace_back(chosen->pitches.begin(), chosen->pitches.end());
    previous = chosen->pitches.back();
  }
  return line;
}

// No bar takes a line past the cap on steps wider than a fifth (figureLine checks each).
TEST(CelloFigures, NoPiecePassesTheWideStepCap) {
  for (SubjectCharacter character : kCharacters) {
    for (std::uint32_t seed = 0; seed < 30; ++seed)
      EXPECT_EQ(figureLine(seed, character, 64).size(), 64u) << "seed " << seed;
  }
}

// A bar's kind follows from the piece and the bar's place: a line that has to try more
// figures before one is accepted keeps the same succession of kinds.
TEST(CelloFigures, KindsDoNotDependOnFiguresTried) {
  const auto kinds_of = [](std::uint32_t seed, SubjectCharacter character, int refused_first) {
    cello::PieceFigures figures(seed, character);
    std::vector<cello::BarKind> kinds;
    int previous = -1;
    for (int bar = 0; bar < 32; ++bar) {
      const cello::BarFrame frame = {{{48, 52, 55}}, {0, false}, detail::Mode::Major, 36, 41,
                                     previous,       -1};
      int judged = 0;
      const auto chosen = figures.choose(frame, [&](const cello::BarPitches&, int /*anchor*/) {
        return judged++ < refused_first ? cello::BarVerdict::kRefused : cello::BarVerdict::kFresh;
      });
      if (!chosen)
        break;
      figures.append(previous, chosen->pitches, frame.leading_pc);
      kinds.push_back(cello::readBarKind(chosen->pitches));
      previous = chosen->pitches.back();
    }
    return kinds;
  };
  for (SubjectCharacter character : kCharacters) {
    for (std::uint32_t seed = 0; seed < 30; ++seed) {
      const std::vector<cello::BarKind> kinds = kinds_of(seed, character, 0);
      EXPECT_EQ(kinds.size(), 32u);
      EXPECT_EQ(kinds, kinds_of(seed, character, 3)) << "seed " << seed;
    }
  }
}

// A leading tone is answered by the next tone of its own strand: the first within a major third
// that is not the leading tone again, before the bar after next.
TEST(CelloFigures, LeadingToneIsAnsweredInItsOwnStrand) {
  struct Case {
    const char* name;
    std::size_t bars;
    std::vector<std::pair<std::size_t, int>> tones;  // Slot and pitch; every other tone lies far.
    int open;
  };
  const std::vector<Case> cases = {
      {"tonic later in the bar", 3, {{3, 47}, {10, 48}}, 0},
      {"another strand tone first", 3, {{3, 47}, {5, 43}, {6, 48}}, 1},
      {"leading tone repeated", 3, {{3, 47}, {5, 47}, {6, 48}}, 0},
      {"repeated and left", 3, {{3, 47}, {5, 47}, {6, 50}}, 2},
      {"tonic in another octave only", 3, {{3, 47}, {5, 60}}, 1},
      {"tonic in the next bar", 3, {{3, 47}, {31, 48}}, 0},
      {"tonic in the bar after next", 3, {{3, 47}, {32, 48}}, 1},
      {"line ends before the answer is due", 1, {{3, 47}}, 0},
      {"no dominant", 3, {{19, 47}}, 0},
  };
  for (const Case& entry : cases) {
    std::vector<int> line(entry.bars * cello::kBarSlots, 36);
    for (const auto& [slot, pitch] : entry.tones)
      line[slot] = pitch;
    std::vector<int> leading_pcs(entry.bars, -1);
    leading_pcs[0] = 11;
    EXPECT_EQ(cello::openLeadingTones(line, leading_pcs, 0, entry.bars - 1), entry.open)
        << entry.name;
  }
}

// In Bach's cello preludes the leading tone is answered in its own strand in 19.2% of cases or
// more in major (BWV 1010) and in 29.7% or more in minor (BWV 1008).
TEST(FormLinearCello, LeadingTonesAreAnsweredAsOftenAsInBach) {
  for (bool minor : kMinorFlags) {
    std::ptrdiff_t leading = 0;
    std::ptrdiff_t open = 0;
    for (SubjectCharacter character : kCharacters) {
      for (std::uint32_t seed = 1; seed <= 16; ++seed) {
        std::vector<int> line;
        for (const std::vector<int>& bar : figurationBars(celloLine(character, seed, minor, 64)))
          line.insert(line.end(), bar.begin(), bar.end());
        const std::vector<int> leading_pcs(line.size() / cello::kBarSlots, 11);
        leading +=
            std::count_if(line.begin(), line.end(), [](int pitch) { return pitch % 12 == 11; });
        open += cello::openLeadingTones(line, leading_pcs, 0, leading_pcs.size() - 1);
      }
    }
    ASSERT_GT(leading, 0);
    EXPECT_GE((leading - open) * 1000, leading * (minor ? 297 : 192))
        << "minor=" << minor << " open " << open << " of " << leading;
  }
}

// Bach's densest swings between two registers are BWV 1007's, 29 leaps in 160 notes and 37 in
// 641; his most running leaps are a tenth of the notes, in BWV 1010. No long piece passes
// either, the bars opened into two registers included.
TEST(FormLinearCello, LeapsNeverCrowdPastBachsDensest) {
  for (SubjectCharacter character : kCharacters) {
    for (std::uint32_t seed = 1; seed <= 12; ++seed) {
      for (bool minor : kMinorFlags) {
        std::vector<int> line;
        for (const NoteEvent& note : celloLine(character, seed, minor, 128))
          line.push_back(note.pitch);
        std::vector<cello::LeapCounts> leaps;
        int running = 0;
        for (std::size_t bar = 0; (bar + 1) * cello::kBarSlots <= line.size(); ++bar) {
          leaps.push_back(cello::countLeaps(line, bar));
          running += leaps.back().running;
        }
        const std::string where = "character=" + std::to_string(static_cast<int>(character)) +
                                  " seed=" + std::to_string(seed) +
                                  " minor=" + std::to_string(minor);
        for (std::size_t bar = 0; bar < leaps.size(); ++bar)
          EXPECT_TRUE(cello::alternationWithinIdiom(leaps, bar, bar)) << where << " bar " << bar;
        EXPECT_LE(static_cast<std::size_t>(running) * 10, line.size()) << where;
      }
    }
  }
}

// A piece returns to its own halves: bars open on a figure already heard about as often as
// the share the piece drew, and most often where that share is largest.
TEST(FormLinearCello, PieceReturnsToItsHalvesNearItsDrawnShare) {
  std::array<double, cello::kReturnPercents.size()> heard_percent{};
  std::array<int, cello::kReturnPercents.size()> pieces{};
  for (SubjectCharacter character : kCharacters) {
    for (std::uint32_t seed = 1; seed <= 30; ++seed) {
      const auto bars = figurationBars(celloLine(character, seed, /*minor=*/false, 64));
      ASSERT_FALSE(bars.empty());
      std::set<HalfSteps> known;
      int heard = 0;
      for (const std::vector<int>& bar : bars) {
        const HalfSteps opening = halfSteps(bar, 0, /*minor=*/false);
        heard += known.count(opening) > 0 ? 1 : 0;
        known.insert(opening);
        known.insert(halfSteps(bar, 1, /*minor=*/false));
      }
      const std::size_t share = cello::drawPiece(seed, character).returns;
      heard_percent[share] += 100.0 * heard / static_cast<double>(bars.size());
      ++pieces[share];
    }
  }
  for (std::size_t share = 0; share < pieces.size(); ++share) {
    ASSERT_GT(pieces[share], 0);
    EXPECT_NEAR(heard_percent[share] / pieces[share], cello::kReturnPercents[share], 15.0);
  }
  EXPECT_LT(heard_percent.front() / pieces.front() + 20.0, heard_percent.back() / pieces.back());
}

// The solo-cello preludes leap past the octave between their two registers: 0.6%
// to 8.1% of a work's steps, the widest 18 to 27 semitones. No piece of the line
// passes either limit, bar seams and the cadential landing included, and across
// the sweep at least one step in two hundred and fifty is that wide.
TEST(FormLinearCello, StepsPastAnOctaveStayInsideTheIdiom) {
  std::size_t wide_total = 0;
  std::size_t steps_total = 0;
  for (SubjectCharacter character : kCharacters) {
    for (std::uint32_t seed : kSeeds) {
      for (bool minor : kMinorFlags) {
        for (std::uint16_t bars : testLengths(FormType::CelloPrelude)) {
          const std::vector<NoteEvent> notes = celloLine(character, seed, minor, bars);
          const std::string where = "character=" + std::to_string(static_cast<int>(character)) +
                                    " seed=" + std::to_string(seed) +
                                    " minor=" + std::to_string(minor) +
                                    " bars=" + std::to_string(bars);
          ASSERT_GT(notes.size(), 1u) << where;
          std::size_t wide = 0;
          for (std::size_t idx = 1; idx < notes.size(); ++idx) {
            const int leap = std::abs(static_cast<int>(notes[idx].pitch) -
                                      static_cast<int>(notes[idx - 1].pitch));
            EXPECT_LE(leap, 27) << where << " tick " << notes[idx].start_tick;
            wide += leap > 12 ? 1 : 0;
          }
          EXPECT_LE(static_cast<double>(wide) / static_cast<double>(notes.size() - 1), 0.081)
              << where;
          wide_total += wide;
          steps_total += notes.size() - 1;
        }
      }
    }
  }
  EXPECT_GE(wide_total * 250, steps_total) << wide_total << " of " << steps_total;
}

// A cell wider than an octave that ends on its top opens the next cell within an
// octave. The solo-cello preludes end one such sixteenth cell in six on its top and
// leave it by a tritone at most.
TEST(FormLinearCello, WideCellEndingOnItsTopIsLeftWithinAnOctave) {
  std::size_t wide_cells = 0;
  for (SubjectCharacter character : kCharacters) {
    for (std::uint32_t seed : kSeeds) {
      for (bool minor : kMinorFlags) {
        const std::vector<NoteEvent> notes = celloLine(character, seed, minor, 32);
        for (std::size_t next = 4; next < notes.size(); next += 4) {
          const auto [lo, hi] = std::minmax({notes[next - 4].pitch, notes[next - 3].pitch,
                                             notes[next - 2].pitch, notes[next - 1].pitch});
          if (hi - lo <= 12)
            continue;
          ++wide_cells;
          if (notes[next - 1].pitch == hi) {
            EXPECT_LE(std::abs(static_cast<int>(notes[next].pitch) - hi), 12)
                << "character=" << static_cast<int>(character) << " seed=" << seed
                << " minor=" << minor << " tick " << notes[next].start_tick;
          }
        }
      }
    }
  }
  EXPECT_GT(wide_cells, 0u);
}

// Only bars with a returning tone or a broken chord open into two registers, and they
// keep their seams with the running bars beside them: a stepwise bar is never entered
// or left by a step past an octave.
TEST(FormLinearCello, StepwiseBarsKeepTheirSeams) {
  constexpr int kMostSkips = 3;
  const auto stepwise = [](const std::vector<int>& bar) {
    int skips = 0;
    for (std::size_t slot = 1; slot < bar.size(); ++slot)
      skips += std::abs(bar[slot] - bar[slot - 1]) > 2 ? 1 : 0;
    return skips <= kMostSkips;
  };
  std::size_t seams = 0;
  for (SubjectCharacter character : kCharacters) {
    for (std::uint32_t seed = 1; seed <= 16; ++seed) {
      for (bool minor : kMinorFlags) {
        const auto bars = figurationBars(celloLine(character, seed, minor, 64));
        for (std::size_t bar = 1; bar < bars.size(); ++bar) {
          if (!stepwise(bars[bar - 1]) && !stepwise(bars[bar]))
            continue;
          ++seams;
          EXPECT_LE(std::abs(bars[bar].front() - bars[bar - 1].back()), 12)
              << "character=" << static_cast<int>(character) << " seed=" << seed
              << " minor=" << minor << " bar=" << bar;
        }
      }
    }
  }
  EXPECT_GT(seams, 0u);
}

// A returning tone that opens a lower register moves whole or not at all, so few bars strike
// one tone three times and its lower octave three times; the broken chords that do are left.
TEST(FormLinearCello, FewBarsStrikeOneToneInTwoOctaves) {
  std::size_t total = 0;
  std::size_t split = 0;
  for (SubjectCharacter character : kCharacters) {
    for (std::uint32_t seed = 1; seed <= 16; ++seed) {
      for (bool minor : kMinorFlags) {
        for (const std::vector<int>& bar : figurationBars(celloLine(character, seed, minor, 64))) {
          ++total;
          split += std::any_of(bar.begin(), bar.end(), [&](int tone) {
            return std::count(bar.begin(), bar.end(), tone) >= 3 &&
                   std::count(bar.begin(), bar.end(), tone - 12) >= 3;
          });
        }
      }
    }
  }
  ASSERT_GT(total, 0u);
  EXPECT_LE(split * 18, total) << split << " of " << total;
}

// The tones of the lower register form a line: next to every step past an octave
// the lower tone has a neighbour in its own register, another note within a fourth
// of it no more than a bar away.
TEST(FormLinearCello, LowTonesOfWideStepsBelongToALine) {
  std::size_t wide = 0;
  std::size_t alone = 0;
  for (SubjectCharacter character : kCharacters) {
    for (std::uint32_t seed : kSeeds) {
      for (bool minor : kMinorFlags) {
        const std::vector<NoteEvent> notes = celloLine(character, seed, minor, 64);
        for (std::size_t idx = 1; idx < notes.size(); ++idx) {
          const int step = static_cast<int>(notes[idx].pitch) - notes[idx - 1].pitch;
          if (std::abs(step) <= 12)
            continue;
          const NoteEvent& low = step < 0 ? notes[idx] : notes[idx - 1];
          const bool accompanied =
              std::any_of(notes.begin(), notes.end(), [&](const NoteEvent& note) {
                return note.start_tick != low.start_tick &&
                       note.start_tick + kTicksPerBar >= low.start_tick &&
                       note.start_tick <= low.start_tick + kTicksPerBar &&
                       std::abs(static_cast<int>(note.pitch) - low.pitch) <= 5;
              });
          ++wide;
          alone += accompanied ? 0 : 1;
        }
      }
    }
  }
  ASSERT_GT(wide, 0u);
  EXPECT_LE(alone * 30, wide) << alone << " of " << wide;
}

// The held leading tone of the landing is never approached from its own
// octave: the landing vet ranks that closing behind every other approach, so
// the ornament pass cannot turn the seam into a seventh.
TEST(FormLinearCello, NoOctaveDropIntoTheLanding) {
  struct Cell {
    SubjectCharacter character;
    Key tonic;
    bool minor;
    std::uint16_t bars;
    std::uint32_t seed;
  };
  std::vector<Cell> cells = {
      {SubjectCharacter::Noble, Key::C, false, 24, 4},
      {SubjectCharacter::Noble, Key::F, false, 24, 4},
      {SubjectCharacter::Noble, Key::C, false, 128, 2},
      {SubjectCharacter::Playful, Key::F, false, 128, 2},
      {SubjectCharacter::Restless, Key::F, false, 128, 2},
      {SubjectCharacter::Severe, Key::F, false, 128, 2},
  };
  for (SubjectCharacter character : kCharacters)
    for (std::uint32_t seed : kSeeds)
      for (bool minor : kMinorFlags)
        for (std::uint16_t bars : testLengths(FormType::CelloPrelude))
          cells.push_back({character, Key::C, minor, bars, seed});
  for (const Cell& cell : cells) {
    ComposeRequest req;
    req.form = FormType::CelloPrelude;
    req.character = cell.character;
    req.tonic = cell.tonic;
    req.is_minor = cell.minor;
    req.target_bars = cell.bars;
    req.seed = cell.seed;
    HarnessFixture fx;
    ASSERT_EQ(buildFormFixture(req, &fx), FormDirectorStatus::Ok);
    std::vector<NoteEvent> notes = Composer{}.run(fx.material, fx.harmony, fx.voice_plan).notes;
    std::sort(notes.begin(), notes.end(),
              [](const NoteEvent& x, const NoteEvent& y) { return x.start_tick < y.start_tick; });
    const auto held = std::find_if(notes.begin(), notes.end(), [](const NoteEvent& note) {
      return note.duration >= kTicksPerBar;
    });
    ASSERT_TRUE(held != notes.end() && held != notes.begin());
    EXPECT_NE(std::abs(static_cast<int>(held->pitch) - static_cast<int>((held - 1)->pitch)), 12)
        << "character=" << static_cast<int>(cell.character)
        << " tonic=" << static_cast<int>(cell.tonic) << " minor=" << cell.minor
        << " bars=" << cell.bars << " seed=" << cell.seed;
  }
}

// The line sounds inside the solo cello compass in every output key: the
// builder bounds its register by the key's transposition, so the lowest and
// highest sounding pitches (composed pitch plus that offset; the output octave
// shift is zero for a line already inside the compass) stay within C2-A5.
TEST(FormLinearCello, SoundsInsideTheSoloCompassInEveryKey) {
  constexpr std::array<Key, 12> kKeys = {{Key::C, Key::Cs, Key::D, Key::Eb, Key::E, Key::F, Key::Fs,
                                          Key::G, Key::Ab, Key::A, Key::Bb, Key::B}};
  const std::uint16_t natural = formSpec(FormType::CelloPrelude).natural_bars;
  for (Key key : kKeys) {
    const int offset = keyTranspositionSemitones(key);
    for (SubjectCharacter character : kCharacters) {
      for (std::uint32_t seed : kSeeds) {
        for (bool minor : kMinorFlags) {
          for (std::uint16_t bars :
               {natural, static_cast<std::uint16_t>(32), static_cast<std::uint16_t>(128)}) {
            ComposeRequest req;
            req.form = FormType::CelloPrelude;
            req.seed = seed;
            req.is_minor = minor;
            req.target_bars = bars;
            req.character = character;
            req.tonic = key;
            HarnessFixture fx;
            ASSERT_EQ(buildFormFixture(req, &fx), FormDirectorStatus::Ok);
            std::vector<NoteEvent> notes =
                Composer{}.run(fx.material, fx.harmony, fx.voice_plan).notes;
            ASSERT_FALSE(notes.empty());
            std::sort(notes.begin(), notes.end(), [](const NoteEvent& x, const NoteEvent& y) {
              return x.start_tick < y.start_tick;
            });
            int lowest = 127;
            int highest = 0;
            for (std::size_t idx = 0; idx < notes.size(); ++idx) {
              const int pitch = static_cast<int>(notes[idx].pitch);
              lowest = std::min(lowest, pitch + offset);
              highest = std::max(highest, pitch + offset);
            }
            const std::string where = std::string("key=") + keyToString(key) +
                                      " character=" + std::to_string(static_cast<int>(character)) +
                                      " seed=" + std::to_string(seed) +
                                      " minor=" + std::to_string(minor) +
                                      " bars=" + std::to_string(bars);
            EXPECT_GE(lowest, string_range::kCelloLow) << where;
            EXPECT_LE(highest, string_range::kCelloHigh) << where;
          }
        }
      }
    }
  }
}

// The cello's per-beat cell contour varies across 4-bar cycles: the cycles' opening
// cells trace distinct figures, read via the cell's interval signature (pitch deltas
// from the cell's first note).
TEST(FormLinearCello, CellContourRotatesAcrossCycles) {
  for (std::uint32_t seed : kSeeds) {
    const ComposeResult r = build(FormType::CelloPrelude, seed, /*is_minor=*/false, 32, nullptr);
    std::vector<NoteEvent> notes = r.notes;
    std::sort(notes.begin(), notes.end(),
              [](const NoteEvent& x, const NoteEvent& y) { return x.start_tick < y.start_tick; });
    // 30 sixteenth bars + the two held cadential-landing notes.
    ASSERT_GE(notes.size(), 30u * 16u + 2u);
    std::set<std::array<int, 3>> signatures;
    for (int cycle = 0; cycle < 8; ++cycle) {
      // First cell (four sixteenths) of the cycle's first bar.
      const std::size_t base = static_cast<std::size_t>(cycle) * 4 * 16;
      std::array<int, 3> sig{};
      for (int idx = 1; idx < 4; ++idx)
        sig[static_cast<std::size_t>(idx - 1)] =
            static_cast<int>(notes[base + static_cast<std::size_t>(idx)].pitch) -
            static_cast<int>(notes[base].pitch);
      signatures.insert(sig);
    }
    EXPECT_GE(signatures.size(), 2u) << "seed " << seed << ": cell contour must rotate";
  }
}

// A long (64-bar) cello line keeps its melodic-interval BIGRAM surface spread:
// the reference corpus's most common bigram carries only ~2.6% of the mass,
// while a single figure looped bar after bar concentrates >12% on one pendulum
// bigram. The piece's own mix of runs, returning tones, broken chords and mixtures
// holds the top bigram at or below a tenth of all transitions.
TEST(FormLinearCello, LongFormBigramSurfaceStaysSpread) {
  for (std::uint32_t seed : {1u, 5u, 42u}) {
    const ComposeResult r = build(FormType::CelloPrelude, seed, /*is_minor=*/false, 64, nullptr);
    std::vector<NoteEvent> notes = r.notes;
    std::sort(notes.begin(), notes.end(),
              [](const NoteEvent& x, const NoteEvent& y) { return x.start_tick < y.start_tick; });
    ASSERT_GE(notes.size(), 3u);
    std::map<std::pair<int, int>, int> bigrams;
    int total = 0;
    for (std::size_t idx = 2; idx < notes.size(); ++idx) {
      const int first =
          static_cast<int>(notes[idx - 1].pitch) - static_cast<int>(notes[idx - 2].pitch);
      const int second =
          static_cast<int>(notes[idx].pitch) - static_cast<int>(notes[idx - 1].pitch);
      ++bigrams[{first, second}];
      ++total;
    }
    int top = 0;
    for (const auto& [bigram, count] : bigrams)
      top = std::max(top, count);
    EXPECT_LE(static_cast<double>(top) / static_cast<double>(total), 0.10)
        << "seed " << seed << ": top bigram " << top << "/" << total;
  }
}

// Share of a line's bars whose exact pitch sequence another bar also states.
double restatedBarShare(const std::vector<NoteEvent>& notes) {
  std::map<Tick, std::vector<std::uint8_t>> bars;
  for (const NoteEvent& note : notes)
    bars[note.start_tick / kTicksPerBar].push_back(note.pitch);
  std::map<std::vector<std::uint8_t>, int> statements;
  for (const auto& [bar, pitches] : bars)
    ++statements[pitches];
  int restated = 0;
  for (const auto& [bar, pitches] : bars) {
    if (statements[pitches] > 1)
      ++restated;
  }
  return bars.empty() ? 0.0 : static_cast<double>(restated) / static_cast<double>(bars.size());
}

// A piece rarely states the same bar twice. The solo-suite preludes restate
// about a tenth of their bars, mostly as an echo of the bar just heard. A bar is a
// figure over a chord and an anchor and ranks behind every fresh one once stated, so
// a piece of any length stays under that share.
TEST(FormLinearCello, BarsRarelyRestateWithinAPiece) {
  struct Ceiling {
    std::uint16_t bars;
    double per_piece;
    double mean;
  };
  for (const Ceiling& ceiling : {Ceiling{32, 0.125, 0.03}, Ceiling{128, 0.125, 0.03}}) {
    double total = 0.0;
    int pieces = 0;
    for (SubjectCharacter character : kCharacters) {
      for (std::uint32_t seed : kSeeds) {
        for (bool minor : kMinorFlags) {
          const double share = restatedBarShare(celloLine(character, seed, minor, ceiling.bars));
          EXPECT_LE(share, ceiling.per_piece)
              << "character=" << static_cast<int>(character) << " seed=" << seed
              << " minor=" << minor << " bars=" << ceiling.bars;
          total += share;
          ++pieces;
        }
      }
    }
    EXPECT_LE(total / pieces, ceiling.mean) << "bars=" << ceiling.bars;
  }
}

// The seed reaches the notes, not only the phase of one rotation: the progression turns
// on the seed modulo a divisor of 12, so two seeds twelve apart share it and differ
// through the figures.
TEST(FormLinearCello, SeedsTwelveApartComposeDifferentPieces) {
  std::vector<std::vector<std::uint8_t>> lines;
  for (std::uint32_t seed = 1; seed <= 24; ++seed) {
    std::vector<std::uint8_t> pitches;
    for (const NoteEvent& note : celloLine(SubjectCharacter::Severe, seed, /*minor=*/false, 32))
      pitches.push_back(note.pitch);
    ASSERT_FALSE(pitches.empty());
    lines.push_back(pitches);
  }
  for (std::size_t idx = 0; idx + 12 < lines.size(); ++idx)
    EXPECT_NE(lines[idx], lines[idx + 12]) << "seeds " << idx + 1 << " and " << idx + 13;
  const std::set<std::vector<std::uint8_t>> distinct(lines.begin(), lines.end());
  EXPECT_GE(distinct.size(), 20u) << "of " << lines.size() << " seeds";
}

// Every character composes its own line: no two draw the same mix of bar kinds at one
// seed, and each reads its own figures, so the pieces differ for every pair.
TEST(FormLinearCello, EveryCharacterComposesADifferentLine) {
  const std::uint16_t bars = formSpec(FormType::CelloPrelude).natural_bars;
  for (bool minor : kMinorFlags) {
    for (std::uint32_t seed = 1; seed <= 64; ++seed) {
      std::array<std::vector<std::uint8_t>, 4> lines;
      for (std::size_t idx = 0; idx < kCharacters.size(); ++idx) {
        for (const NoteEvent& note : celloLine(kCharacters[idx], seed, minor, bars))
          lines[idx].push_back(note.pitch);
        ASSERT_FALSE(lines[idx].empty());
      }
      for (std::size_t lhs = 0; lhs < lines.size(); ++lhs) {
        for (std::size_t rhs = lhs + 1; rhs < lines.size(); ++rhs) {
          EXPECT_NE(lines[lhs], lines[rhs])
              << "seed=" << seed << " minor=" << minor << " characters " << lhs << " and " << rhs;
        }
      }
    }
  }
}

// A minor cello prelude never leaks an augmented second into the cadential
// landing. The figuration loop stops two bars short of the appended landing,
// and the final figuration bar's closing cell is vetted so its implicit
// bass/top streams voice-lead into the landing trill (whose lower turn note is
// the out-of-harmonic-minor sixth degree) without a forbidden leap. This swept
// the whole minor-seed range; the seeds below include the JS preset seeds and
// several formerly-failing low seeds, at the natural cadence length where the
// landing seam is exercised.
TEST(FormLinearCello, MinorLandingSeamHasNoAugmentedSecond) {
  const std::uint16_t bars = testLengths(FormType::CelloPrelude)[0];
  for (std::uint32_t seed : {5u, 6u, 11u, 17u, 23u, 26u, 42u, 179622u, 273227u, 448290u}) {
    const ComposeResult r = build(FormType::CelloPrelude, seed, /*is_minor=*/true, bars, nullptr);
    EXPECT_EQ(r.validation.status, ValidationStatus::Ok)
        << "seed=" << seed << " first=" << firstFailure(r);
    EXPECT_TRUE(r.validation.failures.empty()) << "seed=" << seed << " first=" << firstFailure(r);
  }
}

TEST(FormLinearCello, MinorFigurationRaisesLeadingToneOnlyOverDominant) {
  const std::uint16_t bars = testLengths(FormType::CelloPrelude)[0];
  for (std::uint32_t seed : {1u, 42u, 99u}) {
    HarnessFixture fx;
    const ComposeResult result = build(FormType::CelloPrelude, seed, /*is_minor=*/true, bars, &fx);
    ASSERT_EQ(result.validation.status, ValidationStatus::Ok) << "seed=" << seed;
    for (const MaterialNote& note : fx.material.arpeggio_template.notes) {
      const std::size_t bar = static_cast<std::size_t>(note.start_tick / kTicksPerBar);
      ASSERT_LT(bar, fx.harmony.chords.size());
      const ChordEvent& chord = fx.harmony.chords[bar];
      if (chord.root_pc != 7) {
        EXPECT_NE(note.pitch % 12, 11)
            << "seed=" << seed << " non-dominant bar=" << bar << " leaked leading tone";
      }
    }
  }
}

// --- TrioSonata -------------------------------------------------------------

TEST(FormLinearTrio, ValidatesCleanAcrossMatrix) {
  for (std::uint32_t seed : kSeeds) {
    for (bool minor : kMinorFlags) {
      for (std::uint16_t bars : testLengths(FormType::TrioSonata)) {
        HarnessFixture fx;
        const ComposeResult r = build(FormType::TrioSonata, seed, minor, bars, &fx);
        EXPECT_EQ(r.validation.status, ValidationStatus::Ok)
            << "seed=" << seed << " minor=" << minor << " bars=" << bars
            << " first=" << firstFailure(r);
        EXPECT_TRUE(r.validation.failures.empty())
            << "seed=" << seed << " minor=" << minor << " bars=" << bars
            << " first=" << firstFailure(r);
        EXPECT_FALSE(r.notes.empty());
      }
    }
  }
}

TEST(FormLinearTrio, IsDeterministic) {
  for (std::uint32_t seed : kSeeds) {
    for (bool minor : kMinorFlags) {
      const std::uint16_t bars = testLengths(FormType::TrioSonata)[1];
      const ComposeResult a = build(FormType::TrioSonata, seed, minor, bars, nullptr);
      const ComposeResult b = build(FormType::TrioSonata, seed, minor, bars, nullptr);
      ASSERT_EQ(a.notes.size(), b.notes.size()) << "seed=" << seed << " minor=" << minor;
      for (std::size_t i = 0; i < a.notes.size(); ++i) {
        EXPECT_EQ(a.notes[i].start_tick, b.notes[i].start_tick);
        EXPECT_EQ(a.notes[i].pitch, b.notes[i].pitch);
        EXPECT_EQ(a.notes[i].voice, b.notes[i].voice);
      }
    }
  }
}

// The continuo states the harmony where it is heard and walks between those
// points: a chord-tone onset on every beat, and the gaps a single diatonic tone
// bridges filled with a connecting eighth. So its rhythm is quarters plus
// eighth pairs -- never anything longer inside the piece, never more than one
// connecting tone in a beat, and never a beat without an onset of its own. The
// one exception is a declared suspension resolving a quarter after the bar head:
// the pedal holds that bar's root as a half note through the resolution.
TEST(FormLinearTrio, ThreeDistinctVoicesAndPedalWalksLow) {
  for (std::uint32_t seed : kSeeds) {
    for (bool minor : kMinorFlags) {
      for (std::uint16_t bars : testLengths(FormType::TrioSonata)) {
        HarnessFixture fx;
        const ComposeResult r = build(FormType::TrioSonata, seed, minor, bars, &fx);
        ASSERT_FALSE(r.notes.empty());

        // Three distinct voices present.
        bool seen[3] = {false, false, false};
        for (const NoteEvent& note : r.notes) {
          ASSERT_LT(note.voice, 3) << "unexpected voice " << static_cast<int>(note.voice);
          seen[note.voice] = true;
        }
        EXPECT_TRUE(seen[0] && seen[1] && seen[2])
            << "seed=" << seed << " minor=" << minor << " bars=" << bars;

        const int realized = realizedBars(fx);
        const Tick final_bar_tick = static_cast<Tick>(realized - 1) * kTicksPerBar;
        constexpr Tick kEighth = kTicksPerBeat / 2;
        std::set<Tick> quarter_resolutions;
        for (const SuspensionPattern& pattern : fx.material.suspension_patterns) {
          if (pattern.resolution_tick - pattern.suspension_tick == kTicksPerBeat)
            quarter_resolutions.insert(pattern.suspension_tick);
        }
        std::set<Tick> held_beats;
        std::map<Tick, int> onsets_at;
        int pedal_notes = 0;
        for (const NoteEvent& note : r.notes) {
          if (note.voice != 2)
            continue;
          ++pedal_notes;
          ++onsets_at[note.start_tick];
          if (note.start_tick >= final_bar_tick) {
            EXPECT_EQ(note.duration, static_cast<Tick>(kTicksPerBar))
                << "pedal final note not held; seed=" << seed;
          } else if (note.duration == 2 * kTicksPerBeat &&
                     quarter_resolutions.count(note.start_tick) != 0) {
            held_beats.insert(note.start_tick + kTicksPerBeat);
          } else {
            EXPECT_TRUE(note.duration == static_cast<Tick>(kTicksPerBeat) ||
                        note.duration == kEighth)
                << "pedal note is neither a quarter nor an eighth; seed=" << seed
                << " tick=" << note.start_tick << " duration=" << note.duration;
            EXPECT_EQ(note.start_tick % kEighth, 0u)
                << "pedal onset off the eighth grid; seed=" << seed;
          }
          EXPECT_LE(note.pitch, 55) << "pedal out of low register; seed=" << seed;
        }
        // Every beat of the walking region carries exactly one onset, and any
        // off-beat onset is the connecting eighth of the beat it follows.
        for (Tick tick = 0; tick < final_bar_tick; tick += kEighth) {
          const int count = onsets_at.count(tick) ? onsets_at[tick] : 0;
          if (tick % kTicksPerBeat == 0) {
            EXPECT_EQ(count, held_beats.count(tick) != 0 ? 0 : 1)
                << "beat without a single pedal onset at tick " << tick << "; seed=" << seed
                << " minor=" << minor << " bars=" << bars;
          } else {
            EXPECT_LE(count, 1) << "two pedal onsets on one off-beat at tick " << tick;
          }
        }
        // At least one per beat plus the held final bar, and at most one
        // connecting tone per beat on top of that.
        EXPECT_GE(pedal_notes, 4 * (realized - 1) + 1 - static_cast<int>(held_beats.size()))
            << "seed=" << seed << " minor=" << minor << " bars=" << bars;
        EXPECT_LE(pedal_notes, 8 * (realized - 1) + 1)
            << "seed=" << seed << " minor=" << minor << " bars=" << bars;
      }
    }
  }
}

// The continuo is a melodic line, not a harmonic marker: a clear majority of
// its motion is by step or by the third the connecting tone bridges, and it
// does not restate a pitch where a line would move. Both shares are read on the
// shipped notes, which is where the earlier root-fifth-root cell showed up as a
// bass that stepped almost nowhere and repeated nearly a third of its onsets.
TEST(FormLinearTrio, PedalWalksByStepInsteadOfMarkingTheChord) {
  for (std::uint32_t seed : kSeeds) {
    for (bool minor : kMinorFlags) {
      for (std::uint16_t bars : testLengths(FormType::TrioSonata)) {
        const ComposeResult r = build(FormType::TrioSonata, seed, minor, bars, nullptr);
        std::vector<NoteEvent> pedal;
        for (const NoteEvent& note : r.notes) {
          if (note.voice == 2)
            pedal.push_back(note);
        }
        std::stable_sort(pedal.begin(), pedal.end(),
                         [](const NoteEvent& lhs, const NoteEvent& rhs) {
                           return lhs.start_tick < rhs.start_tick;
                         });
        ASSERT_GE(pedal.size(), 2u);
        int steps = 0;
        int repeats = 0;
        for (std::size_t idx = 1; idx < pedal.size(); ++idx) {
          const int interval =
              std::abs(static_cast<int>(pedal[idx].pitch) - static_cast<int>(pedal[idx - 1].pitch));
          if (interval >= 1 && interval <= 2)
            ++steps;
          if (interval == 0)
            ++repeats;
        }
        const int intervals = static_cast<int>(pedal.size()) - 1;
        EXPECT_GE(steps * 100, intervals * 30)
            << "pedal steps in only " << steps << "/" << intervals << " intervals; seed=" << seed
            << " minor=" << minor << " bars=" << bars;
        EXPECT_LE(repeats * 100, intervals * 15)
            << "pedal repeats a pitch in " << repeats << "/" << intervals
            << " intervals; seed=" << seed << " minor=" << minor << " bars=" << bars;
      }
    }
  }
}

TEST(FormLinearTrio, ManualRegistersOverlapWhilePedalStaysBelowThem) {
  // The manual bands intentionally overlap; only the pedal has a strict
  // register separation from both hands. Momentary V0/V1 exchanges are
  // governed by the form-level trio policy and are checked separately.
  for (std::uint32_t seed : kSeeds) {
    for (bool minor : kMinorFlags) {
      const std::uint16_t bars = testLengths(FormType::TrioSonata)[0];
      const ComposeResult r = build(FormType::TrioSonata, seed, minor, bars, nullptr);
      std::uint8_t v2_max = 0;
      std::uint8_t v1_min = 255;
      std::uint8_t v1_max = 0;
      std::uint8_t v0_min = 255;
      for (const NoteEvent& note : r.notes) {
        if (note.voice == 2)
          v2_max = std::max(v2_max, note.pitch);
        else if (note.voice == 1) {
          v1_min = std::min(v1_min, note.pitch);
          v1_max = std::max(v1_max, note.pitch);
        } else if (note.voice == 0)
          v0_min = std::min(v0_min, note.pitch);
      }
      EXPECT_LT(v2_max, v1_min) << "pedal crosses mid; seed=" << seed << " minor=" << minor;
      EXPECT_LT(v2_max, v0_min) << "pedal crosses top; seed=" << seed << " minor=" << minor;
      EXPECT_LE(v0_min, v1_max) << "manual ranges do not overlap; seed=" << seed
                                << " minor=" << minor;
    }
  }
}

// The intra-beat cell keeps an oblique repeat of its beat anchor in reserve as
// the escape of last resort: a repeated pitch cannot form a perfect motion with
// anything, so it is the one tone available when the mirrored cell tone falls
// outside this voice's band -- and V1's band is nine semitones wide, so a cell
// stepping away from the floor has its mirror below the floor.
//
// The reserve has a cost, which is what this pins. Repeating the anchor flattens
// the cell into a held tone, so the repeat must stay LAST among the escapes; put
// it first and the line stalls wherever the guard is busiest. Four is one beat
// of eighths, which the sparse manual line reaches on its own; a line that walks
// past it is being held there by the escape rather than by its own figure.
TEST(FormLinearTrio, EscapeToTheAnchorNeverFlattensALine) {
  for (std::uint32_t seed : kSeeds) {
    for (bool minor : kMinorFlags) {
      for (std::uint16_t bars : testLengths(FormType::TrioSonata)) {
        const ComposeResult r = build(FormType::TrioSonata, seed, minor, bars, nullptr);
        for (VoiceId voice = 0; voice < 3; ++voice) {
          std::vector<NoteEvent> line;
          for (const NoteEvent& note : r.notes) {
            if (note.voice == voice)
              line.push_back(note);
          }
          std::stable_sort(line.begin(), line.end(),
                           [](const NoteEvent& lhs, const NoteEvent& rhs) {
                             return lhs.start_tick < rhs.start_tick;
                           });
          int run = line.empty() ? 0 : 1;
          for (std::size_t idx = 1; idx < line.size(); ++idx) {
            run = (line[idx].pitch == line[idx - 1].pitch) ? run + 1 : 1;
            EXPECT_LE(run, 4) << "seed " << seed << " minor " << minor << " bars " << bars << " v"
                              << static_cast<int>(voice) << " holds pitch "
                              << static_cast<int>(line[idx].pitch) << " for " << run
                              << " onsets ending at tick " << line[idx].start_tick;
          }
        }
      }
    }
  }
}

TEST(FormLinearTrio, CadenceHasMomentaryManualExchangeWithoutPerfectParallel) {
  // Seeds that reach the prepared cadence meeting. The raised tone must be a
  // degree the scale spells over that bar's chord, so a meeting that would need
  // a chromatic raise keeps its plain cadence -- in minor, over the spelled
  // dominant, that is nearly every meeting; the ordinary validator then proves
  // that no parallel fifth or octave was introduced by allowing the exchange.
  constexpr detail::ChordSpec kDominant{7, false};
  std::size_t exchanges = 0;
  for (bool minor : kMinorFlags) {
    const detail::Mode mode = minor ? detail::Mode::Minor : detail::Mode::Major;
    for (std::uint32_t seed = 1; seed <= 60; ++seed) {
      HarnessFixture fixture;
      const ComposeResult result = build(FormType::TrioSonata, seed, minor, /*bars=*/16, &fixture);
      ASSERT_TRUE(result.validation.failures.empty())
          << "seed " << seed << ": " << firstFailure(result);
      bool saw_exchange = false;
      for (const NoteEvent& lower : result.notes) {
        if (lower.voice != 1)
          continue;
        for (const NoteEvent& upper : result.notes) {
          if (upper.voice != 0 || upper.start_tick > lower.start_tick ||
              lower.start_tick >= upper.start_tick + upper.duration || lower.pitch <= upper.pitch) {
            continue;
          }
          saw_exchange = true;
          EXPECT_TRUE(detail::inScale(lower.pitch, mode) ||
                      detail::inScale(lower.pitch, mode, &kDominant))
              << "seed " << seed << ": exchange raised V1 to chromatic pitch "
              << static_cast<int>(lower.pitch);
        }
      }
      exchanges += saw_exchange ? 1 : 0;
      EXPECT_FALSE(hasRule(result.validation, "parallel_fifth")) << "seed " << seed;
      EXPECT_FALSE(hasRule(result.validation, "parallel_octave")) << "seed " << seed;
    }
  }
  EXPECT_GT(exchanges, 0u) << "no seed reached the cadence exchange";
}

// Both true-parallel classes are closed for this form, so the shipped surface
// must be free of them at every union onset -- not merely at the pairs any one
// guard happens to read. The three lines are guarded in sequence (the second
// manual against the first, the pedal against both), and two later passes
// rewrite what those verdicts were made against: the cadential figure replaces
// a window of the middle voice and pins the pedal under its own resolution.
// The claim is therefore only worth anything asserted on the finished notes.
//
// Several bar counts, because the figure lands a different number of bars from
// the end as the piece lengthens, and the voice it disturbs -- the pedal, in a
// band a triad puts three tones in -- is the one with the least room to answer.
TEST(FormLinearTrio, ShippedTextureIsFreeOfParallelPerfects) {
  for (bool minor : kMinorFlags) {
    for (std::uint16_t bars : testLengths(FormType::TrioSonata)) {
      for (std::uint32_t seed : kSeeds) {
        const ComposeResult result = build(FormType::TrioSonata, seed, minor, bars, nullptr);
        expectNoParallelPerfect(result, "minor=" + std::to_string(minor) + " bars=" +
                                            std::to_string(bars) + " seed=" + std::to_string(seed));
      }
    }
  }
}

// The sparse manual line writes an eighth and an eighth rest per beat, and a
// parallel is heard note to note across that rest. Each manual's "from" tone is
// therefore its latest onset before the shared onset, never a one-tick-back
// sample that a rest silences. Read on the composed notes: the pair the second
// manual's guard is built against.
TEST(FormLinearTrio, ManualPairIsFreeOfParallelsAcrossARest) {
  std::size_t across_rest_pairs = 0;
  for (bool minor : kMinorFlags) {
    for (std::uint16_t bars : testLengths(FormType::TrioSonata)) {
      for (std::uint32_t seed : kSeeds) {
        const ComposeResult result = build(FormType::TrioSonata, seed, minor, bars, nullptr);
        std::vector<NoteEvent> manual[2];
        for (const NoteEvent& note : result.notes) {
          if (note.voice < 2)
            manual[note.voice].push_back(note);
        }
        const auto sounding = [&](int voice, Tick tick) {
          int pitch = -1;
          for (const NoteEvent& note : manual[voice]) {
            if (note.start_tick <= tick && tick < note.start_tick + note.duration)
              pitch = note.pitch;
          }
          return pitch;
        };
        // From tone: the latest onset strictly before `tick` when the voice
        // attacks at `tick`, else the tone it sustains through it.
        const auto from_tone = [&](int voice, Tick tick) {
          int pitch = -1;
          Tick best = 0;
          bool attacks = false;
          for (const NoteEvent& note : manual[voice]) {
            attacks = attacks || note.start_tick == tick;
            if (note.start_tick < tick && (pitch < 0 || note.start_tick >= best)) {
              best = note.start_tick;
              pitch = note.pitch;
            }
          }
          return attacks ? pitch : sounding(voice, tick);
        };
        std::set<Tick> onsets;
        for (const auto& line : manual) {
          for (const NoteEvent& note : line)
            onsets.insert(note.start_tick);
        }
        for (Tick tick : onsets) {
          const int top = sounding(0, tick);
          const int mid = sounding(1, tick);
          const int top_prev = from_tone(0, tick);
          const int mid_prev = from_tone(1, tick);
          if (top < 0 || mid < 0 || top_prev < 0 || mid_prev < 0)
            continue;
          if (sounding(0, tick - 1) < 0 || sounding(1, tick - 1) < 0)
            ++across_rest_pairs;
          EXPECT_FALSE(formsStrictPerfectParallel(mid_prev, mid, top_prev, top))
              << "minor=" << minor << " bars=" << bars << " seed=" << seed << " tick " << tick
              << " (" << top_prev << "->" << top << " over " << mid_prev << "->" << mid << ")";
        }
      }
    }
  }
  ASSERT_GT(across_rest_pairs, 0u) << "no onset followed a manual rest, so nothing was judged";
}

// The Noble dotted figure (dotted-quarter + eighth) is the only V1 vocabulary
// that places two tones from one beat anchor, and the short one is what the
// other manual voice actually meets on the off-beat. The pair is chosen as a
// unit: an anchor that clears the strong beat on its own can still force its
// neighbour into a perfect interval on the dotted seam, and with the anchor
// already placed at the band floor there is no substitute tone left to escape
// with. Selecting the anchor with its tail in view leaves no such site, so this
// is pinned at zero rather than held under a ceiling.
TEST(FormLinearTrio, NobleDottedShortNoteIsJudgedAgainstTheOtherManual) {
  constexpr Tick kDottedQuarter = kTicksPerBeat + kTicksPerBeat / 2;
  constexpr Tick kEighth = kTicksPerBeat / 2;

  std::size_t dotted_pairs = 0;
  std::size_t parallel_shorts = 0;
  std::size_t hidden_shorts = 0;
  for (std::uint32_t seed : kSeeds) {
    for (bool minor : kMinorFlags) {
      for (std::uint16_t bars : testLengths(FormType::TrioSonata)) {
        ComposeRequest req;
        req.form = FormType::TrioSonata;
        req.seed = seed;
        req.is_minor = minor;
        req.target_bars = bars;
        req.character = SubjectCharacter::Noble;  // the only prefer_dotted profile.
        HarnessFixture fixture;
        ASSERT_EQ(buildFormFixture(req, &fixture), FormDirectorStatus::Ok);
        const ComposeResult result =
            Composer{}.run(fixture.material, fixture.harmony, fixture.voice_plan);

        std::vector<NoteEvent> top;
        std::vector<NoteEvent> mid;
        for (const NoteEvent& note : result.notes) {
          if (note.voice == 0)
            top.push_back(note);
          else if (note.voice == 1)
            mid.push_back(note);
        }
        std::stable_sort(top.begin(), top.end(), [](const NoteEvent& lhs, const NoteEvent& rhs) {
          return lhs.start_tick < rhs.start_tick;
        });
        std::stable_sort(mid.begin(), mid.end(), [](const NoteEvent& lhs, const NoteEvent& rhs) {
          return lhs.start_tick < rhs.start_tick;
        });
        // Latest-starting note covering the tick wins, matching how the guard
        // reads the registry it was built against.
        const auto top_sounding = [&](Tick tick) {
          int pitch = -1;
          for (const NoteEvent& note : top) {
            if (note.start_tick > tick)
              break;
            if (tick < note.start_tick + note.duration)
              pitch = note.pitch;
          }
          return pitch;
        };

        for (std::size_t idx = 0; idx + 1 < mid.size(); ++idx) {
          const NoteEvent& longn = mid[idx];
          const NoteEvent& shortn = mid[idx + 1];
          // The dotted figure sits on a half-bar boundary and is the only V1
          // shape pairing a dotted quarter with an eighth on its tail.
          if (longn.duration != kDottedQuarter || shortn.duration != kEighth)
            continue;
          if (longn.start_tick % (2 * kTicksPerBeat) != 0)
            continue;
          if (shortn.start_tick != longn.start_tick + kDottedQuarter)
            continue;
          ++dotted_pairs;
          const int other_prev = top_sounding(shortn.start_tick - 1);
          const int other_curr = top_sounding(shortn.start_tick);
          if (other_prev < 0 || other_curr < 0)
            continue;
          if (formsStrictPerfectParallel(longn.pitch, shortn.pitch, other_prev, other_curr))
            ++parallel_shorts;
          else if (formsPerfectParallel(longn.pitch, shortn.pitch, other_prev, other_curr))
            ++hidden_shorts;
        }
      }
    }
  }
  ASSERT_GT(dotted_pairs, 0u) << "no dotted figure was emitted, so nothing was judged";
  EXPECT_EQ(parallel_shorts, 0u)
      << parallel_shorts << " of " << dotted_pairs
      << " dotted short notes step into a true parallel with the other manual voice";
  EXPECT_EQ(hidden_shorts, 0u)
      << hidden_shorts << " of " << dotted_pairs
      << " dotted short notes reach a perfect interval by a hidden approach";
}

TEST(FormLinearTrio, DensityRisesTowardClimaxCycle) {
  // The upper-voice note count in the climax 4-bar cycle exceeds the count in
  // the opening (Establish) cycle: the arc density curve genuinely shapes the
  // texture. Use a long piece so the curve has room.
  for (std::uint32_t seed : kSeeds) {
    const std::uint16_t bars = 128;
    const ComposeResult r = build(FormType::TrioSonata, seed, /*is_minor=*/false, bars, nullptr);

    // Locate the climax cycle.
    const std::size_t cycle_count = static_cast<std::size_t>(bars) / 4;
    std::size_t climax_cycle = 0;
    for (std::size_t c = 0; c < cycle_count; ++c) {
      if (arcPoint(c, cycle_count).is_climax) {
        climax_cycle = c;
        break;
      }
    }
    ASSERT_GT(climax_cycle, 0u);

    auto upperNotesInCycle = [&](std::size_t cycle) {
      const Tick lo = static_cast<Tick>(cycle * 4) * kTicksPerBar;
      const Tick hi = lo + static_cast<Tick>(4) * kTicksPerBar;
      int count = 0;
      for (const NoteEvent& note : r.notes) {
        if (note.voice == 2)
          continue;  // pedal density is constant.
        if (note.start_tick >= lo && note.start_tick < hi)
          ++count;
      }
      return count;
    };

    EXPECT_GT(upperNotesInCycle(climax_cycle), upperNotesInCycle(0))
        << "seed=" << seed << " climax_cycle=" << climax_cycle;
  }
}

TEST(FormLinearTrio, FinalBarHarmonyIsTonic) {
  for (std::uint32_t seed : kSeeds) {
    for (bool minor : kMinorFlags) {
      for (std::uint16_t bars : testLengths(FormType::TrioSonata)) {
        HarnessFixture fx;
        build(FormType::TrioSonata, seed, minor, bars, &fx);
        ASSERT_FALSE(fx.harmony.chords.empty());
        EXPECT_EQ(fx.harmony.chords.back().root_pc, 0)
            << "seed=" << seed << " minor=" << minor << " bars=" << bars;
      }
    }
  }
}

// Every beat onset of every trio voice lands on a chord tone, so the per-beat
// vertical sample (the scorer's vertical_dissonance_ratio) is consonant: at
// each beat the sounding pitches form only consonant interval classes. This
// guards the per-beat chord-tone anchoring of the two manual voices that drives
// the dissonance ratio to ~0. A declared suspension is a dissonance by design, so
// its held tone and its resolution onset are not sampled; a passing tone that
// opens the beat after a resolution is.
TEST(FormLinearTrio, BeatOnsetsAreVerticallyConsonant) {
  // Dissonant interval classes (mod 12): m2 M2 TT m7 M7.
  auto isDissonant = [](int interval_class) {
    const int ic = ((interval_class % 12) + 12) % 12;
    return ic == 1 || ic == 2 || ic == 6 || ic == 10 || ic == 11;
  };
  for (std::uint32_t seed : kSeeds) {
    for (bool minor : kMinorFlags) {
      for (std::uint16_t bars : testLengths(FormType::TrioSonata)) {
        HarnessFixture fx;
        const ComposeResult r = build(FormType::TrioSonata, seed, minor, bars, &fx);
        ASSERT_FALSE(r.notes.empty());
        const Tick piece_end = static_cast<Tick>(realizedBars(fx)) * kTicksPerBar;

        int samples = 0;
        int dissonant = 0;
        for (Tick tick = 0; tick < piece_end; tick += kTicksPerBeat) {
          std::vector<std::uint8_t> sounding;
          for (const NoteEvent& note : r.notes) {
            if (note.start_tick <= tick && tick < note.start_tick + note.duration &&
                !isDeclaredSuspensionTone(fx.material.suspension_patterns, note.voice, tick))
              sounding.push_back(note.pitch);
          }
          if (sounding.size() < 2)
            continue;
          ++samples;
          bool bad = false;
          for (std::size_t lhs = 0; lhs < sounding.size(); ++lhs)
            for (std::size_t rhs = lhs + 1; rhs < sounding.size(); ++rhs)
              if (isDissonant(static_cast<int>(sounding[lhs]) - static_cast<int>(sounding[rhs])))
                bad = true;
          if (bad)
            ++dissonant;
        }
        const double vdr =
            samples > 0 ? static_cast<double>(dissonant) / static_cast<double>(samples) : 0.0;
        EXPECT_LE(vdr, 0.12) << "seed=" << seed << " minor=" << minor << " bars=" << bars;
      }
    }
  }
}

// Each trio voice moves predominantly by step or small skip with no remote
// (> octave) leaps: the per-voice large-leap fraction stays small. This guards
// the across-bar voice-leading of the manual voices and the compact pedal
// voicing that removed the cycle-boundary register jumps.
TEST(FormLinearTrio, VoicesAreStepwiseWithNoRemoteLeaps) {
  for (std::uint32_t seed : kSeeds) {
    for (bool minor : kMinorFlags) {
      for (std::uint16_t bars : testLengths(FormType::TrioSonata)) {
        const ComposeResult r = build(FormType::TrioSonata, seed, minor, bars, nullptr);
        std::array<std::vector<NoteEvent>, 3> by_voice;
        for (const NoteEvent& note : r.notes) {
          ASSERT_LT(note.voice, 3);
          by_voice[note.voice].push_back(note);
        }
        int leaps = 0;
        int remote = 0;
        int intervals = 0;
        for (auto& voice_notes : by_voice) {
          std::sort(
              voice_notes.begin(), voice_notes.end(),
              [](const NoteEvent& x, const NoteEvent& y) { return x.start_tick < y.start_tick; });
          for (std::size_t idx = 1; idx < voice_notes.size(); ++idx) {
            const int interval = static_cast<int>(voice_notes[idx].pitch) -
                                 static_cast<int>(voice_notes[idx - 1].pitch);
            ++intervals;
            if (std::abs(interval) > 7)
              ++leaps;
            if (std::abs(interval) > 12)
              ++remote;
          }
        }
        const double leap_ratio =
            intervals > 0 ? static_cast<double>(leaps) / static_cast<double>(intervals) : 0.0;
        EXPECT_LE(leap_ratio, 0.08) << "seed=" << seed << " minor=" << minor << " bars=" << bars;
        EXPECT_EQ(remote, 0) << "seed=" << seed << " minor=" << minor << " bars=" << bars;
      }
    }
  }
}

// --- Trio vocabulary rotation -------------------------------------------------

// The manual voices rotate their intra-beat figure vocabulary per 4-bar cycle
// (arc / oscillation / figura corta), phase-shifted by one slot. Locked from
// the material via the DENSE line's per-cycle signature: the figura corta
// cycles carry mixed eighth+sixteenth bars, the uniform-sixteenth cycles split
// into the rising arc (3 distinct pitches inside a beat) and the neighbour
// oscillation (2 distinct pitches inside a beat) -- so the dense line must
// show at least two distinct signatures across the piece.
TEST(FormLinearTrio, DenseLineRotatesIntraBeatVocabulary) {
  for (std::uint32_t seed : kSeeds) {
    HarnessFixture fx;
    build(FormType::TrioSonata, seed, /*is_minor=*/false, 32, &fx);
    ASSERT_GE(fx.material.trio_voices.size(), 2u);
    const int cycles = realizedBars(fx) / 4;
    ASSERT_GE(cycles, 3);

    // Signature of one cycle's dense line, read from its first bar:
    //   'c' = figura corta (mixed durations), 'a' = sixteenth arc (3 distinct
    //   pitches in the first beat), 'o' = sixteenth oscillation (2 distinct).
    std::set<char> signatures;
    for (int cycle = 0; cycle < cycles; ++cycle) {
      // The dense sixteenth line alternates voices per cycle (V0 on even).
      const TrioVoiceLine& dense =
          fx.material.trio_voices[static_cast<std::size_t>(cycle % 2 == 0 ? 0 : 1)];
      const Tick bar_start = static_cast<Tick>(cycle) * 4 * kTicksPerBar;
      std::vector<const MaterialNote*> beat_notes;
      bool mixed_durations = false;
      Tick first_dur = 0;
      for (const auto& n : dense.notes) {
        if (n.start_tick < bar_start || n.start_tick >= bar_start + kTicksPerBar)
          continue;
        if (first_dur == 0)
          first_dur = n.duration;
        else if (n.duration != first_dur)
          mixed_durations = true;
        if (n.start_tick < bar_start + kTicksPerBeat)
          beat_notes.push_back(&n);
      }
      ASSERT_FALSE(beat_notes.empty()) << "seed " << seed << " cycle " << cycle;
      if (mixed_durations) {
        signatures.insert('c');
        continue;
      }
      std::set<std::uint8_t> distinct;
      for (const MaterialNote* n : beat_notes)
        distinct.insert(n->pitch);
      signatures.insert(distinct.size() >= 3 ? 'a' : 'o');
    }
    EXPECT_GE(signatures.size(), 2u)
        << "seed " << seed << ": the dense line must rotate its vocabulary";
  }
}

// The intra-beat cell rotation ((bar + beat + shape) % 5) walks consecutive
// residues across the four beats of a bar, so every sixteenth-tier bar
// carries four DISTINCT cells and beats 0 and 3 never trace the same one.
// A 3-cell modulus aliases with the bar grid -- (bar + 0 + shape) % 3 ==
// (bar + 3 + shape) % 3 -- so beats 0 and 3 sampled the same cell in every
// bar at any piece length, re-concentrating the interval-bigram surface the
// rotation exists to spread.
TEST(FormLinearTrio, UpperVoiceBeatCellsAvoidBarGridAliasing) {
  const ComposeResult r = build(FormType::TrioSonata, 1, /*is_minor=*/false, 64, nullptr);
  std::map<int, std::vector<NoteEvent>> bars;
  for (const NoteEvent& note : r.notes) {
    if (note.voice == 0)
      bars[static_cast<int>(note.start_tick / kTicksPerBar)].push_back(note);
  }
  // Classify each intra-beat interval by sign and step-vs-skip so the cell
  // shape is compared independent of the anchor's scale position.
  auto cellShape = [](const std::vector<NoteEvent>& notes, int beat) {
    std::string shape;
    for (int k = 0; k < 3; ++k) {
      const int delta = static_cast<int>(notes[static_cast<std::size_t>(beat * 4 + k + 1)].pitch) -
                        static_cast<int>(notes[static_cast<std::size_t>(beat * 4 + k)].pitch);
      if (delta == 0)
        shape += '0';
      else if (delta > 0)
        shape += (delta <= 2) ? 'u' : 'U';
      else
        shape += (delta >= -2) ? 'd' : 'D';
    }
    return shape;
  };
  int sixteenth_bars = 0;
  int differing = 0;
  for (auto& [bar, notes] : bars) {
    if (notes.size() != 16)
      continue;  // only the sixteenth tier carries the four-cell rotation.
    std::sort(notes.begin(), notes.end(),
              [](const NoteEvent& x, const NoteEvent& y) { return x.start_tick < y.start_tick; });
    ++sixteenth_bars;
    if (cellShape(notes, 0) != cellShape(notes, 3))
      ++differing;
  }
  ASSERT_GE(sixteenth_bars, 8);
  EXPECT_GE(differing * 10, sixteenth_bars * 6)
      << "beats 0 and 3 traced the same cell in " << (sixteenth_bars - differing) << "/"
      << sixteenth_bars << " sixteenth-tier bars";
}

// The sixteenth-tier rotation includes the leap-and-fill cell (an
// ascending-sixth leap from the beat anchor, then stepwise descent), so the
// manual voices write ascending sixths -- the corpus interval bins no step or
// third cell reaches. The cell's own leap always resolves by a contrary
// step, so 32-bar pieces carry several step-resolved sixths on average and
// every piece carries one (the bin's other occupants -- minor-sixth
// anchor-zigzag jumps between chord tones -- are broken-chord motion with no
// step-resolution contract, so the bin is not exclusively cell-made,
// especially in minor). The count depends on the drawn plan, so it is read
// over a seed range rather than per seed.
TEST(FormLinearTrio, ManualVoicesWriteStepResolvedAscendingSixths) {
  constexpr std::uint32_t kRangeSeeds = 24;
  for (bool minor : kMinorFlags) {
    int resolved_total = 0;
    for (std::uint32_t seed = 1; seed <= kRangeSeeds; ++seed) {
      const ComposeResult r = build(FormType::TrioSonata, seed, minor, 32, nullptr);
      std::array<std::vector<NoteEvent>, 3> by_voice;
      for (const NoteEvent& note : r.notes) {
        ASSERT_LT(note.voice, 3);
        by_voice[note.voice].push_back(note);
      }
      int ascending_sixths = 0;
      int step_resolved = 0;
      for (auto& voice_notes : by_voice) {
        std::sort(
            voice_notes.begin(), voice_notes.end(),
            [](const NoteEvent& x, const NoteEvent& y) { return x.start_tick < y.start_tick; });
        for (std::size_t idx = 1; idx + 1 < voice_notes.size(); ++idx) {
          const int leap = static_cast<int>(voice_notes[idx].pitch) -
                           static_cast<int>(voice_notes[idx - 1].pitch);
          if (leap != 8 && leap != 9)
            continue;
          ++ascending_sixths;
          const int resolution = static_cast<int>(voice_notes[idx + 1].pitch) -
                                 static_cast<int>(voice_notes[idx].pitch);
          if (resolution < 0 && resolution >= -2)
            ++step_resolved;
        }
      }
      EXPECT_GT(ascending_sixths, 0) << "seed=" << seed << " minor=" << minor;
      EXPECT_GT(step_resolved, 0) << "seed=" << seed << " minor=" << minor;
      resolved_total += step_resolved;
    }
    EXPECT_GE(resolved_total, 4 * static_cast<int>(kRangeSeeds))
        << "minor=" << minor << " resolved " << resolved_total << " over " << kRangeSeeds;
  }
}

}  // namespace
}  // namespace bach::composer
