#include "composer/delayed_resolution.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

#include "composer/harmonic_plan.h"
#include "composer/material.h"
#include "composer/span.h"
#include "composer/texture_helpers.h"
#include "composer/voice_intent.h"
#include "composer/voice_plan.h"
#include "core/basic_types.h"

namespace bach::composer {
namespace {

constexpr Tick kBeat = static_cast<Tick>(kTicksPerBeat);
constexpr Tick kBar = static_cast<Tick>(kTicksPerBar);

MaterialNote makeNote(Tick start, Tick duration, std::uint8_t pitch) {
  MaterialNote note;
  note.start_tick = start;
  note.duration = duration;
  note.pitch = pitch;
  return note;
}

// Two bars, F major then C major: the top line steps F-E over the bar line while the middle
// voice and the bass move with the harmony. Held a quarter, the F is a 4-3 over the C.
struct Texture {
  std::vector<MaterialNote> top = {makeNote(2 * kBeat, 2 * kBeat, 65),
                                   makeNote(kBar, 2 * kBeat, 64)};
  std::vector<MaterialNote> middle = {makeNote(0, kBar, 57), makeNote(kBar, kBar, 55)};
  std::vector<MaterialNote> bass = {makeNote(0, kBar, 41), makeNote(kBar, kBar, 36)};
  HarmonicPlan plan;
  VoicePlan voices;

  Texture() {
    ChordEvent chord;
    chord.root_pc = 5;
    plan.chords.push_back(chord);
    chord.start_tick = kBar;
    chord.root_pc = 0;
    plan.chords.push_back(chord);
    Span span;
    span.start_tick = 0;
    span.end_tick = 2 * kBar;
    span.voice = 0;
    span.intent = VoiceIntent::PassacagliaVariation;
    voices.spans.push_back(span);
  }

  bool admit(DelayedResolutionSite* site, Tick delay = 0) {
    const std::vector<TextureVoice> texture = {{0, {&top}}, {1, {&middle}}, {2, {&bass}}};
    return admitDelayedResolution(voices, plan, texture, 0, kBar, site, delay);
  }
  bool admits() {
    DelayedResolutionSite site;
    return admit(&site);
  }
  // The F-E line held as the inner voice, under `above`.
  bool admitsUnder(std::vector<MaterialNote> above) {
    const std::vector<TextureVoice> texture = {{0, {&above}}, {1, {&top}}, {2, {&bass}}};
    voices.spans[0].voice = 1;
    DelayedResolutionSite site;
    return admitDelayedResolution(voices, plan, texture, 1, kBar, &site);
  }
};

TEST(DelayedResolutionTest, OverlapIsSharedTimeAndNotAChainedTone) {
  SuspensionPattern earlier;
  earlier.preparation_tick = kBeat;
  earlier.suspension_tick = 2 * kBeat;
  earlier.resolution_tick = 3 * kBeat;
  SuspensionPattern later = earlier;
  later.preparation_tick = 2 * kBeat;
  later.resolution_tick = 4 * kBeat;
  EXPECT_TRUE(overlapsDeclaredSuspension({earlier}, later));
  later.preparation_tick = 3 * kBeat;
  later.resolution_tick = 5 * kBeat;
  EXPECT_FALSE(overlapsDeclaredSuspension({earlier}, later)) << "prepared by the resolution";
  EXPECT_FALSE(overlapsDeclaredSuspension({}, later));
}

TEST(DelayedResolutionTest, AdmitsAStepHeldAQuarterAndRewritesOnlyItsTwoNotes) {
  Texture texture;
  DelayedResolutionSite site;
  ASSERT_TRUE(texture.admit(&site));
  EXPECT_EQ(texture.top[0].duration, 2 * kBeat) << "admission leaves the material unchanged";
  EXPECT_EQ(texture.top[1].start_tick, kBar);
  EXPECT_EQ(site.pattern.type, SuspensionType::Sus4_3);
  EXPECT_EQ(site.pattern.preparation_tick, 2 * kBeat);
  EXPECT_EQ(site.pattern.suspension_tick, kBar);
  EXPECT_EQ(site.pattern.resolution_tick, kBar + kBeat);
  EXPECT_EQ(site.pattern.suspension_pitch, 65);
  EXPECT_EQ(site.pattern.resolution_pitch, 64);

  holdOverStrongBeat(site);
  EXPECT_EQ(texture.top[0].duration, 3 * kBeat);
  EXPECT_EQ(texture.top[1].start_tick, kBar + kBeat);
  EXPECT_EQ(texture.top[1].duration, kBeat);
}

TEST(DelayedResolutionTest, HoldsAnEighthWhereAQuarterDoesNotFitAndNeverLess) {
  Texture texture;
  texture.top[1].duration = kBeat;
  DelayedResolutionSite site;
  ASSERT_TRUE(texture.admit(&site));
  EXPECT_EQ(site.pattern.resolution_tick, kBar + kBeat / 2);
  texture.top[1].duration = kBeat / 2;
  EXPECT_FALSE(texture.admits());
}

TEST(DelayedResolutionTest, ReadsOnlyTheDelayACallerNames) {
  Texture texture;
  DelayedResolutionSite site;
  ASSERT_TRUE(texture.admit(&site, kBeat / 4));
  EXPECT_EQ(site.pattern.resolution_tick, kBar + kBeat / 4);
  EXPECT_FALSE(texture.admit(&site, 2 * kBeat)) << "the resolution does not outlast it";
}

TEST(DelayedResolutionTest, RefusesALineThatDoesNotStepDown) {
  Texture texture;
  texture.top[1].pitch = 60;
  EXPECT_FALSE(texture.admits());
}

TEST(DelayedResolutionTest, RefusesAFigureTheSpansDoNotHold) {
  Texture texture;
  texture.voices.spans[0].end_tick = kBar;
  EXPECT_FALSE(texture.admits()) << "the figure crosses a span seam";
  texture.voices.spans[0].end_tick = 2 * kBar;
  Span carrier;
  carrier.start_tick = kBar;
  carrier.end_tick = 2 * kBar;
  carrier.voice = 1;
  carrier.intent = VoiceIntent::SuspensionCarrier;
  texture.voices.spans.push_back(carrier);
  EXPECT_FALSE(texture.admits()) << "an installed suspension sounds in the figure";
}

TEST(DelayedResolutionTest, RefusesABeatOnWhichNoOtherVoiceMoves) {
  // The F is the seventh of a G chord whose bass stays: a prepared 7-6.
  Texture texture;
  texture.plan.chords[0].root_pc = 7;
  texture.plan.chords[0].quality = ChordQuality::Dominant7;
  texture.bass = {makeNote(0, 2 * kBar, 43)};
  texture.middle = {makeNote(0, kBar, 59), makeNote(kBar, kBar, 60)};
  EXPECT_TRUE(texture.admits());
  texture.middle[1].pitch = 59;
  EXPECT_FALSE(texture.admits()) << "a tone struck again is not a move";
}

TEST(DelayedResolutionTest, RefusesADoubledHeldPitchClass) {
  Texture texture;
  texture.middle = {makeNote(0, kBar, 57), makeNote(kBar, kBeat, 57),
                    makeNote(kBar + kBeat, 3 * kBeat, 55)};
  EXPECT_TRUE(texture.admits());
  texture.middle[1].pitch = 53;
  EXPECT_FALSE(texture.admits()) << "doubled on the beat";
  texture.middle = {makeNote(0, kBar, 57), makeNote(kBar, kBeat / 2, 55),
                    makeNote(kBar + kBeat / 2, kBeat / 2, 53),
                    makeNote(kBar + kBeat, 3 * kBeat, 55)};
  EXPECT_FALSE(texture.admits()) << "doubled later in the hold";
  texture.middle[2].pitch = 52;
  EXPECT_TRUE(texture.admits());
}

TEST(DelayedResolutionTest, RefusesALeadingToneHeldWhileAnotherVoiceDoublesIt) {
  // G major then A minor over C: the B is a 7-6 over the C.
  Texture texture;
  texture.plan.chords[0].root_pc = 7;
  texture.plan.chords[1].root_pc = 9;
  texture.plan.chords[1].quality = ChordQuality::Minor;
  texture.top[0].pitch = 71;
  texture.top[1].pitch = 69;
  texture.bass = {makeNote(0, kBar, 43), makeNote(kBar, kBar, 48)};
  texture.middle = {makeNote(0, kBar, 62), makeNote(kBar, kBar, 60)};
  EXPECT_TRUE(texture.admits());
  texture.middle = {makeNote(0, kBar, 62), makeNote(kBar, kBeat / 2, 60),
                    makeNote(kBar + kBeat / 2, kBeat / 2, 59),
                    makeNote(kBar + kBeat, 3 * kBeat, 60)};
  EXPECT_FALSE(texture.admits());
}

TEST(DelayedResolutionTest, RefusesALeadingToneResolutionThatAnotherVoiceSoundsAsItArrives) {
  // C major then G major: the C is a 4-3 over the G and resolves to the leading tone.
  Texture texture;
  texture.plan.chords[0].root_pc = 0;
  texture.plan.chords[1].root_pc = 7;
  texture.top[0].pitch = 72;
  texture.top[1].pitch = 71;
  texture.bass = {makeNote(0, kBar, 36), makeNote(kBar, kBar, 43)};
  texture.middle = {makeNote(0, kBar, 64), makeNote(kBar, 2 * kBeat, 62),
                    makeNote(kBar + 2 * kBeat, 2 * kBeat, 59)};
  EXPECT_TRUE(texture.admits()) << "the other voice reaches the B after the figure ends";
  texture.middle[1].duration = kBeat + kBeat / 2;
  texture.middle[2].start_tick = kBar + kBeat + kBeat / 2;
  EXPECT_TRUE(texture.admits()) << "the other voice reaches the B while the resolution lasts";
  texture.middle = {makeNote(0, kBar, 64), makeNote(kBar, kBeat, 59),
                    makeNote(kBar + kBeat, 3 * kBeat, 62)};
  EXPECT_TRUE(texture.admits()) << "the other voice leaves the B as the resolution arrives";
  texture.middle = {makeNote(0, kBar, 64), makeNote(kBar, kBar, 59)};
  EXPECT_FALSE(texture.admits()) << "the resolution arrives on a B that sounds";
}

TEST(DelayedResolutionTest, RefusesAStepThatWouldBeATrueParallelWithoutTheHold) {
  // F-E over B flat-A is a pair of fifths the late E only covers.
  Texture texture;
  texture.middle = {makeNote(0, kBar, 58), makeNote(kBar, kBar, 57)};
  EXPECT_FALSE(texture.admits());
  texture.middle[0].pitch = 60;
  EXPECT_TRUE(texture.admits());
}

TEST(DelayedResolutionTest, RefusesACrossRelationDuringTheHold) {
  Texture texture;
  texture.middle = {makeNote(0, kBar, 57), makeNote(kBar, kBeat / 2, 57),
                    makeNote(kBar + kBeat / 2, kBeat / 2, 54),
                    makeNote(kBar + kBeat, 3 * kBeat, 55)};
  EXPECT_FALSE(texture.admits());
  texture.middle[2].pitch = 55;
  EXPECT_TRUE(texture.admits());
}

TEST(DelayedResolutionTest, RefusesAHeldToneThatCrossesAnotherVoice) {
  // The upper neighbour dips under the held F for its first eighth.
  Texture texture;
  std::vector<MaterialNote> above = {makeNote(0, kBar, 69), makeNote(kBar, kBeat / 2, 67),
                                     makeNote(kBar + kBeat / 2, kBar - kBeat / 2, 67)};
  EXPECT_TRUE(texture.admitsUnder(above));
  above[1].pitch = 64;
  EXPECT_FALSE(texture.admitsUnder(above));
}

TEST(DelayedResolutionTest, RefusesAResolutionDissonantWithAnyVoice) {
  Texture texture;
  texture.middle[1].pitch = 57;
  EXPECT_TRUE(texture.admits());
  texture.middle[1].pitch = 50;
  EXPECT_FALSE(texture.admits());
}

TEST(DelayedResolutionTest, RefusesALateArrivalThatAddsAHiddenPerfect) {
  // The upper voice leaps E-B as the late E arrives: a hidden fifth the undelayed line, already
  // resting on E, does not form.
  Texture texture;
  std::vector<MaterialNote> above = {makeNote(0, kBar, 69), makeNote(kBar, kBeat, 76),
                                     makeNote(kBar + kBeat, 3 * kBeat, 71)};
  EXPECT_FALSE(texture.admitsUnder(above));
  above[2].pitch = 72;
  EXPECT_TRUE(texture.admitsUnder(above));
}

TEST(DelayedResolutionTest, RefusesAFaultMovedToAnOnsetThatWasClean) {
  // Undelayed, A-E over F-E is a hidden octave on the bar line. The hold clears it, but the upper
  // voice's next leap, E-B, would then meet the late E in a hidden fifth.
  Texture texture;
  std::vector<MaterialNote> above = {makeNote(0, kBar, 81), makeNote(kBar, kBeat, 76),
                                     makeNote(kBar + kBeat, 3 * kBeat, 71)};
  EXPECT_FALSE(texture.admitsUnder(above));
  above[2].pitch = 72;
  EXPECT_TRUE(texture.admitsUnder(above));
}

TEST(DelayedResolutionTest, AdmitsALateStepIntoAPerfectIntervalUnderNoLeap) {
  // A perfect interval reached in similar motion is a fault only where the upper voice leaps, and
  // the held line, on top here, resolves by step.
  Texture texture;
  texture.middle = {makeNote(0, kBar, 57), makeNote(kBar, kBeat, 59),
                    makeNote(kBar + kBeat, 3 * kBeat, 57)};
  EXPECT_TRUE(texture.admits());
}

// The reading takes the figure as it would sound, so a tone struck again on the beat before it
// steps down, which offers no step onto the beat, reads like the delayed resolution.
TEST(DelayedResolutionTest, ReadsAStruckAgainToneWithoutASearchedSite) {
  Texture texture;
  texture.top = {makeNote(3 * kBeat, kBeat, 65), makeNote(kBar, kBeat, 65),
                 makeNote(kBar + kBeat, kBeat, 64)};
  EXPECT_FALSE(texture.admits());
  HeldToneFigure figure;
  figure.preparation_tick = 3 * kBeat;
  figure.suspension_tick = kBar;
  figure.resolution_tick = kBar + kBeat;
  figure.end_tick = kBar + 2 * kBeat;
  figure.held_pitch = 65;
  figure.resolution_pitch = 64;
  const auto read = [&](SuspensionType* type) {
    const std::vector<TextureVoice> voices = {
        {0, {&texture.top}}, {1, {&texture.middle}}, {2, {&texture.bass}}};
    return readHeldTone(texture.plan, voices, 0, figure, type);
  };
  SuspensionType type = SuspensionType::Sus9_8;
  EXPECT_EQ(read(&type), HeldToneReading::kSuspension);
  EXPECT_EQ(type, SuspensionType::Sus4_3);

  type = SuspensionType::Sus9_8;
  figure.resolution_pitch = 60;
  EXPECT_EQ(read(&type), HeldToneReading::kIllegal) << "a dissonance left by leap";
  EXPECT_EQ(type, SuspensionType::Sus9_8) << "written only for a suspension";

  // Over D and A the same F is a tone of the chord, whatever follows it.
  texture.bass[1].pitch = 38;
  texture.middle[1].pitch = 57;
  EXPECT_EQ(read(nullptr), HeldToneReading::kConsonant);
  // The middle voice alone makes it a dissonance again, and no suspension over the D.
  texture.middle[1].pitch = 55;
  EXPECT_EQ(read(nullptr), HeldToneReading::kIllegal);
}

// An F prepared on beat 4 is held over C major and resolves to E on beat 2; `line` is what
// the interrupted voice had written from beat 3 on.
struct Interrupted {
  std::vector<MaterialNote> line;
  std::vector<MaterialNote> middle = {makeNote(0, 3 * kBar, 55)};
  std::vector<MaterialNote> bass = {makeNote(0, 3 * kBar, 36)};
  HarmonicPlan plan;
  SuspensionPattern pattern;
  bool sung_through = false;

  Interrupted() {
    plan.chords.push_back(ChordEvent{});
    pattern.preparation_tick = kBar - kBeat;
    pattern.suspension_tick = kBar;
    pattern.resolution_tick = kBar + kBeat;
    pattern.preparation_pitch = pattern.suspension_pitch = 65;
    pattern.resolution_pitch = 64;
  }
  bool planned(RestOffer rest = RestOffer::kClean) {
    return planResumption(plan, {{0, {&line}}, {1, {&middle}}, {2, {&bass}}}, 0, rest, &pattern,
                          sung_through);
  }
  // The tick the line goes on at without a rest, or 0.
  Tick goesOnAt() {
    return planned() && pattern.release_tick == pattern.resume_tick ? pattern.resume_tick : 0;
  }
};

constexpr Tick kThirdBeat = kBar + 2 * kBeat;
constexpr Tick kFourthBeat = kBar + 3 * kBeat;

TEST(PlanResumptionTest, StepsOnAtOnceWhereTheLineLiesAStepAway) {
  Interrupted site;
  site.line = {makeNote(kThirdBeat, kBeat, 62), makeNote(kFourthBeat, kBeat, 60)};
  EXPECT_EQ(site.goesOnAt(), kThirdBeat);
}

// Under a dominant from the third beat on, a leading tone goes to the tonic above it.
TEST(LeadingTonesRiseTest, ReadsEachToneUnderADominantAndTheToneAfterIt) {
  HarmonicPlan plan;
  ChordEvent tonic;
  ChordEvent dominant;
  dominant.start_tick = kThirdBeat;
  dominant.root_pc = 7;
  plan.chords = {tonic, dominant};
  std::vector<MaterialNote> notes = {makeNote(kThirdBeat, kBeat, 71),
                                     makeNote(kFourthBeat, kBeat, 72)};
  const TextureVoice line{0, {&notes}};
  EXPECT_TRUE(leadingTonesRise(plan, line, kThirdBeat, kFourthBeat));
  notes[1].pitch = 67;
  EXPECT_FALSE(leadingTonesRise(plan, line, kThirdBeat, kFourthBeat));
  // A rest after it answers nothing either.
  notes[1] = makeNote(kFourthBeat + kBeat / 2, kBeat, 72);
  EXPECT_FALSE(leadingTonesRise(plan, line, kThirdBeat, kFourthBeat));
  // Over the tonic chord, and past the end of the reading, it is free.
  notes[1] = makeNote(kFourthBeat, kBeat, 67);
  plan.chords.pop_back();
  EXPECT_TRUE(leadingTonesRise(plan, line, kThirdBeat, kFourthBeat));
  dominant.start_tick = kFourthBeat;
  plan.chords.push_back(dominant);
  notes[1].pitch = 71;
  EXPECT_TRUE(leadingTonesRise(plan, line, kThirdBeat, kFourthBeat));
}

// Read as one line, a way on starts on no off-beat tone dissonant over the bass.
TEST(PlanResumptionTest, SungThroughRefusesADissonanceStruckOffTheBeat) {
  Interrupted site;
  site.line = {makeNote(kThirdBeat + kBeat / 2, kBeat / 2, 65), makeNote(kFourthBeat, kBeat, 60)};
  EXPECT_EQ(site.goesOnAt(), kThirdBeat + kBeat / 2);
  site.sung_through = true;
  EXPECT_EQ(site.goesOnAt(), kFourthBeat);
  // Over A the same F is a sixth.
  site.bass[0].pitch = 33;
  EXPECT_EQ(site.goesOnAt(), kThirdBeat + kBeat / 2);
}

// Nor does it take a tritone between two of the line's own tones further on.
TEST(PlanResumptionTest, SungThroughRefusesAForbiddenIntervalBeforeTheLastOnset) {
  Interrupted site;
  site.line = {makeNote(kThirdBeat, kBeat, 62), makeNote(kFourthBeat, kBeat, 56)};
  EXPECT_EQ(site.goesOnAt(), kThirdBeat);
  site.sung_through = true;
  EXPECT_EQ(site.goesOnAt(), kFourthBeat);
  site.line[1].pitch = 57;
  EXPECT_EQ(site.goesOnAt(), kThirdBeat);
}

// A resolution that is the leading tone over its dominant goes on to the tonic only; held into
// the line's last tone, it is left to the caller.
TEST(PlanResumptionTest, SungThroughTakesALeadingToneToTheTonic) {
  Interrupted site;
  site.plan.chords[0].root_pc = 7;
  site.bass[0].pitch = 43;
  site.pattern.preparation_pitch = site.pattern.suspension_pitch = 72;
  site.pattern.resolution_pitch = 71;
  site.line = {makeNote(kThirdBeat, kBeat, 69), makeNote(kFourthBeat, kBeat, 72)};
  EXPECT_EQ(site.goesOnAt(), kThirdBeat);
  site.sung_through = true;
  EXPECT_EQ(site.goesOnAt(), kFourthBeat);
  site.line = {makeNote(kFourthBeat, kBeat, 74)};
  EXPECT_EQ(site.goesOnAt(), kFourthBeat);
  site.line.push_back(makeNote(kFourthBeat + kBeat, kBeat, 72));
  EXPECT_EQ(site.goesOnAt(), 0u);
}

TEST(PlanResumptionTest, TiesIntoTheBeatToReachTheToneAStepAway) {
  // The third beat opens on G; its second sixteenth is the F above the held E.
  Interrupted site;
  constexpr Tick kSixteenth = kBeat / 4;
  site.line = {makeNote(kThirdBeat, kSixteenth, 67), makeNote(kThirdBeat + kSixteenth, kBeat, 65),
               makeNote(kFourthBeat + kSixteenth, kSixteenth, 60)};
  EXPECT_EQ(site.goesOnAt(), kThirdBeat + kSixteenth);
}

TEST(PlanResumptionTest, HoldsToTheNextToneWhereNoneLiesAStepAway) {
  for (const std::uint8_t pitch : {std::uint8_t{67}, std::uint8_t{64}}) {
    Interrupted site;
    site.line = {makeNote(kThirdBeat, kBeat, pitch), makeNote(kFourthBeat, kBeat, 60)};
    EXPECT_EQ(site.goesOnAt(), kFourthBeat) << static_cast<int>(pitch);
  }
}

TEST(PlanResumptionTest, HoldsRatherThanStepIntoAParallel) {
  // Under E-D the middle voice moves A-G: a pair of fifths. The held E covers it.
  Interrupted site;
  site.line = {makeNote(kThirdBeat, kBeat, 62), makeNote(kFourthBeat, kBeat, 65)};
  site.middle = {makeNote(0, kThirdBeat, 57), makeNote(kThirdBeat, 2 * kBeat, 55)};
  EXPECT_EQ(site.goesOnAt(), kFourthBeat);
}

TEST(PlanResumptionTest, HoldsPastTheFourthBeatToTheLinesNextOnset) {
  Interrupted site;
  site.line = {makeNote(kThirdBeat - kBeat / 2, 2 * kBeat, 62),
               makeNote(kFourthBeat + kBeat / 2, kBeat / 2, 60)};
  EXPECT_EQ(site.goesOnAt(), kFourthBeat + kBeat / 2);
}

TEST(PlanResumptionTest, LeapsOnWhereTheHeldResolutionWouldTurnDissonant) {
  Interrupted site;
  site.line = {makeNote(kThirdBeat, kBeat, 67), makeNote(kFourthBeat, kBeat, 65)};
  site.bass = {makeNote(0, kThirdBeat, 36), makeNote(kThirdBeat, 2 * kBeat, 41)};
  EXPECT_EQ(site.goesOnAt(), kThirdBeat);
}

// The bass moves to F on the third beat, so the E cannot be held there, and the line has
// nothing to go on with before the fourth.
struct InterruptedOverMovingBass : Interrupted {
  InterruptedOverMovingBass() {
    line = {makeNote(kFourthBeat, kBeat, 65)};
    bass = {makeNote(0, kThirdBeat, 36), makeNote(kThirdBeat, 2 * kBeat, 41)};
  }
};

TEST(PlanResumptionTest, RestsABeatWhereNoTonePermitsGoingOn) {
  InterruptedOverMovingBass site;
  site.line = {makeNote(kFourthBeat, kBeat, 62)};
  EXPECT_FALSE(site.planned(RestOffer::kNone));
  ASSERT_TRUE(site.planned());
  EXPECT_EQ(site.pattern.release_tick, kThirdBeat);
  EXPECT_EQ(site.pattern.resume_tick, kFourthBeat);
}

TEST(PlanResumptionTest, ReentersAfterARestOnAToneHeldOverTheBeat) {
  InterruptedOverMovingBass site;
  site.line = {makeNote(kThirdBeat + kBeat / 2, kBeat, 62),
               makeNote(kFourthBeat + kBeat / 2, kBeat / 2, 60)};
  EXPECT_FALSE(site.planned(RestOffer::kNone));
  ASSERT_TRUE(site.planned());
  EXPECT_EQ(site.pattern.release_tick, kThirdBeat);
  EXPECT_EQ(site.pattern.resume_tick, kFourthBeat);
}

TEST(PlanResumptionTest, ReentersByABattutaOnlyWhereOffered) {
  // Across the rest the line falls E-C while the middle voice rises G-C, onto an octave.
  InterruptedOverMovingBass site;
  site.line = {makeNote(kFourthBeat, kBeat, 60)};
  site.middle = {makeNote(0, kFourthBeat, 43), makeNote(kFourthBeat, kBeat, 48)};
  EXPECT_FALSE(site.planned());
  ASSERT_TRUE(site.planned(RestOffer::kBattuta));
  EXPECT_EQ(site.pattern.resume_tick, kFourthBeat);
}

TEST(PlanResumptionTest, ReentersByAHiddenPerfectOnlyWhereOffered) {
  // Across the rest the line falls E-C and the middle voice A-C, both onto an octave.
  InterruptedOverMovingBass site;
  site.line = {makeNote(kFourthBeat, kBeat, 60)};
  site.middle = {makeNote(0, kFourthBeat, 57), makeNote(kFourthBeat, kBeat, 48)};
  EXPECT_FALSE(site.planned(RestOffer::kBattuta));
  ASSERT_TRUE(site.planned(RestOffer::kHidden));
  EXPECT_EQ(site.pattern.resume_tick, kFourthBeat);
}

TEST(ArrivesCleanlyTest, ReadsEveryPairFromTheEntryToTheResolution) {
  Interrupted site;
  site.line = {makeNote(0, kBar - kBeat, 60)};
  const auto arrives = [&]() {
    return arrivesCleanly({{0, {&site.line}}, {1, {&site.middle}}, {2, {&site.bass}}}, 0,
                          site.pattern);
  };
  EXPECT_TRUE(arrives());
  // The line enters its F from C while the middle voice rises to an F as well.
  site.middle = {makeNote(0, kBar - kBeat, 51), makeNote(kBar - kBeat, 2 * kBar, 53)};
  EXPECT_FALSE(arrives());
  // The two other voices rise a fifth together under the held tone.
  site.middle = {makeNote(0, kBar, 55), makeNote(kBar, 2 * kBar, 57)};
  site.bass = {makeNote(0, kBar, 36), makeNote(kBar, 2 * kBar, 38)};
  EXPECT_FALSE(arrives());
  // The same step after the resolution is past the figure.
  site.middle = {makeNote(0, kThirdBeat, 55), makeNote(kThirdBeat, kBar, 57)};
  site.bass = {makeNote(0, kThirdBeat, 36), makeNote(kThirdBeat, kBar, 38)};
  EXPECT_TRUE(arrives());
}

TEST(PlanResumptionTest, RefusesAPerfectIntervalHeardAcrossTheRest) {
  // The E sounded an octave above the middle voice; both reach F after the rest.
  InterruptedOverMovingBass site;
  site.middle = {makeNote(0, kThirdBeat, 52), makeNote(kFourthBeat, kBeat, 53)};
  EXPECT_FALSE(site.planned(RestOffer::kBattuta));
  EXPECT_EQ(site.pattern.resume_tick, 0u) << "written only on success";
}

TEST(PlanResumptionTest, PassesOverAToneTheLineStopsAfter) {
  Interrupted site;
  site.line = {makeNote(kThirdBeat, kBeat / 2, 62), makeNote(kFourthBeat, kBeat, 60)};
  EXPECT_EQ(site.goesOnAt(), kFourthBeat);
}

TEST(PlanResumptionTest, PassesOverAToneThatCrossesAnotherVoice) {
  Interrupted site;
  site.line = {makeNote(kThirdBeat, kBeat, 62), makeNote(kFourthBeat, kBeat, 65)};
  site.middle = {makeNote(0, 3 * kBar, 64)};
  EXPECT_EQ(site.goesOnAt(), kFourthBeat);
}

// B resolved over G major in C minor, held on under a moving middle voice.
struct HeldLeadingTone : Interrupted {
  HeldLeadingTone() {
    plan.is_minor = true;
    plan.chords[0].root_pc = 7;
    pattern.preparation_pitch = pattern.suspension_pitch = 72;
    pattern.resolution_pitch = 71;
    line = {makeNote(kFourthBeat, kBeat, 72)};
    bass = {makeNote(0, 3 * kBar, 43)};
  }
  bool holdsUnder(std::uint8_t second, std::uint8_t last = 57) {
    middle = {makeNote(0, kThirdBeat, 62), makeNote(kThirdBeat, kBeat / 2, 62),
              makeNote(kThirdBeat + kBeat / 2, kBeat, second),
              makeNote(kFourthBeat + kBeat / 2, kBeat, last)};
    return planned(RestOffer::kNone);
  }
};

TEST(PlanResumptionTest, RefusesALeadingToneHeldAgainstTheMinorThird) {
  EXPECT_TRUE(HeldLeadingTone{}.holdsUnder(62));
  EXPECT_FALSE(HeldLeadingTone{}.holdsUnder(63));
}

TEST(PlanResumptionTest, RefusesAHoldThatTurnsDissonantOffTheBeat) {
  EXPECT_FALSE(HeldLeadingTone{}.holdsUnder(65));
}

TEST(PlanResumptionTest, RefusesADoubledLeadingToneOnlyWhereTheOtherVoiceRaisesIt) {
  EXPECT_FALSE(HeldLeadingTone{}.holdsUnder(59, 60));
  EXPECT_TRUE(HeldLeadingTone{}.holdsUnder(59, 57));
}

TEST(PlanResumptionTest, ReadsAResolutionToneStruckAgainAsAHold) {
  for (const std::uint8_t last : {std::uint8_t{60}, std::uint8_t{57}}) {
    HeldLeadingTone site;
    site.line = {makeNote(kThirdBeat, kBeat, 71), makeNote(kFourthBeat, kBeat, 72)};
    EXPECT_EQ(site.holdsUnder(59, last), last == 57);
  }
}

TEST(PlanResumptionTest, RefusesALineThatNeverGoesOn) {
  Interrupted site;
  EXPECT_FALSE(site.planned(RestOffer::kBattuta));
}

TEST(PlanResumptionTest, TheInstalledSpanEndsWhereTheLineResumes) {
  InterruptedOverMovingBass site;
  site.line = {makeNote(kFourthBeat, kBeat, 62)};
  ASSERT_TRUE(site.planned());
  Material material;
  VoicePlan voices;
  Span span;
  span.end_tick = 2 * kBar;
  span.intent = VoiceIntent::TrioVoiceCarrier;
  voices.spans.push_back(span);
  ASSERT_TRUE(installSuspensionCarrier(material, voices, site.pattern));
  ASSERT_EQ(voices.spans.size(), 3u);
  EXPECT_EQ(voices.spans[1].intent, VoiceIntent::SuspensionCarrier);
  EXPECT_EQ(voices.spans[1].end_tick, kFourthBeat);
  EXPECT_EQ(voices.spans[2].start_tick, kFourthBeat);
  EXPECT_EQ(voices.spans[2].end_tick, 2 * kBar);
  site.pattern.resume_tick = 0;
  EXPECT_FALSE(installSuspensionCarrier(material, voices, site.pattern)) << "no way on planned";
}

}  // namespace
}  // namespace bach::composer
