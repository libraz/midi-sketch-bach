#ifndef BACH_COMPOSER_PROVENANCE_H
#define BACH_COMPOSER_PROVENANCE_H

#include <array>
#include <cstdint>

#include "composer/span.h"
#include "composer/voice_intent.h"

namespace bach::composer {

// Where a note's pitch and duration came from.
//
// Material  = input motif (subject, answer, fixed counterline). Pitches
//             and durations are inputs, not search outputs. CandidateSearch
//             does not enumerate alternatives for Material notes.
// Compose   = chosen by CandidateSearch from the candidate set. Every
//             Compose note is reproducible from (span_id, candidate_score,
//             satisfied_rules).
//
// Ornament  = produced by the opt-in OrnamentPass (composer/ornament_pass.h),
//             a post-Composer pass that subdivides an already-placed note's
//             sustain into a trill / mordent figure. Ornament notes are NOT
//             candidate-search outputs and NOT Material inputs: they are a
//             deterministic decoration of an existing note, so they get their
//             own source rather than being mislabeled Compose (which would
//             subject them to the Compose-only strong-beat-dissonance rule even
//             though their pitches are mode-constrained neighbour tones, not
//             search choices) or Material (which implies a pre-declared input
//             motif). The pass is applied by callers AFTER Composer::run; the
//             core pipeline never emits this source.
//
// No other values are permitted. In particular there is no "Repair" or
// "Snap" source; the composer pipeline does not run post-generation
// pitch-modifying passes. The OrnamentPass is the single sanctioned
// post-generation pass and it only subdivides time, never moves pitch off
// the original note's diatonic neighbourhood.
enum class NoteSource : std::uint8_t {
  Material = 0,
  Compose = 1,
  Ornament = 2,
};

// Bitset over rule IDs. Each bit position is a CandidateSearch rule that
// the chosen candidate satisfies. Provides MUS-ROVER-style interpretable
// rule traces: a downstream analyzer can read this back to explain why
// the candidate was admitted.
//
// Internal mask is already widened to two 64-bit lanes so future rules can use
// bits 64..127 without another representation migration. provenance.json keeps
// the legacy low-64 `satisfied_rules` field until a high bit is actually used.
struct RuleIdMask {
  std::array<std::uint64_t, 2> lanes{};

  constexpr RuleIdMask() = default;
  constexpr RuleIdMask(std::uint64_t low) : lanes{low, 0} {}
  constexpr RuleIdMask(std::uint64_t low, std::uint64_t high) : lanes{low, high} {}

  [[nodiscard]] constexpr std::uint64_t low64() const { return lanes[0]; }
  [[nodiscard]] constexpr std::uint64_t high64() const { return lanes[1]; }
  [[nodiscard]] constexpr bool any() const { return lanes[0] != 0 || lanes[1] != 0; }

  explicit constexpr operator bool() const { return any(); }
};

constexpr RuleIdMask operator|(RuleIdMask lhs, RuleIdMask rhs) {
  return RuleIdMask{lhs.lanes[0] | rhs.lanes[0], lhs.lanes[1] | rhs.lanes[1]};
}

constexpr RuleIdMask operator&(RuleIdMask lhs, RuleIdMask rhs) {
  return RuleIdMask{lhs.lanes[0] & rhs.lanes[0], lhs.lanes[1] & rhs.lanes[1]};
}

constexpr RuleIdMask& operator|=(RuleIdMask& lhs, RuleIdMask rhs) {
  lhs.lanes[0] |= rhs.lanes[0];
  lhs.lanes[1] |= rhs.lanes[1];
  return lhs;
}

constexpr bool operator==(RuleIdMask lhs, RuleIdMask rhs) {
  return lhs.lanes[0] == rhs.lanes[0] && lhs.lanes[1] == rhs.lanes[1];
}

constexpr bool operator!=(RuleIdMask lhs, RuleIdMask rhs) {
  return !(lhs == rhs);
}

constexpr bool operator==(RuleIdMask lhs, std::uint64_t rhs) {
  return lhs == RuleIdMask{rhs};
}

constexpr bool operator==(std::uint64_t lhs, RuleIdMask rhs) {
  return RuleIdMask{lhs} == rhs;
}

constexpr bool operator!=(RuleIdMask lhs, std::uint64_t rhs) {
  return !(lhs == rhs);
}

constexpr bool operator!=(std::uint64_t lhs, RuleIdMask rhs) {
  return !(lhs == rhs);
}

enum RuleBit : std::uint8_t {
  ChordTone = 0,
  StrongBeatConsonance = 1,
  SmallStep = 2,
  ParallelPerfectChecked = 3,
  VoiceCrossingChecked = 4,
  LeapResolutionChecked = 5,
  WeakBeatPassingChecked = 6,
  VerticalConsonanceChecked = 7,
  LeadingToneResolved = 8,
  HiddenParallelChecked = 9,
  CrossRelationChecked = 10,
  CadenceCellCommitted = 11,
  CadenceVoiceLeadingChecked = 12,
  // Suspension + non-chord-tone recognition.
  SuspensionPrepared = 13,
  SuspensionResolved = 14,
  CambiataDetected = 15,
  EchappeeDetected = 16,
  AnticipationDetected = 17,
  NotaCambiataDetected = 18,
  // Episode = motif transform derived.
  EpisodeMotifSourced = 19,
  // Tonal answer + Countersubject.
  TonalAnswerMapped = 20,
  CountersubjectActive = 21,
  // Functional harmony: degree/inversion/doubling/spacing.
  // ChordToneRoman: the candidate's pitch class belongs to the
  //   triad/seventh chord declared by ChordEvent.degree+quality.
  // InversionLabel: the active ChordEvent has has_degree=true and
  //   the bass voice's pitch class matches ChordEvent.inversion's
  //   chord factor (root/third/fifth/seventh).
  // DoublingChecked: the candidate participated in a doubling
  //   verification at its tick (no leading-tone double, no 7th
  //   double); it does not record that the check passed.
  // SpacingChecked: the candidate's chord is degree-tagged and the plan
  //   enables the upper-voice spacing rule, so spacing is verified there.
  ChordToneRoman = 22,
  InversionLabel = 23,
  DoublingChecked = 24,
  SpacingChecked = 25,
  // Modulation / Tonicization / Borrowed chords.
  // ModulationCommitted: the key in force at the candidate's chord is a
  //   non-home key set by a HarmonicPlan::ModulationEvent and its pitch
  //   class is diatonic in that key.
  // SecondaryDominantResolved: the candidate's chord immediately follows
  //   a has_secondary_of=true chord and its degree matches the
  //   secondary_of value (degree succession only).
  // PicardyThird: the candidate is the major third of a final tonic
  //   chord in a minor-mode piece (is_picardy=true on the chord).
  // ModalMixture: the candidate's chord carries is_borrowed=true
  //   (loan from the parallel mode).
  ModulationCommitted = 26,
  SecondaryDominantResolved = 27,
  PicardyThird = 28,
  ModalMixture = 29,
  // Fortspinnung + Sequence + Imitation.
  // FortspinnungSourced: the candidate's pitch and tick came from a
  //   SequenceTemplate replay (not free-search and not Episode replay).
  //   Set by CandidateSearch on every note of a FortspinnungSpan.
  // SequenceStep: the candidate sits at-or-after a SequenceTemplate
  //   step boundary AND its pitch matches the seed motif transposed by
  //   the pattern's step semitone offset.
  // ImitationEntryMatched: the candidate participates in a declared
  //   ImitationEntry (leader voice's first note tick, or follower
  //   voice's first note tick at leader.tick + distance with the
  //   declared interval offset).
  FortspinnungSourced = 30,
  SequenceStep = 31,
  ImitationEntryMatched = 32,
  // Invertible counterpoint at the octave.
  // InvertibleAt8va: the Compose candidate, against the sounding
  //   upper-adjacent voice at this tick, does NOT form a perfect 4th
  //   on a strong beat (a 4th inverts to a 5th under octave inversion),
  //   i.e. the candidate passed the invertibility check. Only set when
  //   placed_notes is available and the pair is an upper-adjacent pair.
  InvertibleAt8va = 33,
  // Fugue development section. Each bit is stamped by CandidateSearch on
  // the verbatim-replayed notes of the matching development carrier intent,
  // so the provenance records that the development device actually shipped
  // (not just that the intent was planned).
  // MiddleEntryCommitted: notes of a MiddleEntryCarrier span (subject
  //   restated in a related key V/vi/IV/ii).
  // StrettoCommitted: notes of a StrettoCarrier span (overlapping
  //   follower entry).
  // PedalCommitted: the held note of a PedalCarrier span (tonic or
  //   dominant pedal point).
  // CodaCommitted: notes of a CodaCarrier span (post-cadence closing
  //   extension).
  // SubjectVariantApplied: notes of a SubjectCarrier{Augmented,
  //   Diminished,Inverted} span (subject under a motif transform).
  MiddleEntryCommitted = 34,
  StrettoCommitted = 35,
  PedalCommitted = 36,
  CodaCommitted = 37,
  SubjectVariantApplied = 38,
  // Rhythm / meter / phrase. Stamped by CandidateSearch on the
  // verbatim-replayed notes of a RhythmCarrier span.
  // AnacrusisActive: notes of an anacrusis (upbeat) rhythm fragment.
  // HemiolaInserted: notes of a hemiola regrouping at a cadence approach.
  // PhrasePeriodicityKept: a carrier note whose onset lands on a declared
  //   phrase start (confirms the 4/8-bar phrase grid).
  // RhythmicMotifRecurrence: notes of a fragment that restates a rhythmic
  //   motif in another voice.
  AnacrusisActive = 39,
  HemiolaInserted = 40,
  PhrasePeriodicityKept = 41,
  RhythmicMotifRecurrence = 42,
  // Texture / instrument / expression. Stamped by the Composer's
  // texture-expression post-pass (composer.cpp), not by CandidateSearch:
  // these are render-time attributes derived from Material::texture_plan,
  // applied to every emitted note after candidate placement and before
  // validation. Each bit records that the corresponding device actually
  // shipped.
  // VoiceRangeKept: the note's pitch lies inside the declared MIDI range
  //   for its voice (Material::texture_plan.voice_ranges). The negative
  //   counterpart is the Validator's voice_range_integrity rule.
  // ManualAssigned: the note's voice has an OrganManual routing
  //   (Material::texture_plan.manual_assignments).
  // ArticulationApplied: a declared touch shortened the note's gate. Two
  //   declarations carry it. Material::texture_plan.articulations is read by
  //   the same post-pass as the bits above. HarnessFixture::articulation_plan
  //   is read one stage later, after final validation, because a piece the
  //   composer assembles is played with a release the counterpoint rules must
  //   not read as a rest.
  // AffektCurveApplied: the note received an Affekt-driven velocity from
  //   the active velocity curve (Material::texture_plan.affekt_curve_active).
  VoiceRangeKept = 43,
  ManualAssigned = 44,
  ArticulationApplied = 45,
  AffektCurveApplied = 46,
  // Solo String Flow (BWV1007). Stamped by CandidateSearch on every
  // ArpeggioFlow carrier note.
  // ArpeggioFlowActive: the note belongs to a broken-chord arpeggio replayed
  //   from Material::arpeggio_template (the negative counterpart is the
  //   Validator's arpeggio_no_parallel_perfect rule).
  // ImplicitVoiceTracked: the note's positional implicit-voice membership
  //   (bass / inner / top stream within its arpeggio cell) is established, so
  //   the Validator's implicit_voice_counterpoint rule covers it.
  ArpeggioFlowActive = 47,
  ImplicitVoiceTracked = 48,
  // Solo String Arch (BWV1004 Chaconne). Stamped by CandidateSearch on
  // the verbatim-replayed carrier notes.
  // GroundBassReplayed: a note of a GroundCarrier span (one statement of the
  //   immutable ground bass; the negative counterpart is the Validator's
  //   ground_bass_immutable rule).
  // VariationRoleApplied: a note of a VariationCarrier span (it belongs to a
  //   variation that carries a VariationRole).
  // TextureDensityShift: the first note of a variation whose density tier
  //   differs from the immediately preceding variation (confirms the
  //   texture-density progression across variations actually shipped).
  GroundBassReplayed = 49,
  VariationRoleApplied = 50,
  TextureDensityShift = 51,
  // Organ Prelude (free sectional form). Stamped by CandidateSearch on
  // FigurationCarrier notes.
  // FigurationCommitted: a note of a figuration section (fast broken-chord /
  //   scale run); negative counterpart is the Validator's
  //   figuration_harmonic_consistency rule.
  // CadenzaApplied: a note of a section flagged is_cadenza (free figuration
  //   before the final cadence).
  // PedalPreparation: a note of a section flagged is_pedal_prep (a sustained
  //   dominant pedal preparing the following fugue).
  FigurationCommitted = 52,
  CadenzaApplied = 53,
  PedalPreparation = 54,
  // Organ Toccata (4 archetypes). Stamped by CandidateSearch on
  // ToccataCarrier notes.
  // ToccataArchetypeApplied: a note of a toccata section (one of the 4
  //   archetypes Dramaticus/Perpetuus/Concertato/Sectionalis).
  // SectionTransition: the first note of a section whose archetype-driven
  //   section block changes (confirms the sectional layout shipped); negative
  //   counterpart context is the Validator's toccata_archetype_compatible rule.
  ToccataArchetypeApplied = 55,
  SectionTransition = 56,
  // Organ Chorale Prelude. Stamped by CandidateSearch on
  // CantusFirmusCarrier notes.
  // CantusFirmusReplayed: a note of the cantus firmus carrier (the fixed
  //   chorale tune); negative counterpart is cantus_firmus_immutable.
  // CFEmbellishmentApplied: the CF carrier replayed an embellished (ornamented)
  //   cantus firmus rather than the plain skeleton.
  CantusFirmusReplayed = 57,
  CFEmbellishmentApplied = 58,
  // Organ Passacaglia. Stamped by CandidateSearch.
  // PassacagliaGroundReplayed: a note of the immutable 8-bar passacaglia ground
  //   (negative counterpart: passacaglia_ground_immutable).
  // VariationApplied: a note of a passacaglia variation block.
  // ClimaxPlaced: a note of a variation block flagged is_climax (the densest
  //   design block, placed mid- and end-piece).
  PassacagliaGroundReplayed = 59,
  VariationApplied = 60,
  ClimaxPlaced = 61,
  // Organ Trio Sonata. Stamped by CandidateSearch on every note of a
  // TrioVoiceCarrier span.
  // TrioVoiceIndependent: a note of one of the (up to three) independent trio
  //   voices. The Validator's voice_independence_threshold rule collects every
  //   note carrying this bit, groups them by voice, and soft-fails (MusicalFail)
  //   when the pairwise voice-independence score falls below 0.6.
  TrioVoiceIndependent = 62,
  // Organ Fantasia. Stamped by CandidateSearch on every note of a
  // FantasiaCarrier span.
  // FantasiaSectionContrast: a note of one of the (>= 2) contrasting fantasia
  //   sections. The Validator's section_contrast_required rule collects every
  //   note carrying this bit, groups them into sections by window, and soft-fails
  //   (MusicalFail) when any pair of ADJACENT sections is not sufficiently
  //   contrasting (near-identical note density AND mean register).
  FantasiaSectionContrast = 63,
  // First high-lane bit (lives in RuleIdMask lane 1, exported through the
  // optional satisfied_rules_high JSON field). Stamped by CandidateSearch on
  // every CountersubjectCarrier note (an identity bit, mirroring the
  // CountersubjectActive marker).
  // CountersubjectInvertible: the note belongs to a countersubject line. It marks
  //   identity only and does not certify invertibility. The Validator's
  //   countersubject_invertible rule reads these notes, pairs the countersubject
  //   voice against any overlapping SubjectCarrier / AnswerCarrier voice, and
  //   records one informational, non-gating whole-piece observation when any
  //   strong-beat interval between them is a perfect fifth (which inverts to a
  //   fourth).
  CountersubjectInvertible = 64,
  GoldbergBassReplayed = 65,
  GoldbergVariationRealized = 66,
  GoldbergInnerVoiceRealized = 67,
  // Post-composition ornament expansion is bound to the authored carrier
  // note recorded below.  FinalScore validation accepts the idiomatic
  // neighbour figure only when this bit and the declaration agree.
  OrnamentRealized = 68,
  // A figuration bar downbeat whose harmonic anchor could not be a chord tone.
  // The figuration line is the only voice held to a bar-head chord tone, while
  // the theme entries sounding against it walk freely through non-chord tones,
  // so the two constraints can close on each other: every triad tone in the
  // voice band is at once dissonant against a sounding theme tone, outside the
  // voice-order window, or tied into a perfect parallel. The builder proves that
  // exhaustion by scanning the whole band before it takes the nearest free
  // diatonic tone instead, and stamps this bit on the tone it took. It is that
  // proof -- not a general licence -- that exempts the note from the Validator's
  // figuration_harmonic_consistency rule.
  FigurationAnchorRelaxed = 69,
  // A figuration bar downbeat set off the chord by choice: the chord tone at hand
  // would have struck a second, seventh or tritone with the struck lowest tone in
  // a sound no seventh chord holds, and the line took a clean scale tone instead.
  // Exempt from figuration_harmonic_consistency like the bit above, which keeps
  // its own meaning: there no chord tone was playable at all. Where that tone repeats
  // the one before the bar, the bit is on the joined note sounding through the bar
  // line. A later pass may still move such a tone, back onto the chord included, or
  // hold a suspension over it; the bit stays on the note sounding there.
  FigurationAnchorOffChord = 70,
};

constexpr RuleIdMask ruleBitMask(int bit) {
  return bit < 64 ? RuleIdMask{std::uint64_t{1} << bit, 0}
                  : RuleIdMask{0, std::uint64_t{1} << (bit - 64)};
}

constexpr RuleIdMask ruleBitMask(RuleBit bit) {
  return ruleBitMask(static_cast<int>(bit));
}

// Per-note provenance record.
//
// Invariant: every NoteEvent emitted by Renderer carries one
// NoteProvenance. provenance.json is built from this collection.
// generated.json (the evaluation export) excludes these fields.
struct NoteProvenance {
  SpanId span_id = kInvalidSpanId;
  // Invariant ("roles are const"): copied from the owning Span::intent at
  // note emission and never mutated downstream. Non-const only so
  // NoteProvenance stays an aggregate; enforcing const would ripple into
  // aggregate initialisers and is out of scope.
  VoiceIntent voice_intent = VoiceIntent::FillerGap;
  float candidate_score = 0.0f;
  // Corpus-probability melodic score used by the corpus-statistics scorer.
  // Retained as "shadow" in JSON/provenance so downstream analyzers can audit
  // the scorer without affecting committed pitches.
  //
  // Meaningful only for source == Compose: Material/Ornament notes never run
  // the candidate scorer, so these three fields stay at their defaults for them
  // and emitProvenanceJson() omits the JSON keys entirely (a present shadow_*
  // field therefore means "this note was scored").
  float shadow_score = 0.0f;
  // Pitch the corpus-statistics scorer would choose from the admissible
  // candidate set. For a Compose note under normal generation this should match
  // the emitted pitch (a mismatch is the scorer-disagreed diagnostic).
  std::uint8_t shadow_winning_pitch = 0;
  // Same shadow winner with the interval-Markov term disabled, used to isolate
  // the interval-Markov term's effect on selection.
  std::uint8_t shadow_winning_pitch_without_markov = 0;
  NoteSource source = NoteSource::Compose;
  // Independent authored-note declaration for fixed carriers.  It is copied
  // before any ornament pass and deliberately remains unchanged when that
  // carrier is subdivided.  FinalScore validation therefore has a trusted,
  // index-parallel context against which it can reject mutated carrier pitches
  // and malformed ornament expansions instead of exempting notes by source.
  bool has_authored_note = false;
  Tick authored_start_tick = 0;
  Tick authored_duration = 0;
  std::uint8_t authored_pitch = 0;
  RuleIdMask satisfied_rules = 0;
  std::uint16_t rejected_alternatives = 0;
};

}  // namespace bach::composer

#endif  // BACH_COMPOSER_PROVENANCE_H
