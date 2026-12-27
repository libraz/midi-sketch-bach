// Figuration bar heads set off the chord by choice.
//
// The figuration opens every bar on a tone of the bar's chord. Where the tone the selector picks
// would strike a second, seventh or tritone with the struck lowest tone, in a sound no seventh
// chord holds, the line takes a clean scale tone and records FigurationAnchorOffChord. These cases
// hold when it does so, when it must not, and what the beats after such a head may do.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "composer/figuration_palette.h"
#include "composer/form_fugue.h"
#include "composer/harmonic_plan.h"
#include "composer/provenance.h"
#include "composer/texture_helpers.h"
#include "composer/validation.h"
#include "core/basic_types.h"
#include "core/interval.h"
#include "product_gate_test_util.h"

namespace bach::composer {
namespace {

constexpr std::uint32_t kSeedCount = 8;

constexpr std::array<FormType, 2> kFiguratedForms = {{
    FormType::Fugue,
    FormType::PreludeAndFugue,
}};

// Bar heads that notes carrying the bit sound at, over the two sweeps below: those the note opens,
// those it sounds through, and of the latter those it holds as a declared suspension. A note
// stamped for one head may sound at another, so they may exceed the choices made.
// Struck heads rose from 33, the worse way, at bar 19 of seven 24-bar P&F in minor, where a triad
// in first inversion is struck and a minor seventh was held. Over every request the heads fall from
// 1022 to 993, and those that strike no chord from 184 to 178.
constexpr std::size_t kOffChordHeadsStruck = 40;
constexpr std::size_t kOffChordHeadsJoined = 22;
constexpr std::size_t kOffChordHeadsSuspended = 1;

// Figuration bar heads that still strike a sound no seventh chord holds, over the same sweeps.
// RATCHET: may only be lowered; a rise means a choice or a relief wrote one.
constexpr std::size_t kHeadsOutsideEveryChord = 10;

bool carriesBit(const NoteProvenance& provenance, RuleBit bit) {
  return (provenance.satisfied_rules & (ruleBitMask(bit))).any();
}

/// The bass line's opening tone of bar 1 over held and struck upper voices.
struct StruckHead {
  detail::ChordSpec chord;
  detail::Mode mode = detail::Mode::Major;
  int line_prev = -1;
  int alto_prev =
      -1;  // the alto's tone before the bar line; negative where `alto` is held over it.
  int alto = -1;
  int soprano_prev = -1;
  int soprano = -1;
  const HarmonicPlan* plan = nullptr;
  int band_lo = 40;
  int offset = 3;
  int next_alto = -1;  // on the second beat, silent when negative.
  int next_soprano = -1;
};

FigurationSection writeStruckHead(const StruckHead& head) {
  ThemeToneRegistry registry;
  if (head.alto_prev >= 0) {
    registry.record(/*tick=*/1800, /*voice=*/1, head.alto_prev, /*duration=*/120);
    registry.record(/*tick=*/1920, /*voice=*/1, head.alto, /*duration=*/480);
  } else {
    registry.record(/*tick=*/1800, /*voice=*/1, head.alto, /*duration=*/600);
  }
  registry.record(/*tick=*/1800, /*voice=*/0, head.soprano_prev, /*duration=*/120);
  registry.record(/*tick=*/1920, /*voice=*/0, head.soprano, /*duration=*/480);
  if (head.next_alto >= 0)
    registry.record(/*tick=*/2400, /*voice=*/1, head.next_alto, /*duration=*/480);
  if (head.next_soprano >= 0)
    registry.record(/*tick=*/2400, /*voice=*/0, head.next_soprano, /*duration=*/480);
  FigurationSection section;
  int prev_anchor = head.line_prev;
  appendFigurationWaveBar(registry, section, /*bar=*/1, /*voice=*/2, head.chord, head.mode,
                          /*notes_per_beat=*/1, head.offset, prev_anchor, head.band_lo,
                          /*band_hi=*/57, /*num_voices=*/3, /*cadential_close=*/false, head.plan);
  return section;
}

/// D major with its seventh in the soprano and G held: D strikes C in D-G-C, which no seventh
/// chord holds, and E is the one clean scale tone.
StruckHead dominantUnderHeldFourth() {
  StruckHead head;
  head.chord = detail::ChordSpec{2, false, true};
  head.line_prev = 47;
  head.alto = 67;
  head.soprano_prev = 74;
  head.soprano = 72;
  return head;
}

/// E minor with its seventh in the soprano and A held: E strikes D in E-A-D, and F is the one
/// clean scale tone.
StruckHead minorUnderHeldFourth() {
  StruckHead head;
  head.chord = detail::ChordSpec{4, true, true};
  head.line_prev = 48;
  head.alto = 69;
  head.soprano_prev = 76;
  head.soprano = 74;
  return head;
}

TEST(FigurationOffChordAnchor, TakesTheCleanScaleToneWhereTheChordToneStrikesNoChord) {
  const FigurationSection section = writeStruckHead(dominantUnderHeldFourth());
  ASSERT_FALSE(section.notes.empty());
  EXPECT_EQ(section.notes.front().pitch % 12, 4);
  EXPECT_EQ(section.off_chord_anchor_ticks, std::vector<Tick>{1920});
  EXPECT_TRUE(section.relaxed_anchor_ticks.empty()) << "a choice, not the exhausted escape";
}

TEST(FigurationOffChordAnchor, KeepsTheChordToneUnderAHeldDissonance) {
  // The same sound with the seventh already held is prepared, not struck.
  StruckHead head = dominantUnderHeldFourth();
  head.soprano_prev = head.soprano;
  const FigurationSection section = writeStruckHead(head);
  ASSERT_FALSE(section.notes.empty());
  EXPECT_EQ(section.notes.front().pitch % 12, 2);
  EXPECT_TRUE(section.off_chord_anchor_ticks.empty());
}

TEST(FigurationOffChordAnchor, KeepsTheChordToneWhereTheCleanToneIsEnteredByATritone) {
  StruckHead head = dominantUnderHeldFourth();
  head.line_prev = 46;
  const FigurationSection section = writeStruckHead(head);
  ASSERT_FALSE(section.notes.empty());
  EXPECT_EQ(section.notes.front().pitch % 12, 2);
  EXPECT_TRUE(section.off_chord_anchor_ticks.empty());
}

TEST(FigurationOffChordAnchor, ReadsTheEntryAsTheLocalKeySpellsIt) {
  const FigurationSection as_written = writeStruckHead(minorUnderHeldFourth());
  ASSERT_FALSE(as_written.notes.empty());
  EXPECT_EQ(as_written.notes.front().pitch, 53);

  // In G major the same F is respelled as F sharp, a tritone from the C before it.
  HarmonicPlan plan;
  plan.modulations.push_back({/*tick=*/1920, /*from_tonic_pc=*/0, /*to_tonic_pc=*/7,
                              /*from_is_minor=*/false, /*to_is_minor=*/false,
                              ModulationType::Phrase});
  StruckHead head = minorUnderHeldFourth();
  head.plan = &plan;
  const FigurationSection in_dominant = writeStruckHead(head);
  ASSERT_FALSE(in_dominant.notes.empty());
  EXPECT_EQ(in_dominant.notes.front().pitch % 12, 4);
  EXPECT_TRUE(in_dominant.off_chord_anchor_ticks.empty());
}

TEST(FigurationOffChordAnchor, ReadsTheToneBeforeTheHeadAsItWillSound) {
  // In G major the F before the bar line, dissonant under E, is respelled as F sharp, and the head
  // may take the B a fifth below it. A strikes no chord under B and G.
  HarmonicPlan plan;
  plan.modulations.push_back({/*tick=*/0, /*from_tonic_pc=*/0, /*to_tonic_pc=*/7,
                              /*from_is_minor=*/false, /*to_is_minor=*/false,
                              ModulationType::Phrase});
  StruckHead head;
  head.chord = detail::ChordSpec{9, true, true};
  head.line_prev = 41;
  head.alto_prev = 60;
  head.alto = 59;
  head.soprano_prev = 76;
  head.soprano = 79;
  head.plan = &plan;
  head.band_lo = 35;
  const FigurationSection sharpened = writeStruckHead(head);
  ASSERT_FALSE(sharpened.notes.empty());
  EXPECT_EQ(sharpened.notes.front().pitch, 35);

  // Under C and F it is consonant and F sharp is not, so the F stays, a tritone from B.
  head.soprano_prev = 77;
  const FigurationSection natural = writeStruckHead(head);
  ASSERT_FALSE(natural.notes.empty());
  EXPECT_EQ(natural.notes.front().pitch % 12, 9);
  EXPECT_TRUE(natural.off_chord_anchor_ticks.empty());
}

TEST(FigurationOffChordAnchor, KeepsTheChordToneWhereTheCleanToneCrossesAnotherVoice) {
  HarmonicPlan plan;
  plan.is_minor = true;
  StruckHead head = dominantUnderHeldFourth();
  head.chord = detail::ChordSpec{2, true, true};
  head.mode = detail::Mode::Minor;
  head.plan = &plan;
  const FigurationSection clear = writeStruckHead(head);
  ASSERT_FALSE(clear.notes.empty());
  EXPECT_EQ(clear.notes.front().pitch % 12, 3);

  // An E natural just before the bar line, against the E flat the line would take.
  head.soprano_prev = 76;
  const FigurationSection crossed = writeStruckHead(head);
  ASSERT_FALSE(crossed.notes.empty());
  EXPECT_EQ(crossed.notes.front().pitch % 12, 2);
  EXPECT_TRUE(crossed.off_chord_anchor_ticks.empty());
}

TEST(FigurationOffChordAnchor, LeavesTheMovedHeadWithoutATritoneWhereACleanToneAllows) {
  // A strikes G in A-D-G, so the head takes B. Under the next F and D the nearest clean tone is a
  // tritone away, the D above is a hidden octave, and the D a sixth below is clean.
  StruckHead head;
  head.chord = detail::ChordSpec{9, true, true};
  head.line_prev = 48;
  head.alto = 62;
  head.soprano_prev = 69;
  head.soprano = 67;
  head.next_alto = 65;
  head.next_soprano = 74;
  head.band_lo = 38;
  head.offset = 4;
  const FigurationSection wide = writeStruckHead(head);
  ASSERT_GE(wide.notes.size(), 2u);
  ASSERT_EQ(wide.notes[0].pitch, 47);
  EXPECT_EQ(wide.notes[1].start_tick, Tick{2400});
  EXPECT_EQ(wide.notes[1].pitch, 38);

  // With that D below the band only a fourth under the soprano is left, and the tritone stands.
  head.band_lo = 40;
  head.offset = 3;
  const FigurationSection narrow = writeStruckHead(head);
  ASSERT_GE(narrow.notes.size(), 2u);
  ASSERT_EQ(narrow.notes[0].pitch, 47);
  EXPECT_EQ(narrow.notes[1].pitch, 41);
}

/// The note as composed, ornaments folded back into the tone they decorate.
NoteEvent composedNote(const ComposeResult& result, std::size_t index) {
  NoteEvent note = result.notes[index];
  const NoteProvenance& provenance = result.provenance[index];
  if (provenance.has_authored_note) {
    note.start_tick = provenance.authored_start_tick;
    note.duration = provenance.authored_duration;
    note.pitch = provenance.authored_pitch;
  }
  return note;
}

/// One voice's tone at a bar head with the other voices' motion into it, as composed.
struct HeadReading {
  int pitch = -1;
  int previous = -1;
  std::array<ConcurrentMotion, 2> others;

  bool outsideEverySeventhChord() const {
    return strikesOutsideChord(pitch, previous, others.data(), others.data() + others.size());
  }

  /// Whether the tone is struck as the bass with a tone a fourth over it struck with it.
  bool strikesUnderAFourth() const {
    const auto lower = [&](const ConcurrentMotion& motion) {
      return motion.curr >= 0 && motion.curr < pitch;
    };
    return pitch != previous && std::none_of(others.begin(), others.end(), lower) &&
           std::any_of(others.begin(), others.end(), [&](const ConcurrentMotion& motion) {
             return motion.curr >= 0 && motion.curr != motion.prev &&
                    (motion.curr - pitch) % 12 == interval::kPerfect4th;
           });
  }
};

HeadReading readHead(const ComposeResult& result, VoiceId voice, Tick head) {
  const auto sounding = [&](VoiceId line, Tick tick) {
    for (std::size_t index = 0; index < result.notes.size(); ++index) {
      const NoteEvent note = composedNote(result, index);
      if (note.voice == line && note.start_tick <= tick && tick < note.start_tick + note.duration)
        return static_cast<int>(note.pitch);
    }
    return -1;
  };
  HeadReading reading;
  reading.pitch = sounding(voice, head);
  reading.previous = sounding(voice, head - 1);
  std::size_t slot = 0;
  for (VoiceId other = 0; other < 3; ++other) {
    if (other != voice)
      reading.others[slot++] = {other, sounding(other, head - 1), sounding(other, head)};
  }
  return reading;
}

TEST(FigurationOffChordAnchor, AreConsonantAsComposedWithEveryVoiceStruckWithThem) {
  // Read as composed: the ornaments strike dissonances of their own.
  test::ShippedSurface slice;
  slice.forms.assign(kFiguratedForms.begin(), kFiguratedForms.end());
  slice.lengths = test::LengthAxis::Natural;
  slice.seed_count = kSeedCount;
  // At every length: a severe piece whose middle voice is re-voiced under a suspension chain, and a
  // playful one that holds a suspension over such a head.
  test::ShippedSurface suspended;
  suspended.forms = {FormType::PreludeAndFugue};
  suspended.characters = {SubjectCharacter::Severe, SubjectCharacter::Playful};
  suspended.modes = {false};
  suspended.first_seed = 12;
  suspended.seed_count = 1;
  std::size_t struck_heads = 0;
  std::size_t joined_heads = 0;
  std::size_t suspended_heads = 0;
  std::size_t outside_heads = 0;
  const auto read_cell = [&](const test::ShippedCell& cell, const test::ProductGateResult& gate) {
    SCOPED_TRACE(test::cellName(cell));
    const ComposeResult& result = gate.composed;
    ASSERT_EQ(result.notes.size(), result.provenance.size());
    std::set<std::pair<VoiceId, Tick>> read;
    for (std::size_t index = 0; index < result.notes.size(); ++index) {
      const NoteProvenance& provenance = result.provenance[index];
      const NoteEvent tone = composedNote(result, index);
      if (provenance.voice_intent != VoiceIntent::FigurationCarrier ||
          !read.emplace(tone.voice, tone.start_tick).second)
        continue;  // one composed tone may be ornamented into several.
      if (tone.start_tick > 0 && tone.start_tick % kTicksPerBar == 0 &&
          readHead(result, tone.voice, tone.start_tick).outsideEverySeventhChord())
        ++outside_heads;
      if (!carriesBit(provenance, RuleBit::FigurationAnchorOffChord))
        continue;
      const Tick first_head = (tone.start_tick + kTicksPerBar - 1) / kTicksPerBar * kTicksPerBar;
      EXPECT_LT(first_head, tone.start_tick + tone.duration)
          << "an off-chord anchor sounds at no bar head";
      for (Tick head = first_head; head < tone.start_tick + tone.duration; head += kTicksPerBar) {
        const bool joined = head != tone.start_tick;
        ++(joined ? joined_heads : struck_heads);
        bool consonant = true;
        for (std::size_t other = 0; other < result.notes.size(); ++other) {
          const NoteEvent against = composedNote(result, other);
          if (against.voice != tone.voice && against.start_tick == head)
            consonant = consonant && isConsonantPair(tone.pitch, against.pitch);
        }
        EXPECT_FALSE(readHead(result, tone.voice, head).strikesUnderAFourth())
            << "off-chord anchor " << static_cast<int>(tone.pitch) << " of voice "
            << static_cast<int>(tone.voice) << " strikes a fourth as the bass at tick " << head;
        if (consonant)
          continue;
        // Only a tone held over as a declared suspension may meet a struck dissonance.
        EXPECT_TRUE(joined && carriesBit(provenance, RuleBit::SuspensionPrepared))
            << "off-chord anchor " << static_cast<int>(tone.pitch) << " of voice "
            << static_cast<int>(tone.voice) << " is dissonant at tick " << head;
        ++suspended_heads;
      }
    }
  };
  test::sweepShippedCells(slice, read_cell);
  test::sweepShippedCells(suspended, read_cell);
  std::printf(
      "[figuration] off-chord bar heads composed: %zu struck, %zu joined, %zu of them "
      "suspended; %zu heads strike no chord\n",
      struck_heads, joined_heads, suspended_heads, outside_heads);
  EXPECT_EQ(struck_heads, kOffChordHeadsStruck);
  EXPECT_EQ(joined_heads, kOffChordHeadsJoined);
  EXPECT_EQ(suspended_heads, kOffChordHeadsSuspended);
  EXPECT_LE(outside_heads, kHeadsOutsideEveryChord);
}

/// Melodic tritones of the bass between touching composed tones, octaves reduced.
struct BassTritones {
  std::size_t all = 0;
  std::size_t into_moved_heads = 0;  ///< Those whose second tone is a head set off its chord.
};

BassTritones countBassTritones(const ComposeResult& result) {
  struct BassTone {
    Tick start;
    Tick end;
    int pitch;
    bool moved_head;
  };
  std::vector<BassTone> line;
  for (std::size_t index = 0; index < result.notes.size(); ++index) {
    const NoteEvent note = composedNote(result, index);
    if (note.voice == 2)
      line.push_back({note.start_tick, note.start_tick + note.duration, note.pitch,
                      note.start_tick % kTicksPerBar == 0 &&
                          carriesBit(result.provenance[index], RuleBit::FigurationAnchorOffChord)});
  }
  std::stable_sort(line.begin(), line.end(), [](const BassTone& left, const BassTone& right) {
    return left.start < right.start;
  });
  // One composed tone may be ornamented into several.
  line.erase(std::unique(line.begin(), line.end(),
                         [](const BassTone& left, const BassTone& right) {
                           return left.start == right.start;
                         }),
             line.end());
  BassTritones counted;
  for (std::size_t index = 1; index < line.size(); ++index) {
    const BassTone& from = line[index - 1];
    const BassTone& to = line[index];
    if (from.end != to.start || std::abs(to.pitch - from.pitch) % 12 != interval::kTritone)
      continue;
    ++counted.all;
    counted.into_moved_heads += to.moved_head ? 1 : 0;
  }
  return counted;
}

// Read on the composed notes: the validator does not report a tritone inside the region of a
// secondary dominant.
TEST(FigurationOffChordAnchor, EntersNoMovedHeadByATritoneInTheBass) {
  struct PinnedForm {
    FormType form;
    std::size_t major;
    std::size_t minor;
  };
  // The bass's melodic tritones at the natural length, seeds 1 to 8. Fugue major rose from 39 by F
  // B D in bar 14, P&F minor from 13 by D A flat B flat in bar 20. Few subjects fall here: over
  // every request the first falls from 738 to 659 and the second from 679 to 669.
  constexpr PinnedForm kPinned[] = {{FormType::Fugue, 42, 41},
                                    {FormType::PreludeAndFugue, 14, 15},
                                    {FormType::ToccataAndFugue, 3, 2},
                                    {FormType::FantasiaAndFugue, 6, 10}};
  for (const PinnedForm& pinned : kPinned) {
    test::ShippedSurface slice;
    slice.forms = {pinned.form};
    slice.lengths = test::LengthAxis::Natural;
    slice.seed_count = kSeedCount;
    std::array<std::size_t, 2> tritones{};
    test::sweepShippedCells(
        slice, [&](const test::ShippedCell& cell, const test::ProductGateResult& gate) {
          const BassTritones counted = countBassTritones(gate.composed);
          EXPECT_EQ(counted.into_moved_heads, 0u) << test::cellName(cell);
          tritones[cell.request.is_minor ? 1 : 0] += counted.all;
        });
    SCOPED_TRACE(formTypeToString(pinned.form));
    EXPECT_EQ(tritones[0], pinned.major);
    EXPECT_EQ(tritones[1], pinned.minor);
  }
}

// --- The relief passes keep to the same rule ---------------------------------

/// A shipped fugue and the bar head one relief pass re-aims in it.
struct RelievedHead {
  SubjectCharacter character;
  bool minor;
  std::uint16_t bars;
  std::uint32_t seed;
  VoiceId voice;
  Tick tick;
  FormType form = FormType::Fugue;
};

/// Composes the piece, reads its head and reports what the reliefs refused in it.
HeadReading readRelievedHead(const RelievedHead& head, WaveVetoStats* stats) {
  ComposeRequest req;
  req.form = head.form;
  req.character = head.character;
  req.is_minor = head.minor;
  req.target_bars = head.bars;
  req.seed = head.seed;
  req.tonic = test::shippedTonic(head.seed);
  waveVetoStats().reset();
  const test::ProductGateResult gate = test::runProductGate(req);
  *stats = waveVetoStats();
  EXPECT_TRUE(gate.ships());
  return readHead(gate.composed, head.voice, head.tick);
}

// The nearest tone relieving the contrary perfect here strikes a sound no seventh chord holds, so
// the relief takes the next one.
TEST(FigurationOffChordAnchor, ParallelReliefKeepsABarHeadInsideASeventhChord) {
  const RelievedHead heads[] = {{SubjectCharacter::Playful, true, 44, 12, 2, 57600},
                                {SubjectCharacter::Playful, true, 44, 13, 2, 57600},
                                {SubjectCharacter::Restless, true, 44, 14, 2, 24960}};
  for (const RelievedHead& head : heads) {
    SCOPED_TRACE(std::string(subjectCharacterToString(head.character)) + " seed " +
                 std::to_string(head.seed));
    WaveVetoStats stats;
    const HeadReading reading = readRelievedHead(head, &stats);
    ASSERT_GT(stats.parallel_relief_refused, 0) << "the piece no longer reaches the refusal";
    ASSERT_GE(reading.pitch, 0);
    EXPECT_FALSE(reading.outsideEverySeventhChord());
  }
}

// The nearest tone relieving this seam is a D over C and E, which no seventh chord holds, and the
// relief refuses it. The bass is then left with no clean tone and goes back to its chord's D, over
// which the relief takes that same tone; had it taken the D over C, the bass would hold a G.
TEST(FigurationOffChordAnchor, SeamReliefKeepsABarHeadInsideASeventhChord) {
  WaveVetoStats stats;
  const HeadReading reading =
      readRelievedHead({SubjectCharacter::Restless, false, 44, 3, 0, 57600}, &stats);
  EXPECT_EQ(reading.pitch % 12, 2);
  EXPECT_EQ(reading.others[1].curr % 12, 2);
  EXPECT_FALSE(reading.outsideEverySeventhChord());
  EXPECT_EQ(stats.seam_relief_refused, 0) << "the counters hold a round that was taken back";
}

// The bass left the chord for the C that A and E make consonant, and the seam relief then takes the
// soprano from A to F. The bass is chosen again: the A that is consonant with both.
TEST(FigurationOffChordAnchor, BassIsChosenAgainWhereASeamReliefPutAFourthOverIt) {
  const RelievedHead heads[] = {{SubjectCharacter::Restless, false, 44, 1, 2, 40320},
                                {SubjectCharacter::Severe, false, 44, 4, 2, 40320}};
  for (const RelievedHead& head : heads) {
    SCOPED_TRACE(std::string(subjectCharacterToString(head.character)) + " seed " +
                 std::to_string(head.seed));
    WaveVetoStats stats;
    const HeadReading reading = readRelievedHead(head, &stats);
    ASSERT_EQ(reading.others[0].curr % 12, 5) << "the relief no longer takes the soprano to F";
    ASSERT_EQ(reading.others[1].curr % 12, 4);
    EXPECT_EQ(reading.pitch % 12, 9);
  }
}

// Where the A would answer the middle voice in perfect fifths no clean tone is left, a struck
// seventh included, and the bar goes back to its chord: D, under the middle voice's passing E. The
// wave counters then hold that bar as built on its chord and not the build it replaces.
TEST(FigurationOffChordAnchor, BarWithNoCleanHeadGoesBackToItsChord) {
  struct ReturnedBar {
    RelievedHead head;
    long total;
    long step_harsh_adjusted;
    long window_expanded;
  };
  const ReturnedBar bars[] = {
      {{SubjectCharacter::Restless, false, 44, 3, 2, 57600}, 57, 27, 19},
      {{SubjectCharacter::Restless, false, 72, 3, 2, 103680, FormType::PreludeAndFugue},
       135,
       66,
       50},
      {{SubjectCharacter::Severe, false, 128, 7, 2, 186240, FormType::PreludeAndFugue},
       264,
       144,
       81},
      {{SubjectCharacter::Severe, false, 96, 5, 2, 138240, FormType::PreludeAndFugue},
       211,
       110,
       59},
      {{SubjectCharacter::Severe, false, 96, 6, 2, 138240, FormType::PreludeAndFugue},
       170,
       94,
       44}};
  for (const ReturnedBar& bar : bars) {
    SCOPED_TRACE(std::string(subjectCharacterToString(bar.head.character)) + " seed " +
                 std::to_string(bar.head.seed));
    WaveVetoStats stats;
    const HeadReading reading = readRelievedHead(bar.head, &stats);
    ASSERT_EQ(reading.others[1].curr % 12, 4);
    EXPECT_EQ(reading.pitch % 12, 2);
    EXPECT_FALSE(reading.strikesUnderAFourth());
    EXPECT_EQ(stats.total(), bar.total);
    EXPECT_EQ(stats.step_harsh_adjusted, bar.step_harsh_adjusted);
    EXPECT_EQ(stats.window_expanded, bar.window_expanded);
  }
}

/// Quarters and halves of one bass bar.
std::vector<MaterialNote> bassBar(int bar, const std::vector<std::pair<int, int>>& tones) {
  std::vector<MaterialNote> notes;
  Tick tick = static_cast<Tick>(bar) * kTicksPerBar;
  for (const auto& [pitch, beats] : tones) {
    MaterialNote note;
    note.start_tick = tick;
    note.duration = static_cast<Tick>(beats) * kTicksPerBeat;
    note.pitch = static_cast<std::uint8_t>(pitch);
    notes.push_back(note);
    tick += note.duration;
  }
  return notes;
}

// Two bars in a row open on a C under F and E, with no clean tone for either head, so both go back
// to the chord at once. The first ends on the C the second no longer opens with: joined to that C,
// it would sound on under the second bar's D. The wave counters change build with the bars.
TEST(FigurationOffChordAnchor, NeighbouringBarsGoBackToTheChordWithoutOverlap) {
  const std::vector<MaterialNote> upbeat = bassBar(0, {{45, 3}, {43, 1}});
  const std::vector<MaterialNote> off_chord[] = {bassBar(1, {{48, 1}, {50, 1}, {45, 1}, {43, 1}}),
                                                 bassBar(2, {{48, 1}, {50, 1}, {45, 1}, {50, 1}})};
  const std::vector<MaterialNote> on_chord[] = {bassBar(1, {{38, 2}, {45, 1}, {48, 1}}),
                                                bassBar(2, {{38, 2}, {45, 1}, {50, 1}})};
  HarnessFixture fixture;
  fixture.voice_plan.num_voices = 3;
  SpanId next_id = 0;
  FugueAssembly assembly{&fixture, &next_id, {}};
  FigurationSection section;
  section.voice = 2;
  section.end_tick = 3 * kTicksPerBar;
  section.notes = upbeat;
  for (int bar = 0; bar < 3; ++bar) {
    ChordEvent chord;
    chord.start_tick = static_cast<Tick>(bar) * kTicksPerBar;
    chord.root_pc = 2;
    chord.quality = ChordQuality::Minor;
    fixture.harmony.chords.push_back(chord);
    // F held above; D, then E on the next bar head going on to F.
    assembly.theme_tones.record(chord.start_tick, 0, 77, kTicksPerBar);
    assembly.theme_tones.record(chord.start_tick, 1, bar == 0 ? 65 : 64, kTicksPerBeat);
    assembly.theme_tones.record(chord.start_tick + kTicksPerBeat, 1, 65, 2 * kTicksPerBeat);
    assembly.theme_tones.record(chord.start_tick + 3 * kTicksPerBeat, 1, 62, kTicksPerBeat);
  }
  for (int index = 0; index < 2; ++index) {
    section.notes.insert(section.notes.end(), off_chord[index].begin(), off_chord[index].end());
    section.off_chord_anchor_ticks.push_back(off_chord[index].front().start_tick);
    FigurationSection bar;
    bar.voice = 2;
    bar.start_tick = on_chord[index].front().start_tick;
    bar.end_tick = bar.start_tick + kTicksPerBar;
    bar.notes = on_chord[index];
    WaveVetoStats off_chord_stats;
    off_chord_stats.window_expanded = 3;
    WaveVetoStats on_chord_stats;
    on_chord_stats.window_expanded = 1;
    on_chord_stats.step_harsh_adjusted = 2;
    assembly.on_chord_bars.push_back({bar, off_chord_stats, on_chord_stats});
  }
  for (const MaterialNote& note : section.notes)
    assembly.theme_tones.record(note.start_tick, 2, note.pitch, note.duration);
  fixture.material.figuration_sections.push_back(section);

  // Ten windows outside these two bars, and the build of each that goes.
  waveVetoStats().reset();
  waveVetoStats().window_expanded = 10 + 2 * 3;

  settleFugueSection(assembly, /*first_bar=*/0);

  EXPECT_EQ(waveVetoStats().window_expanded, 10 + 2 * 1);
  EXPECT_EQ(waveVetoStats().step_harsh_adjusted, 2 * 2);

  std::vector<MaterialNote> expected = upbeat;
  for (const std::vector<MaterialNote>& bar : on_chord)
    expected.insert(expected.end(), bar.begin(), bar.end());
  const FigurationSection& settled = fixture.material.figuration_sections.front();
  EXPECT_TRUE(settled.off_chord_anchor_ticks.empty());
  ASSERT_EQ(settled.notes.size(), expected.size());
  for (std::size_t index = 0; index < expected.size(); ++index) {
    SCOPED_TRACE("note " + std::to_string(index));
    EXPECT_EQ(settled.notes[index].start_tick, expected[index].start_tick);
    EXPECT_EQ(settled.notes[index].duration, expected[index].duration);
    EXPECT_EQ(settled.notes[index].pitch, expected[index].pitch);
  }
}

// A dissonance one seventh chord holds is no ground for refusal: the seam is relieved onto the F
// that strikes the seventh of F-C-E.
TEST(FigurationOffChordAnchor, SeamReliefStillTakesABarHeadInsideASeventhChord) {
  WaveVetoStats stats;
  const HeadReading reading =
      readRelievedHead({SubjectCharacter::Severe, false, 128, 6, 2, 240000}, &stats);
  EXPECT_EQ(stats.seam_relief_refused, 0);
  EXPECT_EQ(reading.pitch % 12, 5);
  EXPECT_TRUE(std::any_of(
      reading.others.begin(), reading.others.end(), [&](const ConcurrentMotion& motion) {
        return motion.prev != motion.curr && !isConsonantPair(reading.pitch, motion.curr);
      }));
  EXPECT_FALSE(reading.outsideEverySeventhChord());
}

}  // namespace
}  // namespace bach::composer
