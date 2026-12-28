#include "composer/leading_tone_arrival.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <utility>
#include <vector>

#include "composer/material.h"
#include "core/basic_types.h"

namespace bach::composer {
namespace {

constexpr Tick kQuarter = static_cast<Tick>(kTicksPerBeat);
constexpr Tick kEighth = kQuarter / 2;
constexpr Tick kBar = 3 * kQuarter;
constexpr int kRest = -1;

using Quarters = std::array<int, 3>;

struct Tone {
  int pitch;
  Tick duration = kQuarter;
};

/// The tones one after another from the first tick on.
std::vector<MaterialNote> line(std::initializer_list<Tone> tones) {
  std::vector<MaterialNote> notes;
  Tick tick = 0;
  for (const Tone& tone : tones) {
    if (tone.pitch != kRest) {
      MaterialNote note;
      note.start_tick = tick;
      note.duration = tone.duration;
      note.pitch = static_cast<std::uint8_t>(tone.pitch);
      notes.push_back(note);
    }
    tick += tone.duration;
  }
  return notes;
}

/// Three bars over a ground that goes from the dominant to the tonic and stays; the bar to be
/// written is the second.
UpperBarLines linesOf(std::vector<MaterialNote> top, std::vector<MaterialNote> middle) {
  return {std::move(top), std::move(middle), line({{43, kBar}, {36, kBar}, {36, kBar}})};
}

TonicArrivalLimits limitsOf(detail::Mode mode, int ceiling = 84) {
  TonicArrivalLimits limits;
  limits.mode = mode;
  limits.floor = 48;
  limits.ceiling = ceiling;
  return limits;
}

UpperBarLines risingScene() {
  return linesOf(line({{74}, {76}, {71}, {76}, {72}, {76}, {72, kEighth}, {71, kEighth}, {74}}),
                 line({{53}, {52}, {50}, {60}, {55}, {52}, {55}}));
}

UpperBarLines highScene() {
  return linesOf(line({{74}, {79}, {83}, {76}, {72}, {76}, {69}}),
                 line({{53}, {52}, {50}, {48}, {52}, {55}, {52}}));
}

TEST(LeadingToneArrivalTest, TheMinorBarPassesThroughItsFourth) {
  const UpperBarLines lines = linesOf(line({{83}, {83}, {83}, {75}, {77}, {75}, {75}}),
                                      line({{55}, {59}, {62}, {60}, {60}, {63}, {51}}));
  const std::optional<TonicArrival> arrival =
      chooseTonicArrival(lines, kBar, limitsOf(detail::Mode::Minor));
  ASSERT_TRUE(arrival.has_value());
  EXPECT_EQ(arrival->top, (Quarters{84, 79, 77}));
  EXPECT_EQ(arrival->middle, (Quarters{63, 62, 60}));
}

TEST(LeadingToneArrivalTest, AMiddleThatHasTheThirdKeepsItsBar) {
  const UpperBarLines lines =
      linesOf(line({{71}, {74}, {71}, {75}, {72}, {75}, {75, kEighth}, {77}, {80}}),
              line({{55}, {59}, {55}, {51}, {55}, {51}, {48}}));
  const std::optional<TonicArrival> arrival =
      chooseTonicArrival(lines, kBar, limitsOf(detail::Mode::Minor));
  ASSERT_TRUE(arrival.has_value());
  EXPECT_EQ(arrival->top, (Quarters{72, 75, 72}));
  EXPECT_EQ(arrival->middle, (Quarters{51, 55, 51}));
}

/// A middle that waits on the fifth and falls to the third, under a top on repeated thirds.
UpperBarLines waitingScene(int middle_opening, int middle_after) {
  return linesOf(line({{74}, {71}, {71}, {64}, {64}, {64}, {65}}),
                 line({{57}, {55, 2 * kQuarter}, {middle_opening}, {55}, {52}, {middle_after}}));
}

// C4 between E3 and G3 would be nearer, as two leaps of a fourth or more in a row.
TEST(LeadingToneArrivalTest, TheMiddleDoesNotLeapTwiceInARow) {
  const std::optional<TonicArrival> arrival =
      chooseTonicArrival(waitingScene(57, 60), kBar, limitsOf(detail::Mode::Major));
  ASSERT_TRUE(arrival.has_value());
  EXPECT_EQ(arrival->top, (Quarters{72, 76, 67}));
  EXPECT_EQ(arrival->middle, (Quarters{52, 55, 64}));
}

// The third on the bar line would cost E3 G3 E3, a return the bar did not have.
TEST(LeadingToneArrivalTest, TheMiddleGetsNoNewReturnInsideTheBar) {
  const std::optional<TonicArrival> arrival =
      chooseTonicArrival(waitingScene(60, 48), kBar, limitsOf(detail::Mode::Major));
  ASSERT_TRUE(arrival.has_value());
  EXPECT_EQ(arrival->top, (Quarters{72, 76, 67}));
  EXPECT_EQ(arrival->middle, (Quarters{55, 52, 50}));
}

// The best bar here would keep the middle's A3 over the ground's C.
TEST(LeadingToneArrivalTest, NothingIsWrittenWhereTheMiddleWouldOpenOutsideTheChord) {
  const TonicArrivalLimits limits = limitsOf(detail::Mode::Major);
  EXPECT_FALSE(chooseTonicArrival(waitingScene(57, 48), kBar, limits).has_value());
  EXPECT_TRUE(chooseTonicArrival(waitingScene(60, 48), kBar, limits).has_value());
}

// Its own bar, E flat G E flat, would go on G E flat G across the bar line before it.
TEST(LeadingToneArrivalTest, OfTwoReturnsInsideTheBarTheOneWithFewerAroundItIsTaken) {
  const UpperBarLines lines =
      linesOf(line({{71}, {74}, {71}, {75}, {72}, {75}, {75}}),
              line({{55}, {59}, {55}, {51}, {55}, {51}, {48, kEighth}, {50, kEighth}}));
  const std::optional<TonicArrival> arrival =
      chooseTonicArrival(lines, kBar, limitsOf(detail::Mode::Minor));
  ASSERT_TRUE(arrival.has_value());
  EXPECT_EQ(arrival->top, (Quarters{72, 75, 72}));
  EXPECT_EQ(arrival->middle, (Quarters{51, 48, 51}));
}

// The same bar, where the top has gone down and up before: it may again, and the middle walks.
TEST(LeadingToneArrivalTest, AReturnTheBarAlreadyHadIsGivenUpWhereTheTopHasAnotherWay) {
  const UpperBarLines lines = {line({{83}, {79}, {83}, {71}, {74}, {71}, {75}, {72}, {75}, {75}}),
                               line({{55, kBar}, {55}, {59}, {55}, {51}, {55}, {51}}),
                               line({{43, kBar}, {43, kBar}, {36, kBar}, {36, kBar}})};
  const std::optional<TonicArrival> arrival =
      chooseTonicArrival(lines, 2 * kBar, limitsOf(detail::Mode::Minor));
  ASSERT_TRUE(arrival.has_value());
  EXPECT_EQ(arrival->top, (Quarters{72, 67, 72}));
  EXPECT_EQ(arrival->middle, (Quarters{51, 50, 48}));
}

// C5 on the last quarter would move less; E5 is what the line had there.
TEST(LeadingToneArrivalTest, TheTopKeepsAToneOfItsOwnBeforeItMovesLess) {
  UpperBarLines lines = linesOf(line({{74}, {79}, {83}, {76}, {72}, {76}, {67}}),
                                line({{53}, {52}, {50}, {48}, {52}, {55}, {64}}));
  lines.ground = line({{43, kBar}, {36, kBar}, {48, kBar}});
  const std::optional<TonicArrival> arrival =
      chooseTonicArrival(lines, kBar, limitsOf(detail::Mode::Major));
  ASSERT_TRUE(arrival.has_value());
  EXPECT_EQ(arrival->top, (Quarters{84, 79, 76}));
  EXPECT_EQ(arrival->middle, (Quarters{52, 53, 55}));
}

// G4 up to C5 would rise into an octave with a ground that leaps up to C3 there.
TEST(LeadingToneArrivalTest, TheTopDoesNotRiseIntoAnOctaveWithTheGround) {
  UpperBarLines lines = linesOf(line({{74}, {79}, {83}, {76}, {72}, {76}, {72}}),
                                line({{53}, {52}, {50}, {48}, {52}, {55}, {64}}));
  const std::optional<TonicArrival> resting =
      chooseTonicArrival(lines, kBar, limitsOf(detail::Mode::Major));
  ASSERT_TRUE(resting.has_value());
  EXPECT_EQ(resting->top, (Quarters{84, 79, 67}));

  lines.ground = line({{43, kBar}, {36, kBar}, {48, kBar}});
  const std::optional<TonicArrival> leaping =
      chooseTonicArrival(lines, kBar, limitsOf(detail::Mode::Major));
  ASSERT_TRUE(leaping.has_value());
  EXPECT_EQ(leaping->top, (Quarters{84, 76, 74}));
}

TEST(LeadingToneArrivalTest, ATonicOverTheCeilingIsNotWritten) {
  const std::optional<TonicArrival> at_ceiling =
      chooseTonicArrival(highScene(), kBar, limitsOf(detail::Mode::Major, 84));
  ASSERT_TRUE(at_ceiling.has_value());
  EXPECT_EQ(at_ceiling->top, (Quarters{84, 79, 76}));
  EXPECT_EQ(at_ceiling->middle, (Quarters{52, 50, 48}));
  EXPECT_FALSE(
      chooseTonicArrival(highScene(), kBar, limitsOf(detail::Mode::Major, 83)).has_value());
}

// The middle's B3 has to rise beside the top's, or to leave by a leap that both make alike.
TEST(LeadingToneArrivalTest, NothingIsWrittenWhereEveryOfferReachesAPerfectIntervalFaultily) {
  const UpperBarLines lines = linesOf(line({{83}, {83}, {83}, {75}, {77}, {75}, {75}}),
                                      line({{59}, {62}, {59}, {60}, {60}, {63}, {51}}));
  EXPECT_FALSE(chooseTonicArrival(lines, kBar, limitsOf(detail::Mode::Minor)).has_value());
}

TEST(LeadingToneArrivalTest, OnlyABarOfThreeQuartersInBothVoicesIsWritten) {
  const TonicArrivalLimits limits = limitsOf(detail::Mode::Major);
  UpperBarLines eighths = risingScene();
  eighths.middle = line({{53}, {52}, {50}, {52}, {55, kEighth}, {57, kEighth}, {55}, {55}});
  EXPECT_FALSE(chooseTonicArrival(eighths, kBar, limits).has_value());

  UpperBarLines silent = risingScene();
  silent.middle = line({{53}, {52}, {50}, {kRest, kBar}, {55}});
  EXPECT_FALSE(chooseTonicArrival(silent, kBar, limits).has_value());

  UpperBarLines dotted = risingScene();
  dotted.top = line({{74}, {76}, {71}, {76, kQuarter + kEighth}, {72, kEighth}, {76}, {72}, {74}});
  EXPECT_FALSE(chooseTonicArrival(dotted, kBar, limits).has_value());
}

}  // namespace
}  // namespace bach::composer
