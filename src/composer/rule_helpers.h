#ifndef BACH_COMPOSER_RULE_HELPERS_H
#define BACH_COMPOSER_RULE_HELPERS_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <vector>

#include "composer/figuration.h"
#include "composer/harmonic_plan.h"
#include "composer/material.h"
#include "composer/provenance.h"
#include "composer/voice_onset_index.h"
#include "core/basic_types.h"

namespace bach::composer {

using bach::NoteEvent;

namespace rule_helpers {

// Harmonic primitives.

// Returns the three triad pitch classes (root, third, fifth) for a chord,
// reduced mod 12. Seventh-chord qualities collapse to their underlying
// triad (the seventh is not part of the returned triad).
std::array<std::uint8_t, 3> triadPitchClasses(const ChordEvent& chord);

// Returns the chord active at `at`: the last ChordEvent whose start_tick
// is <= at. Empty plans return a neutral C-major fallback so callers can
// report validation failure without dereferencing an empty vector.
const ChordEvent& activeChord(const HarmonicPlan& plan, Tick at);

// Like activeChord, but null before the first chord instead of a fallback.
const ChordEvent* chordAt(const HarmonicPlan& plan, Tick tick);

/// @brief True when `pitch` is a tone of the chord active at `tick`, its declared seventh
///        included: what a figuration note opening a bar must be.
bool isFigurationAnchorTone(const HarmonicPlan& plan, Tick tick, int pitch);

// Beat / pitch primitives.

// Returns true iff `tick` lands on a bar downbeat. `ticks_per_bar` is the
// meter-derived bar length (HarmonicPlan::ticksPerBar()); it defaults to the
// global kTicksPerBar (4/4 = 1920) so pre-meter callers stay byte-identical.
bool isStrongBeat(Tick tick, Tick ticks_per_bar = kTicksPerBar);

/// @brief Return the centralized meter/profile-aware strength at a tick.
MetricalStrength metricalStrengthAt(const HarmonicPlan& plan, Tick tick);

/// @brief True for primary or secondary structural accents.
bool isStructuralAccent(const HarmonicPlan& plan, Tick tick);

std::uint8_t pitchClass(std::uint8_t pitch);

// Returns true iff `pitch` is the diatonic leading tone of the plan's key
// (tonic_pc + 11). Used by both candidate enumeration and validator to
// flag notes that require an upward stepwise resolution to the tonic.
bool isLeadingTone(std::uint8_t pitch, const HarmonicPlan& plan);

// Strict leading-tone resolution check. Returns true iff `resolution` is
// the tonic (mod 12), is strictly above `leading`, and the leap is at
// most a whole step. Callers that want the "if leading then must
// resolve; else allow" guard should compose: `!isLeadingTone(prev, plan)
// || isLeadingToneResolution(prev, cand, plan)`.
bool isLeadingToneResolution(std::uint8_t leading, int resolution, const HarmonicPlan& plan);

// The key in force at a tick: the plan's home key updated by every modulation
// whose boundary the tick has reached. This is the single source of truth for
// "what key is it here"; TonalContext and localKeyAt are built on top of it.
using KeyContext = bach::composer::KeyContext;

// Consults only the modulation list, never the chord list, so it stays cheap
// enough for the validator's pairwise rule loops. The list need not be sorted:
// the latest boundary at or before `tick` wins, later entries breaking ties.
KeyContext keyAt(const HarmonicPlan& plan, Tick tick);

// True iff `pc` belongs to the seven-tone collection of the key; a minor key
// uses the harmonic form, whose raised 7th is the degree the dominant needs.
bool isDiatonicPc(std::uint8_t pc, std::uint8_t tonic_pc, bool is_minor);

// Local tonal policy derived from the latest modulation and active harmony.
// `leading_tone_pc` resolves to `resolution_pc`; `has_active_leading_tone` is
// false outside dominant/secondary-dominant contexts.
struct TonalContext {
  std::uint8_t tonic_pc = 0;
  bool is_minor = false;
  bool is_secondary_dominant = false;
  bool has_active_leading_tone = false;
  std::uint8_t leading_tone_pc = 11;
  std::uint8_t resolution_pc = 0;
};

TonalContext tonalContextAt(const HarmonicPlan& plan, Tick tick);
bool isContextualScalePitch(std::uint8_t pitch, const HarmonicPlan& plan, Tick tick,
                            int melodic_motion);

// Tones of the chord sounding at `tick`, seventh included, as the pitch-class
// set detail::spellScale reads; 0 before the first chord. A minor triad whose
// fifth the local minor key lacks reads as that key's diminished triad.
detail::PcMask chordPcsAt(const HarmonicPlan& plan, Tick tick);
bool isContextualLeadingTone(std::uint8_t pitch, const HarmonicPlan& plan, Tick tick);
bool isContextualLeadingToneResolution(std::uint8_t leading, int resolution,
                                       const HarmonicPlan& plan, Tick tick);
bool isContextualAugmentedMelodicInterval(std::uint8_t from, std::uint8_t to,
                                          const HarmonicPlan& plan, Tick from_tick, Tick to_tick);

// Interval primitives (semitones, can be signed).

bool isPerfectInterval(int semitones);

bool isConsonantInterval(int semitones);

// Common-practice vertical consonance is bass-sensitive: a perfect fourth is
// dissonant when its lower note is the actual bass, but the same interval may
// occur between upper voices when both pitches are consonant above the bass.
// Contextual exceptions (prepared suspensions / declared six-four chords) are
// deliberately handled by the validator because they require material and
// harmonic declarations.
bool isConsonantAboveBass(std::uint8_t pitch, std::uint8_t bass_pitch);
bool isBassSensitiveConsonance(std::uint8_t pitch_a, std::uint8_t pitch_b, std::uint8_t bass_pitch);

// A fourth over the bass that stands as a fault on a beat: the upper tone is a
// fourth (any octave) above the lowest sounding pitch, that bass holds into the
// next beat, it is not a declared pedal, and the upper tone has not resolved by
// a step down over it. A bass that steps away makes the fourth a passing one.
// `next_bass` is the lowest pitch one beat later; `over_pedal` is false where
// the caller cannot know; `resolves()` is the caller's read of the upper voice,
// called only for a fourth the other clauses already count.
template <typename Resolves>
bool isUnresolvedBassFourth(int upper, int bass, int next_bass, bool over_pedal,
                            const Resolves& resolves) {
  return upper > bass && (upper - bass) % 12 == 5 && next_bass == bass && !over_pedal &&
         !resolves();
}

// The shape of the upper note that bears an unresolved bass fourth. A note that
// lasts a beat or more is held; a shorter one is read by how its own line moves
// through it: left by a leap of three semitones or more, passed through by step
// on both sides, or anything else (a repeat, a leap in, or a missing neighbour).
enum class BassFourthKind { Held, ShortStepwise, ShortLeapOut, ShortOther };

// `approach` is the bearing note minus the previous note of its line and `leave`
// the next note minus it, each absent where the line has no such note.
inline BassFourthKind classifyBassFourth(Tick upper_duration, std::optional<int> approach,
                                         std::optional<int> leave) {
  if (upper_duration >= kTicksPerBeat)
    return BassFourthKind::Held;
  const auto is_step = [](int interval) { return interval != 0 && std::abs(interval) <= 2; };
  if (leave && std::abs(*leave) >= 3)
    return BassFourthKind::ShortLeapOut;
  if (approach && leave && is_step(*approach) && is_step(*leave))
    return BassFourthKind::ShortStepwise;
  return BassFourthKind::ShortOther;
}

// A cross relation is the SAME scale degree sounding with two different
// chromatic inflections, so the verdict depends on the key rather than on the
// bare semitone distance: D/Eb are two adjacent degrees of C minor but a
// degree and its raised form in C major. Each pitch class is mapped to the
// degree it represents (itself when diatonic, otherwise the degree it is an
// inflection of, preferring the degree a semitone below so a chromatic tone
// reads as raised); the pair is a cross relation iff both map to the same
// degree. The minor reference scale is the harmonic minor, which makes the
// melodic-minor 6th and the natural 7th read as inflections of it.
//
// The key context is required, never defaulted: judging in the wrong key both
// invents cross relations between ordinary neighbouring degrees and hides the
// real ones. Long pieces modulate, so pass the LOCAL key at the tick being
// judged (see keyAt), not the home key.
bool isCrossRelationPc(std::uint8_t a, std::uint8_t b, std::uint8_t tonic_pc, bool is_minor);

// Melodic-interval rules (mirror the Validator melodic-interval rule: forbidden melodic
// leaps for Compose voices). Shared so the CandidateSearch pre-filter
// rejects exactly the leaps the Validator would later reject — keeping
// the two in lockstep instead of letting the search emit a note that
// fails validation and bounces the seed.
//
// isAugmentedMelodicInterval: tritone (6 semis, indistinguishable from an
//   augmented 4th in MIDI) or an augmented 2nd/7th (3 semis between scale
//   degrees one step or a seventh apart). `plan` supplies the diatonic set.
// isDiminishedMelodicInterval: tritone (6) or major 7th (11, the diminished
//   octave spelling).
bool isAugmentedMelodicInterval(std::uint8_t from, std::uint8_t to, const HarmonicPlan& plan);

bool isDiminishedMelodicInterval(std::uint8_t from, std::uint8_t to);

// Union of the two rules above plus the bare tritone: true iff a melodic
// leap from `from` to `to` is one the Validator forbids for Compose notes.
// Callers that need the secondary-dominant exemption must apply it before
// calling (the Validator skips the rule when a has_secondary_of chord is
// active at either endpoint).
bool isForbiddenMelodicLeap(std::uint8_t from, std::uint8_t to, const HarmonicPlan& plan,
                            Tick from_tick = 0, Tick to_tick = 0);

// Pre-commit rule checks. Each returns true iff committing
// `(candidate_pitch, candidate_voice)` at `cur_tick` would violate the
// named rule against any already-placed voice in `placed`. `placed` indexes the
// commit log, which must stay unmodified while the index is in use.

bool createsVoiceCrossing(const VoiceOnsetIndex& placed, VoiceId candidate_voice,
                          std::uint8_t candidate_pitch, Tick cur_tick);

bool createsVerticalDissonance(const VoiceOnsetIndex& placed, VoiceId candidate_voice,
                               std::uint8_t candidate_pitch, Tick cur_tick);

bool createsParallelPerfect(const VoiceOnsetIndex& placed, VoiceId candidate_voice,
                            std::uint8_t candidate_pitch, Tick cur_tick, std::uint8_t prev_pitch,
                            Tick prev_tick);

// Like createsParallelPerfect, but for the case where a faster other voice has
// an onset between the candidate voice's previous onset (prev_tick) and
// cur_tick. createsParallelPerfect compares against the other voice's pitch at
// prev_tick, which can miss a parallel the validator (sampling the union of
// onsets) catches at the intermediate union tick. This complements that check
// by comparing the candidate's move against the other voice's latest
// intermediate onset. Used where a slow Compose voice accompanies a fast
// Material figuration voice.
bool createsParallelPerfectAcrossOnset(const VoiceOnsetIndex& placed, VoiceId candidate_voice,
                                       std::uint8_t candidate_pitch, Tick cur_tick,
                                       std::uint8_t prev_pitch, Tick prev_tick);

// Like createsParallelPerfect but restricted to parallel OCTAVES (unison
// reduced mod 12 == 0). Parallel fifths are NOT checked. Cadence cells
// are allowed to bypass the general parallel-perfect rule because they
// pin specific bass pitch classes, but parallel octaves remain a hard
// stylistic prohibition (the bass line cannot ride in lockstep with an
// upper voice an octave higher into the cadence).
bool createsParallelOctave(const VoiceOnsetIndex& placed, VoiceId candidate_voice,
                           std::uint8_t candidate_pitch, Tick cur_tick, std::uint8_t prev_pitch,
                           Tick prev_tick);

// Anti-parallel perfect: the pair leaves a perfect fifth or octave and lands on
// the same class again by CONTRARY motion. The checks above all require
// same-direction motion, so this class is invisible to every one of them, and
// the search needs it separately or it keeps offering candidates the validator
// then refuses.
bool createsAntiParallelPerfect(const VoiceOnsetIndex& placed, VoiceId candidate_voice,
                                std::uint8_t candidate_pitch, Tick cur_tick,
                                std::uint8_t prev_pitch, Tick prev_tick);

// Ottava battuta: contrary motion into a perfect octave or unison the pair was
// not already on, with the upper voice leaping down into it. Contrary motion,
// so it is disjoint from every parallel check above rather than a variant of
// one, and the search needs it separately or it keeps offering candidates the
// validator then refuses.
bool createsBattuta(const VoiceOnsetIndex& placed, VoiceId candidate_voice,
                    std::uint8_t candidate_pitch, Tick cur_tick, std::uint8_t prev_pitch,
                    Tick prev_tick);

bool createsHiddenParallelPerfect(const VoiceOnsetIndex& placed, VoiceId candidate_voice,
                                  std::uint8_t candidate_pitch, Tick cur_tick,
                                  std::uint8_t prev_pitch, Tick prev_tick);

// Faster-voice complement of createsHiddenParallelPerfect (see
// createsParallelPerfectAcrossOnset for the blind-spot rationale).
bool createsHiddenParallelPerfectAcrossOnset(const VoiceOnsetIndex& placed, VoiceId candidate_voice,
                                             std::uint8_t candidate_pitch, Tick cur_tick,
                                             std::uint8_t prev_pitch, Tick prev_tick);

// `plan` supplies the local key: each pair is judged in the key of the later
// of the two onsets, so an alteration arriving after a modulation is read in
// the key it arrives in.
//
// Succession is a beat-wide tick window here and NOT the onset adjacency the
// finished-score rule uses, because the two questions differ. This one is asked
// while the line is being written, against a partial `placed`: whether anything
// will come to stand between the two tones is not yet decided, so the wider
// window is the conservative reading. The rule that judges a finished score can
// see what actually stands between them and asks that instead.
bool createsCrossRelation(const VoiceOnsetIndex& placed, VoiceId candidate_voice,
                          std::uint8_t candidate_pitch, Tick cur_tick, const HarmonicPlan& plan);

// Material queries.

// Returns the cadence cell whose approach or cadence tick is exactly `tick`,
// or nullptr when no cell touches it. Both candidate enumeration paths use it
// to discover the forced approach/cadence pitch classes at a position.
const CadenceCell* cadenceCellAt(const Material& material, Tick tick);

// Pitch of seed note `seed_index` in step `step` of `tmpl`, sounding at `tick`.
// The one expansion both the FortspinnungSpan replay and the
// sequence_pattern_consistency rule read. Step 0 is the seed verbatim; a later
// step moves the seed by scale degrees in the key in force at the template's
// start, a chromatic seed tone keeping its inflection, and a minor result is
// respelled under the harmony at `tick` (raised 6th and 7th over the
// dominant). The result is not clamped to the MIDI range.
int sequenceStepPitch(const SequenceTemplate& tmpl, std::size_t seed_index, int step, Tick tick,
                      const HarmonicPlan& plan);

// Provenance-bit helpers. Both share the same shape: OR the bits the named
// idiom implies into `rules`, leaving every other bit untouched.

// Functional-harmony helper: set the functional-harmony provenance bits on
// `rules` when the active chord opts into the strict regime (has_degree=true).
// Caller passes `pc` (candidate pitch class) and `is_chord_tone` so the helper
// doesn't recompute triad arithmetic.
//
//   ChordToneRoman  — set when the candidate is a chord tone of a
//                     degree-tagged chord. Stricter sibling of
//                     RuleBit::ChordTone (which fires regardless of
//                     has_degree).
//   InversionLabel  — set when the candidate's pitch class matches the
//                     chord's declared bass pc (i.e. the candidate
//                     could serve as the bass for the inversion). The
//                     bit fires per-voice; whichever voice carries the
//                     bass note will be the one that lights the bit.
//   DoublingChecked — set inside every has_degree chord region, where the
//                     Validator's doubling rules (no leading-tone double, no
//                     7th double) always run. It records participation in
//                     the check, not that the sonority passed it.
void applyP7Bits(RuleIdMask& rules, const ChordEvent& chord, std::uint8_t pc, bool is_chord_tone);

// Plan-dependent provenance bits. `chord` must be the chord active at the
// candidate's onset; the key is read at that chord's start.
//
//   SpacingChecked             — the chord is degree-tagged and the plan
//                                enables the Validator's upper-voice spacing
//                                rule (enforce_chordal_upper_voice_spacing),
//                                so the spacing check runs on this sonority.
//   ModulationCommitted        — the key in force (keyAt) differs from the
//                                home key, and the candidate's pitch class is
//                                diatonic in that key (harmonic minor for a
//                                minor key). Absent before the first
//                                modulation, after a return home, and on
//                                chromatic pitch classes.
//   SecondaryDominantResolved  — the chord immediately preceding the active
//                                chord in plan.chords has has_secondary_of=
//                                true and secondary_of equal to the active
//                                chord's degree. Degree succession only; the
//                                secondary leading tone's motion is not
//                                inspected.
//   PicardyThird               — the active chord is the final tonic
//                                with is_picardy=true and the candidate
//                                lands on the major third (root + 4).
//   ModalMixture               — the active chord declares is_borrowed=
//                                true (a parallel-mode loan) and the
//                                candidate is a chord tone of that
//                                chord.
void applyP8Bits(RuleIdMask& rules, const HarmonicPlan& plan, const ChordEvent& chord,
                 std::uint8_t pc, bool is_chord_tone);

}  // namespace rule_helpers
}  // namespace bach::composer

#endif  // BACH_COMPOSER_RULE_HELPERS_H
