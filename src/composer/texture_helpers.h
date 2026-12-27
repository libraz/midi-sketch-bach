#ifndef BACH_COMPOSER_TEXTURE_HELPERS_H
#define BACH_COMPOSER_TEXTURE_HELPERS_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "composer/figuration.h"
#include "composer/material.h"
#include "composer/rule_helpers.h"
#include "composer/voice_plan.h"
#include "core/basic_types.h"
#include "core/pitch_utils.h"

namespace bach::composer {

struct LeadingToneExits;

/// @brief Whether a line leaps a tritone, a seventh, or past an octave between two pitches.
bool isAwkwardLeap(int from, int onto);

/// @brief Return the octave displacement that fits a transposed subject in a voice band.
///
/// `base_semis` is applied before fitting (for example, -5 for a real answer).
/// The result is an additional multiple of twelve.  Fitting the actual,
/// transposed range is essential: fitting the untransposed subject and then
/// applying a real answer can drop its lowest notes into the bass band's range.
/// The ceiling-first rule preserves the strict V0 >= V1 >= V2 register order.
int octaveOffsetForBand(const std::array<std::uint8_t, 16>& subject, int base_semis, int voice,
                        const std::array<int, 3>& band_lo, const std::array<int, 3>& band_hi);

/// @brief octaveOffsetForBand for a statement that may stand a little over its band.
///
/// A line no octave fits takes the octave that leaves the band by less, the lower one on a tie. The
/// higher one is refused to the top voice and wherever it would pass the floor of the voice above.
/// For a statement that leads its window; a stretto follower set this high shares tones with the
/// leader over it, so it keeps the ceiling-first octave.
int nearestOctaveOffsetForBand(const std::array<std::uint8_t, 16>& line, int voice,
                               const std::array<int, 3>& band_lo,
                               const std::array<int, 3>& band_hi);

/// @brief Decide whether a subject that exposes tonic/dominant motion needs a tonal answer.
bool shouldUseTonalAnswer(const std::array<std::uint8_t, 16>& subject, std::uint8_t tonic_pc);

/// @brief Repeat the mode's four-bar harmony catalogue for a form section.
std::vector<detail::ChordSpec> buildRepeatingChordPlan(int total_bars, detail::Mode mode,
                                                       int harmony_index);

/// @brief Spell every bar acting as a dominant with its seventh.
///
/// A major triad whose root lies a fifth above the next bar's root is that bar's
/// dominant, and a dominant states its function through the tritone between its
/// third and its seventh. The flag is DERIVED from the progression rather than
/// declared per bar, so a plan with no fifth-fall stays entirely triadic and a
/// secondary dominant picks the seventh up on the same rule as the home one.
/// Apply to a finished plan, after every pin, so the closing V -> I is covered.
///
/// The seventh must also belong to the working scale. Every accompaniment line
/// in these forms is diatonic, so a chromatic seventh would be a chord tone
/// nothing can reach. It is the tonic that this excludes: I falling to IV is a
/// fifth-fall like any other, but its seventh is the flat seventh degree, which
/// turns the home chord into a secondary dominant and leaves the key.
///
/// @param plan Per-bar chord plan, modified in place.
/// @param triad_only_bars Bars that must keep the plain triad whatever the
///        progression says (a modulation's pivot is a harmony both keys own, and
///        the seventh is exactly the tone that stops it being shared).
/// @param mode Diatonic mode supplying the scale the seventh must belong to.
/// @param cyclic Whether the last bar's successor is the first. A ground cycle
///        repeats, so its closing dominant really does fall to the tonic that
///        opens the next statement; a through-composed section's does not.
void markDominantSevenths(std::vector<detail::ChordSpec>& plan,
                          const std::vector<int>& triad_only_bars, detail::Mode mode, bool cyclic);

// ---------------------------------------------------------------------------
// Shared texture / parallel-avoidance machinery.
//
// The form builders place every voice as verbatim Material in a deterministic
// voice order. A line built later in that order must be able to read what every
// earlier voice is sounding at a given tick so it can pick an anchor that is
// consonant with the concurrent theme tones and that does not form a parallel
// fifth/octave against any earlier voice (the cardinal Bach prohibition). The
// helpers below provide that read-back registry, the parallel predicate, and a
// tier-scored consonant anchor selector, shared across the form builders.
// ---------------------------------------------------------------------------

/// @brief Interval class (0..11) folded to consonance, true when consonant.
///
/// Consonant interval classes are the unison/octave, m3/M3, P4, P5, and m6/M6
/// families (IC 0,3,4,5,7,8,9 mod 12); the dissonant complement the scorer
/// penalises is {1,2,6,10,11} (m2/M2/TT/m7/M7). A perfect fourth (IC 5) is
/// treated as consonant here because it sits between upper voices over a
/// chord-tone bass. Accepts any signed interval (it is folded into [0,12)).
///
/// @param interval Signed semitone interval (or interval class).
/// @return True when the folded interval class is consonant.
constexpr bool isConsonantIc(int interval) {
  const int ivc = ((interval % 12) + 12) % 12;
  return ivc == 0 || ivc == 3 || ivc == 4 || ivc == 5 || ivc == 7 || ivc == 8 || ivc == 9;
}

/// @brief Test whether two pitches form a consonant interval class.
///
/// Convenience wrapper over isConsonantIc for a pair of MIDI pitches: the
/// external scorer's vertical-dissonance metric samples every beat and flags a
/// beat dissonant when any sounding pair has interval class in {1,2,6,10,11}
/// (m2 / M2 / TT / m7 / M7). The consonant classes are unison/octave (0),
/// m3/M3 (3/4), P4 (5), P5 (7), and m6/M6 (8/9).
///
/// @param pitch_a First MIDI pitch.
/// @param pitch_b Second MIDI pitch.
/// @return True if the pair's interval class is consonant.
constexpr bool isConsonantPair(int pitch_a, int pitch_b) {
  return isConsonantIc(pitch_a - pitch_b);
}

/// @brief True when moving from (line_prev, other_prev) to (cand, other_curr)
///        forms a forbidden parallel or hidden perfect fifth/octave.
///
/// A parallel perfect = both voices change pitch in the same direction and the
/// interval class is 0 (octave/unison) or 7 (fifth) at both the previous and the
/// current onset. A hidden perfect = the same-direction arrival lands on IC 0/7
/// from a different interval with the upper-moving voice leaping (> 2 semitones).
/// Both are the cardinal Bach prohibition between independent voices.
///
/// @param line_prev The line-under-construction's previous pitch (-1 = none).
/// @param cand The line-under-construction's candidate current pitch.
/// @param other_prev The already-placed voice's previous pitch (-1 = silent).
/// @param other_curr The already-placed voice's current pitch (-1 = silent).
/// @return True when the motion forms a forbidden parallel/hidden perfect.
bool formsPerfectParallel(int line_prev, int cand, int other_prev, int other_curr);

/// @brief True when the pair leaves a perfect fifth or octave and lands on the
///        same class again by contrary motion (an anti-parallel perfect).
///
/// The third peer of the two predicates around it, kept separate for the same
/// reason: the three faults are ranked, not interchangeable. A true parallel is
/// the cardinal prohibition, an anti-parallel a firmer blemish than a battuta
/// but milder than a parallel, and a guard that pooled them would step off the
/// mildest onto the worst whenever the clean candidates ran out.
///
/// @param line_prev The line-under-construction's previous pitch (-1 = none).
/// @param cand The line-under-construction's candidate current pitch.
/// @param other_prev The already-placed voice's previous pitch (-1 = silent).
/// @param other_curr The already-placed voice's current pitch (-1 = silent).
/// @return True when the motion forms an anti-parallel perfect.
bool formsAntiParallelPerfect(int line_prev, int cand, int other_prev, int other_curr);

/// @brief True when the motion arrives at a perfect octave/unison by contrary
///        motion with the upper voice leaping down into it (ottava battuta).
///
/// Deliberately a THIRD predicate rather than a branch of formsPerfectParallel.
/// The three faults are not interchangeable: a parallel perfect is the cardinal
/// prohibition, a battuta a lesser blemish the reference corpus itself commits
/// regularly. Folding battuta into the parallel test makes a guard that cannot
/// find a fully clean tone fall back to a TRUE PARALLEL in order to dodge a
/// battuta -- trading the worst fault for the mildest one, backwards. Callers
/// must therefore rank the two, never union them: prefer a candidate free of
/// both, then one that is merely a battuta, and only then one that is parallel.
///
/// @param line_prev The line-under-construction's previous pitch (-1 = none).
/// @param cand The line-under-construction's candidate current pitch.
/// @param other_prev The already-placed voice's previous pitch (-1 = silent).
/// @param other_curr The already-placed voice's current pitch (-1 = silent).
/// @return True when the motion forms an ottava battuta.
bool formsBattuta(int line_prev, int cand, int other_prev, int other_curr);

/// @brief True only for a TRUE parallel perfect (IC 0/7 of the same class at
///        both onsets under same-direction motion); the hidden-perfect
///        extension of formsPerfectParallel is excluded.
///
/// The relaxed tier for guards facing a forced arrival: when an immutable tone
/// (a CF skeleton note) meets a band-pinned tone (the bass root) on a perfect
/// interval, every approach candidate is at least a hidden perfect, so a guard
/// demanding full freedom keeps whatever it started with -- including a true
/// parallel. Checking this predicate instead lets it displace off the true
/// parallel and accept the unavoidable hidden.
///
/// @param line_prev The line-under-construction's previous pitch (-1 = none).
/// @param cand The line-under-construction's candidate current pitch.
/// @param other_prev The already-placed voice's previous pitch (-1 = silent).
/// @param other_curr The already-placed voice's current pitch (-1 = silent).
/// @return True when the motion forms a true parallel perfect.
/// @note Forwards to isStrictParallelPerfect (material_pair_guard.h), the one
///       definition of the strict test.
bool formsStrictPerfectParallel(int line_prev, int cand, int other_prev, int other_curr);

/// @brief Motion of one already-placed voice across two consecutive onsets.
struct ConcurrentMotion {
  VoiceId voice = 0;  // the already-placed voice this motion belongs to.
  int prev = -1;      // sounding pitch at the previous onset (-1 = silent).
  int curr = -1;      // sounding pitch at the current onset (-1 = silent).
};

/// @brief Whether `cand`, struck after `line_prev`, makes a second, seventh or tritone with the
///        struck lowest tone in a sound that no seventh chord holds.
/// @param first First of the other voices' motions into the onset.
/// @param last One past the last of them.
bool strikesOutsideChord(int cand, int line_prev, const ConcurrentMotion* first,
                         const ConcurrentMotion* last);

/// @brief Whether the chord at `tick` keeps `pitch` from being respelled as `bent` in `key`: it
///        names the tone, or the respelling would lie a semitone from its tone foreign to the key.
bool chordKeepsSpelling(const HarmonicPlan& plan, Tick tick, int pitch, int bent,
                        const KeyContext& key);

/// @brief Perfect-motion fault ranks a moving line can form against another,
///        clean to worst: battuta, hidden perfect, contrary arrival at the same
///        perfect class, true parallel. Callers relieve a fault only onto a
///        strictly lower rank, so no fault is traded for its equal.
inline constexpr int kMotionRankClean = 0;
inline constexpr int kMotionRankBattuta = 1;
inline constexpr int kMotionRankHidden = 2;
inline constexpr int kMotionRankAntiParallel = 3;
inline constexpr int kMotionRankParallel = 4;

/// @brief Rank of the motion (line_prev -> cand) against (other_prev -> other_curr).
/// @return kMotionRankClean when either voice is silent at either onset.
int perfectMotionRank(int line_prev, int cand, int other_prev, int other_curr);

/// @brief Worst rank the motion (line_prev -> cand) forms against any of `motions`.
int worstPerfectMotionRank(int line_prev, int cand, const std::vector<ConcurrentMotion>& motions);

/// @brief Lowest worstPerfectMotionRank with which `tone` reaches an octave of `arrival_pc` in
///        [band_lo, band_hi]; kMotionRankClean when the band holds none.
///
/// An arrival on a fixed pitch class leaves only its octave free, so the departure carries
/// whatever fault the best of those octaves still forms.
int bestArrivalRankIntoPitchClass(int tone, int arrival_pc, int band_lo, int band_hi,
                                  const std::vector<ConcurrentMotion>& motions);

/// @brief True when the step from `from` to `to` is an augmented second in the local key at
///        `onset` (a minor third on adjacent letters, its inversion included) or a tritone.
bool isAugmentedStep(int from, int to, const HarmonicPlan& plan, Tick onset);

/// @brief Rank of each band pitch as the next tone of a line whose last tone is `last_tone`,
///        heard across any rest between them; the `line_rank` of consonantChordTone.
///
/// The step itself is weighed first: an isAugmentedStep adds 4. Below that sits the perfect
/// motion the step forms against `motions`, in the selector's downbeat tier order: 0 clean,
/// 1 battuta, 2 contrary arrival, 3 parallel or hidden. An arrival on another voice's own pitch
/// names no upper line, so there a leap in either of the two makes it hidden. A rest keeps the
/// validator from pairing the step, yet it is still heard as one line.
/// @return One rank per pitch of [band_lo, band_hi]; empty when there is no last tone.
std::vector<int> lineRankFromLastTone(int last_tone, Tick onset, int band_lo, int band_hi,
                                      const std::vector<ConcurrentMotion>& motions,
                                      const HarmonicPlan& plan);

/// @brief A tone of another voice that a tone is heard against, and the later of their two onsets.
struct HeardTone {
  int pitch = 0;
  Tick judged_at = 0;
};

/// @brief True when `pitch` is the other inflection of a letter one of `heard` spells, each pair
///        read in the local key at its later onset (rule_helpers::isCrossRelationPc).
bool formsCrossRelation(int pitch, const std::vector<HeardTone>& heard, const HarmonicPlan& plan);

/// @brief Lowest pitch the voices sound at `tick`, -1 when all are silent.
/// @param pitch_at Pitch a voice sounds at a tick, -1 when silent.
template <typename PitchAt>
int lowestSounding(const PitchAt& pitch_at, VoiceId num_voices, Tick tick) {
  int lowest = -1;
  for (VoiceId voice = 0; voice < num_voices; ++voice) {
    const int pitch = pitch_at(voice, tick);
    if (pitch >= 0 && (lowest < 0 || pitch < lowest))
      lowest = pitch;
  }
  return lowest;
}

/// @brief True when `line` stands on an unresolved fourth over the bass at `beat`
///        (rule_helpers::isUnresolvedBassFourth).
///
/// The resolution is read at the sixteenth grain, as the line's first change within the beat over
/// the held bass. No pedal declaration is read, so no bass counts as a pedal.
/// @param pitch_at Pitch a voice sounds at a tick, -1 when silent.
template <typename PitchAt>
bool standsOnBassFourth(const PitchAt& pitch_at, VoiceId line, VoiceId num_voices, Tick beat) {
  constexpr Tick kResolutionGrain = kTicksPerBeat / 4;
  const auto lowest_at = [&](Tick tick) { return lowestSounding(pitch_at, num_voices, tick); };
  const int upper = pitch_at(line, beat);
  const int bass = lowest_at(beat);
  if (upper < 0 || (upper - bass) % 12 != interval::kPerfect4th)
    return false;
  const auto resolves = [&] {
    for (Tick tick = beat + kResolutionGrain; tick <= beat + kTicksPerBeat;
         tick += kResolutionGrain) {
      if (lowest_at(tick) != bass)
        return false;
      const int pitch = pitch_at(line, tick);
      if (pitch != upper)
        return pitch >= 0 && (upper - pitch == 1 || upper - pitch == 2);
    }
    return false;
  };
  return rule_helpers::isUnresolvedBassFourth(upper, bass, lowest_at(beat + kTicksPerBeat),
                                              /*over_pedal=*/false, resolves);
}

/// @brief True when `line` is the third or the sixth of a diminished sixth chord at `tick`: the
///        diminished triad over its own third.
///
/// Every sounding voice is read. Each has to be a tone of the chord, a third and a sixth have to
/// stand above the bass, and the sixth, the chord's root and leading tone, in one voice only.
/// @param pitch_at Pitch a voice sounds at a tick, -1 when silent.
template <typename PitchAt>
bool standsInDiminishedSixthChord(const PitchAt& pitch_at, VoiceId line, VoiceId num_voices,
                                  Tick tick) {
  constexpr int kThird = 3;
  constexpr int kSixth = 9;
  const int bass = lowestSounding(pitch_at, num_voices, tick);
  int thirds = 0;
  int sixths = 0;
  for (VoiceId voice = 0; voice < num_voices; ++voice) {
    const int pitch = pitch_at(voice, tick);
    if (pitch < 0)
      continue;
    const int above = (pitch - bass) % 12;
    if (above != 0 && above != kThird && above != kSixth)
      return false;
    thirds += above == kThird ? 1 : 0;
    sixths += above == kSixth ? 1 : 0;
  }
  const int own = pitch_at(line, tick);
  return own >= 0 && (own - bass) % 12 != 0 && thirds > 0 && sixths == 1;
}

/// @brief Registry of every already-placed note (theme AND figuration).
///
/// A line built later in the deterministic voice order reads this registry to
/// learn what every earlier voice sounds at a given tick. This drives two
/// things: (1) the consonance-aware figuration anchor picks a chord tone that is
/// consonant with the concurrent theme tone, and (2) the parallel-aware anchor
/// avoids same-direction arrivals on interval class 0/7 against any earlier
/// voice.
///
/// A lookup costs O(log n) in the tones recorded plus the tones in its reach.
class ThemeToneRegistry {
 public:
  /// @brief One placed note for the inter-voice lookup.
  struct ThemeTone {
    Tick tick = 0;
    Tick duration = 0;
    VoiceId voice = 0;
    int pitch = 0;
  };

  /// @brief Record a placed note (theme or figuration) for the inter-voice
  ///        lookup.
  ///
  /// Quarter-note thematic onsets pass their quarter duration; figuration notes
  /// pass their actual sub-beat duration so the concurrent-pitch lookup resolves
  /// the right sounding pitch at any onset, not only beat onsets.
  void record(Tick tick, VoiceId voice, int pitch, Tick duration);

  /// @brief Put `tones` in place of the tone `voice` strikes at `tick`.
  ///
  /// Nothing changes when `voice` strikes nothing there or `tones` is empty.
  void replaceTone(VoiceId voice, Tick tick, const std::vector<NoteEvent>& tones);

  /// @brief Pitch sounding in `voice` at `tick`, or -1 when the voice is silent.
  ///
  /// Returns the latest-onset note of `voice` whose [start, start+duration)
  /// window contains `tick`. Used to read what an earlier-placed voice sounds at
  /// a beat onset so the line under construction can avoid a parallel against it.
  int soundingPitchInVoice(VoiceId voice, Tick tick) const;

  /// @brief Pitch of the latest onset in `voice` strictly before `tick`, or -1.
  ///
  /// Unlike soundingPitchInVoice(tick - 1), a rest does not hide the tone: a
  /// parallel is heard note to note across a rest, so a guard reads this as the
  /// other voice's "from" tone.
  int onsetPitchBefore(VoiceId voice, Tick tick) const;

  /// @brief Lowest and highest pitch `voice` sounds anywhere in [start, end).
  ///
  /// @param voice Voice to scan.
  /// @param start Window start (inclusive).
  /// @param end Window end (exclusive).
  /// @param out_lowest Receives the lowest sounding pitch, or -1 when silent.
  /// @param out_highest Receives the highest sounding pitch, or -1 when silent.
  void pitchRangeDuring(VoiceId voice, Tick start, Tick end, int& out_lowest,
                        int& out_highest) const;

  /// @brief Lowest and highest pitch sounding at `tick` in the voices [first, end), or -1 when
  ///        they are silent.
  void pitchRangeAt(Tick tick, VoiceId first, VoiceId end, int& out_lowest, int& out_highest) const;

  /// @brief Collect concurrent theme-tone pitches at `tick` excluding `voice`.
  ///
  /// The figuration on `voice` must not clash with any statement sounding at the
  /// same beat. An onset match against each registered note's [start, start+dur)
  /// window captures the concurrent tone (theme tones span a quarter; figuration
  /// tones span their own sub-beat duration). They come in the order they were recorded.
  void concurrentThemePitches(Tick tick, VoiceId voice, std::vector<int>& out_pitches) const;

  /// @brief Gather each earlier voice's (prev, curr) motion around a beat onset.
  ///
  /// For every voice other than `voice`, reads the pitch it sounds at `tick` and
  /// at `prev_tick`. The line under construction consults these so its own beat
  /// anchor never forms a parallel (same-direction arrival on interval class
  /// 0/7) with a voice already placed. Only voices sounding at the current onset
  /// are returned; a voice silent at `tick` cannot be in a parallel here.
  ///
  /// @param prev_tick Previous onset.
  /// @param tick Current onset.
  /// @param voice The line-under-construction's voice (excluded from the scan).
  /// @param num_voices Number of voices to scan (each lower index sounds higher).
  /// @param out_motions Receives one ConcurrentMotion per sounding earlier voice.
  void concurrentMotions(Tick prev_tick, Tick tick, VoiceId voice, VoiceId num_voices,
                         std::vector<ConcurrentMotion>& out_motions) const;

  /// @brief Gather each other voice's motion into an arrival of `voice` at `tick`.
  ///
  /// Each voice is read one sixteenth before the arrival, the union-onset pairing
  /// the parallel checks apply: a figuration's last running tone into the beat is
  /// the tone it pairs with, not the one at the previous beat. Every judgement of
  /// a perfect approach into an arrival reads through here, so the stage that
  /// places a tone and the stage that repairs it see the same pair.
  void arrivalMotions(Tick tick, VoiceId voice, VoiceId num_voices,
                      std::vector<ConcurrentMotion>& out_motions) const;

  /// @brief Gather each other voice's motion into an onset of `voice` at `tick`, as the
  /// validator pairs it.
  ///
  /// Each voice's "from" tone is the one it sounds just before `tick`: the last tone it
  /// struck, however fast it runs, and none when it rests into the onset. A fixed
  /// sixteenth back lands on an earlier tone under a run faster than sixteenths.
  void motionsIntoOnset(Tick tick, VoiceId voice, VoiceId num_voices,
                        std::vector<ConcurrentMotion>& out_motions) const;

  /// @brief Give each of `motions` that rests into `tick` its voice's last tone as the "from" tone.
  ///
  /// Only a voice that sounded within `longest_rest` before `tick` is read this way; one silent
  /// for longer keeps -1.
  void hearAcrossRests(Tick tick, Tick longest_rest, std::vector<ConcurrentMotion>& motions) const;

  /// @brief Gather the tones a cross relation pairs with a tone of `voice` over
  ///        [onset, onset + duration], as the validator pairs them.
  ///
  /// Of each other voice: every tone sounding or struck in that span, its end included, and the
  /// last tone it released before `onset` unless `voice` has struck since. Voice by voice, each in
  /// the order it was recorded.
  void tonesHeardAgainst(Tick onset, Tick duration, VoiceId voice, VoiceId num_voices,
                         std::vector<HeardTone>& out_heard) const;

 private:
  /// One voice's tones as indices into `tones_`, by onset and, on a shared onset, as recorded.
  struct VoiceTones {
    std::vector<std::size_t> by_onset;
    Tick longest = 0;  ///< Longest duration among them, bounding how far back one can still sound.
  };

  void index(std::size_t idx);
  const VoiceTones* tonesOf(VoiceId voice) const;
  /// Position in `line.by_onset` of its first tone struck at or after `tick`.
  std::size_t firstFrom(const VoiceTones& line, Tick tick) const;
  /// The tone of `line` struck last before `tick`, the first recorded on a shared onset, or null.
  const ThemeTone* lastBefore(const VoiceTones& line, Tick tick) const;

  std::vector<ThemeTone> tones_;
  std::vector<VoiceTones> voices_;
};

/// @brief Derive and realize a shared two-pass countersubject.
///
/// Pass 1 scores one in-band diatonic anchor per source note, preferring
/// consonance, contrary motion, and short repeat runs. Pass 2 realizes those
/// anchors with a complementary quarter/run/arpeggio rhythm while the source
/// pitch is held; settleCountersubjectLine then clears the finished line of
/// augmented seconds and doubled leading tones. Fugue and sectional fugue-tail builders share this
/// exact path so pitch scoring and rhythmic realization cannot drift.
///
/// @param avoid_battuta Add the ottava-battuta term to the pass-1 score. The
///        arrival is contrary motion, so the similar-motion term never sees it.
///        Off by default: the line this derives is also the line later entries
///        restate, and callers that restate it must first check that the
///        avoiding line still combines with the entry it will meet.
/// @param harmony Plan whose local key and chord spell the line (detail::spellScale)
///        together with the source tone it sounds against; nullptr spells it in
///        the home key with only the source tone.
/// @param source_is_lowest The source line is the lowest voice sounding under
///        this one. The pass-1 consonance term reads isConsonantIc, which
///        admits the perfect fourth because a fourth between upper voices sits
///        over a chord-tone bass; with nothing sounding below the source that
///        premise is gone and the same fourth is a second inversion the ear
///        waits on. Ranked rather than vetoed, so the fourth is still reachable
///        when the band offers no consonance -- the alternative to a fourth
///        over the bass is a leap out of the line's own shape.
/// @param exits The piece's leading-tone exits; nullptr leaves the line's as drawn.
void appendScoredCountersubject(const std::vector<MaterialNote>& source, VoiceId voice, Tick start,
                                Tick end, int band_lo, int band_hi, detail::Mode mode,
                                std::vector<MaterialNote>& destination, ThemeToneRegistry& registry,
                                const HarmonicPlan* harmony, bool avoid_battuta = false,
                                bool source_is_lowest = false, LeadingToneExits* exits = nullptr);

/// @brief Replace part of one carrier span with an explicit suspension carrier.
///
/// The original carrier is split at preparation and where the pattern lets the line resume,
/// so its authored notes cannot overlap the three-note prep/suspension/resolution
/// replay. Span ids remain unique and all unrelated spans are preserved.
/// Returns false when no containing span exists or the declaration is invalid;
/// planResumption fills its release and resume ticks.
bool installSuspensionCarrier(Material& material, VoicePlan& voice_plan,
                              const SuspensionPattern& pattern);

/// @brief Return the latest-onset material pitch sounding at a tick, or -1.
int soundingMaterialPitch(const std::vector<MaterialNote>& notes, Tick tick);

/// @brief The tones of the installed figures, which sound in place of the figuration they cover:
///        read ahead of it, they make the top line as it sounds. `figures` are ones
///        installSuspensionCarrier took, not declared holds, which carry no release.
std::vector<MaterialNote> carriedTones(const std::vector<SuspensionPattern>& figures);

/// @brief The top line's tone at `tick`: a carried tone where one sounds, else the figuration's.
int soundingTopPitch(const std::vector<MaterialNote>& carried,
                     const std::vector<MaterialNote>& figuration, Tick tick);

/// @brief Design a bass-verified upper-voice suspension inside a register band.
///
/// Supports 4-3, 7-6, and 9-8. The preparation pitch equals the suspended
/// pitch, is consonant over `bass_at_preparation`, and resolves down one
/// diatonic-sized semitone step to the type-specific consonance. Both tones are
/// spelled under `resolution_chord` when given, so a 4-3 over the minor
/// dominant resolves to its leading tone, and the prepared tone under
/// `preparation_chord` too, so it never sounds the lowered 7th over a major
/// dominant. Returns false when the supplied bass motion and band admit no
/// valid pattern.
///
/// @param allow_prepared_seventh Also admit a preparation that is the seventh
///        of `preparation_chord` rather than a consonance over its bass -- the
///        ii7 - V 4-3, whose fourth is prepared as the seventh of ii. The caller
///        must declare that seventh in the harmonic plan.
bool designUpperSuspension(SuspensionType type, Tick preparation_tick, Tick suspension_tick,
                           Tick resolution_tick, VoiceId voice, std::uint8_t bass_at_preparation,
                           std::uint8_t bass_at_suspension, std::uint8_t bass_at_resolution,
                           std::uint8_t upper_at_preparation, std::uint8_t upper_at_suspension,
                           std::uint8_t upper_at_resolution, int band_lo, int band_hi,
                           detail::Mode mode, SuspensionPattern* pattern,
                           const detail::ChordSpec* resolution_chord,
                           const detail::ChordSpec* preparation_chord,
                           bool allow_prepared_seventh = false);

/// @brief Pick the band chord tone that is consonant and parallel-free.
///
/// Enumerates the chord tones of `chord` inside the [band_lo, band_hi] register
/// band and returns the one nearest `target` that is (1) consonant against every
/// concurrent theme pitch and (2) does not form a parallel / hidden perfect
/// fifth or octave with any earlier-placed voice, given this line's own previous
/// beat anchor (`line_prev`). The downbeat anchor must always be a genuine chord
/// tone (figuration_harmonic_consistency checks the bar downbeat), so on the
/// downbeat this only ever returns chord tones. The selection is a strict
/// deterministic priority: a consonant, parallel-free chord tone first; then
/// (with `parallel_free_over_consonant`) a parallel-free tone with the mildest
/// clash profile (sharp ic 1/6/11 clashes weighted double); then a consonant
/// tone that forms a parallel; then the parallel-free clashing tone when the
/// flag is off; then the least-dissonant tone. The flag encodes a per-form
/// contract: fugue-family figuration prefers the parallel-free escape (the
/// parallel fifth/octave is the cardinal prohibition, and earlier-placed
/// verbatim or ornament lines can pin the vertical so that no consonant
/// parallel-free tone exists -- a mild passing clash or an oblique repeat is
/// the correct escape there), while ground-variation forms hold every beat
/// onset mutually consonant over the held ground and keep consonance first.
///
/// `target` is the previous beat's anchor, so consecutive anchors chain to the
/// nearest admissible chord tone of each other -- the per-beat anchor chain
/// therefore stays conjunct rather than leaping between register extremes.
///
/// The voice-ordering window keeps the per-tick register order intact: a
/// lower-indexed voice sounds higher, so the anchor stays at or below every
/// concurrent lower-index voice and at or above every concurrent higher-index
/// voice even when a verbatim entry briefly leaves its own band.
///
/// @param chord The bar's chord (supplies the triad pitch classes).
/// @param voice Voice index (selects the order window side per concurrent voice).
/// @param band_lo Register band floor for this voice.
/// @param band_hi Register band ceiling for this voice.
/// @param target Preferred register centre (the wave is built around it).
/// @param theme_pitches Concurrent thematic pitches to stay consonant against.
/// @param line_prev This line's previous beat anchor (-1 = none yet).
/// @param motions Earlier voices' (prev, curr) motion around this onset.
/// @param mode Diatonic mode selecting the in-scale test for non-downbeat tones.
/// @param downbeat True only on the bar downbeat, which must be a genuine chord
///        tone (figuration_harmonic_consistency); off-downbeat beats may anchor
///        on any consonant diatonic tone, widening the parallel-free options so
///        two figuration voices over one triad are not forced into a parallel.
/// @param window_pitches Pitches other voices sound INSIDE this anchor's sustain
///        window (after the onset). A sustained anchor (e.g. a quarter-note bass
///        under an eighth-note line placed earlier) can be onset-consonant yet
///        clash with a mid-beat attack above it; among equally onset-consonant
///        candidates the one with fewer window clashes wins. Tie-breaker only:
///        onset consonance always dominates, so an empty vector (the default)
///        reproduces the previous behaviour exactly.
/// @param sustained_bass True when this line is the texture's bass and holds
///        while the voices above it move on -- one long support tone or pedal
///        per bar, not a beat anchor in a running line. Only then do the window
///        pitches also decide the second inversion: such a tone forms nearly all
///        of its intervals after its own onset, so a bass judged where it is
///        struck is judged against a fraction of what it supports. Under a beat
///        anchor the same fourth lasts a sixteenth and is the passing fourth the
///        style writes constantly, which is why this is not the default.
/// @param line_rank Rank per band pitch (index pitch - band_lo), lower first and below 16. It
///        orders candidates inside each tier ahead of window clashes and distance and never moves
///        one between tiers; a fourth over the sounding bass still leads it. Empty (the default)
///        ranks every pitch equally.
/// @return A chord-tone (downbeat) or diatonic (off-beat) MIDI pitch in band.
int consonantChordTone(const detail::ChordSpec& chord, int voice, int band_lo, int band_hi,
                       int target, const std::vector<int>& theme_pitches, int line_prev,
                       const std::vector<ConcurrentMotion>& motions, detail::Mode mode,
                       bool downbeat, const std::vector<int>& window_pitches = {},
                       bool parallel_free_over_consonant = false, bool sustained_bass = false,
                       const std::vector<int>& line_rank = {});

/// @brief Replace a line's closing two bars with the shared cadential landing.
///
/// The Baroque closing formula every form lands on: the figuration stops
/// running, a long penultimate tone takes the cadential trill, and the final
/// tone is held plain. Erases every note of `line` at or after the
/// penultimate bar (`penult_bar_start`) and appends:
///   * an eighth-note approach run through the cadence's first structural
///     beat (four eighths in 4/4, two in 3/4) that walks diatonically INTO the
///     pre-final tone, spelled over the closing dominant (in minor the raised
///     6th and leading tone) — ascending when the run fits the band, otherwise
///     descending from above;
///   * the held pre-final tone from beat three in 4/4 or beat two in 3/4 — the
///     trill site on the real beat grid inside the cadence window;
///   * a full-bar final tone — the held resolution (a voice's last attack is
///     never ornamented).
///
/// @param line The voice's note list (modified in place).
/// @param penult_bar_start Tick of the penultimate bar's downbeat.
/// @param ticks_per_bar Bar length (1920 = 4/4, 1440 = 3/4).
/// @param prefinal The held pre-final pitch (leading tone or supertonic —
///        whichever the caller's penultimate harmony supports).
/// @param final_pitch The held final pitch (the tonic in cadencing forms).
/// @param mode Diatonic mode for the approach run.
/// @param band_lo Approach register floor: a run that would dip below it
///        flips to the descending shape.
/// @param downbeat_chord When non-null, the approach's first (downbeat) tone
///        is snapped to the nearest chord tone of this chord, satisfying the
///        figuration downbeat chord-tone rule for FigurationCarrier lines.
/// @param prefer_descending Force the descending approach shape (a run from
///        above into the pre-final tone). Ground-variation forms use it when
///        the penultimate bar's immutable ground tone clashes with the
///        ascending run's downbeat.
/// @param lift_ceiling When positive, re-octave the whole formula (+12) when
///        the line it interrupts runs high: if the last figuration pitch
///        before the landing sits more than a major sixth above the approach
///        run's entry tone, the close would fall off a registral cliff at the
///        seam, so the formula lifts an octave instead (pitch classes are
///        preserved, so every consonance relation against the other voices is
///        unchanged). The lift is skipped when the trill's upper neighbour or
///        the final tone would pass this pitch, the top of the instrument's
///        keyboard. Zero keeps the caller's register.
/// @param ts_numerator Notated beats per bar; 3 selects the real second beat.
void appendCadentialLanding(std::vector<MaterialNote>& line, Tick penult_bar_start,
                            Tick ticks_per_bar, int prefinal, int final_pitch, detail::Mode mode,
                            int band_lo, const detail::ChordSpec* downbeat_chord = nullptr,
                            bool prefer_descending = false, int lift_ceiling = 0,
                            std::uint8_t ts_numerator = 4);

/// @brief Land a middle voice on a closing V-I cadence over a coda bass.
///
/// A middle line written from the bar chords of a ground no longer describes a
/// coda that steps to the dominant on the penultimate bar's closing beat and
/// states the tonic under the final bar. The line therefore stops at that
/// approach beat (a note held into it is cut there) and states the cadence
/// itself: a dominant tone, leading tone first, then the tone completing the
/// closing triad, third first. Both are taken under the variation (the approach
/// under every variation tone over its sustain and under the closing tone too)
/// and over the bass, ranked rather than filtered: a true parallel
/// outranks a clash with the variation, which outranks a hidden perfect, which outranks doubling a
/// tone the variation sounds or leaping a tritone, which outranks a less characteristic chord tone,
/// which outranks distance from the tone just sounded. Pitches are in the C-tonic frame.
///
/// @param notes The middle line in tick order, edited in place.
/// @param final_variation The upper line sounding over the close.
/// @param final_bar_tick Tick of the final bar's downbeat.
/// @param approach_tick Tick of the dominant approach beat.
/// @param final_duration Duration of the closing tone.
/// @param coda_support Bass tone sounding just before the approach beat.
/// @param coda_dominant Bass tone on the approach beat.
/// @param coda_tonic Bass tone under the final bar.
/// @param major_close Whether the closing triad takes a major third.
/// @param fallback_previous Reference pitch when the line has sounded nothing
///        before the approach; -1 leaves such a line untouched.
/// @return True when both cadence tones were placed.
bool closeMiddleVoiceOnCadence(std::vector<MaterialNote>& notes,
                               const std::vector<MaterialNote>& final_variation,
                               Tick final_bar_tick, Tick approach_tick, Tick final_duration,
                               int coda_support, int coda_dominant, int coda_tonic,
                               bool major_close, int fallback_previous = -1);

/// @brief How a candidate stretto canon reads against itself.
///
/// Lays the leader and the delayed follower on a sixteenth grid and scans the
/// overlap for interval class 1, 6 or 11 (the semitone/tritone family) held
/// for a full quarter note or longer. Brief passing seconds are idiomatic in a
/// stretto, but both lines are verbatim Material -- Generation-scope validation
/// exempts Material x Material pairs -- so a beat-long m2/M7
/// between the two theme statements would ship unflagged. The caller uses this
/// to vet each (delay, interval) configuration before committing the canon.
///
/// The same scan counts the true parallel perfects the pair would sound. Every
/// canon configuration here transposes the follower by an octave or a fifth, so
/// the two lines start a perfect interval apart and stay there wherever the
/// subject's own contour repeats -- the pair is the one place in this form where
/// a parallel would be produced by the design rather than stumbled into, and no
/// later pass can answer for it, because a follower that is re-aimed is no
/// longer the imitation the stretto exists to state. That is why the count is
/// taken here, while the choice of configuration is still open. The slot grid
/// reads the pair exactly as a union-onset reading does: a slot where only one
/// line moves is oblique motion and counts for nothing.
///
/// @param leader_pat The leader's 16-note pattern (middle-entry material).
/// @param leader_total Total semitone shift applied to the leader.
/// @param follower_pat The follower's 16-note pattern (exposition subject).
/// @param follower_total Total semitone shift applied to the follower.
/// @param leader_rhythm Leader per-note durations (one subject statement).
/// @param follower_rhythm Follower per-note durations (zero-length tail
///        entries lay nothing, so a one-bar head vets only its own span).
/// @param delay_bars Follower entry delay in bars (1..window_bars-1).
/// @param window_bars Length of the leader statement, in bars.
/// @return The overlap's dissonance profile (see StrettoOverlapProfile).
struct StrettoOverlapProfile {
  bool sustains_sharp = false;  // ic 1/6/11 held for >= a quarter note.
  int overlap_slots = 0;        // sixteenth slots where both lines sound.
  int broad_sharp_slots = 0;    // slots at ic 1/2/6/10/11 (seconds family).
  int parallel_perfects = 0;    // slots where both lines move into one perfect class.
};

StrettoOverlapProfile strettoOverlapProfile(const std::array<std::uint8_t, 16>& leader_pat,
                                            int leader_total,
                                            const std::array<std::uint8_t, 16>& follower_pat,
                                            int follower_total,
                                            const std::array<Tick, 16>& leader_rhythm,
                                            const std::array<Tick, 16>& follower_rhythm,
                                            int delay_bars, int window_bars);

/// @brief Emit an actual cadential I6/4 -> V -> I upper-voice cell.
///
/// The first beat holds the tonic above a dominant pedal (the dissonant fourth
/// of I in second inversion); the next beat resolves down to the leading tone
/// over the same dominant bass, then the following bar resolves to the tonic.
void appendCadentialSixFourLanding(std::vector<MaterialNote>& line, Tick penult_bar_start,
                                   Tick ticks_per_bar, int tonic, int leading_tone);

/// @brief Replace a line's final bar with the compact cadential landing.
///
/// The single-bar variant for forms whose penultimate-bar harmony cannot host
/// a long pre-final tone (the chaconne: its immutable ground reaches the
/// dominant only in the final bar). The final bar splits into a held
/// pre-final tone through the first strong beat (the trill site) and the held
/// final tone for the remainder. In 3/4, that beat is beat two rather than the
/// bar's arithmetic midpoint.
///
/// @param line The voice's note list (modified in place).
/// @param final_bar_start Tick of the final bar's downbeat.
/// @param ticks_per_bar Bar length (1920 = 4/4, 1440 = 3/4).
/// @param prefinal The held pre-final pitch (first half of the bar).
/// @param final_pitch The held final pitch (second half of the bar).
/// @param ts_numerator Notated beats per bar; controls the cadential beat.
void appendCompactCadentialLanding(std::vector<MaterialNote>& line, Tick final_bar_start,
                                   Tick ticks_per_bar, int prefinal, int final_pitch,
                                   std::uint8_t ts_numerator = 4);

}  // namespace bach::composer

#endif  // BACH_COMPOSER_TEXTURE_HELPERS_H
