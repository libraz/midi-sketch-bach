#include "composer/ornament_pass.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <iterator>
#include <optional>
#include <vector>

#include "composer/arrival_relief.h"
#include "composer/character_profile.h"
#include "composer/expression_events.h"
#include "composer/form_director.h"
#include "composer/renderer.h"
#include "composer/rule_helpers.h"
#include "composer/suspension_declaration.h"
#include "composer/texture_helpers.h"
#include "composer/validator.h"
#include "core/instrument_program.h"
#include "core/pitch_utils.h"

namespace bach::composer {

// Deterministic cadence-choice hash keyed by (seed, bar, voice). Pure: no RNG.
// Generic note placement folds the onset into a second mix below.
std::uint64_t placementHash(std::uint32_t seed, int bar, VoiceId voice) {
  std::uint64_t x = (static_cast<std::uint64_t>(seed) << 32) ^
                    (static_cast<std::uint64_t>(static_cast<std::uint32_t>(bar)) << 8) ^
                    static_cast<std::uint64_t>(voice);
  x += 0x9E3779B97F4A7C15ull;
  x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
  x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
  return x ^ (x >> 31);
}

std::uint64_t notePlacementHash(std::uint32_t seed, int bar, VoiceId voice, Tick onset) {
  const std::uint64_t base = placementHash(seed, bar, voice);
  std::uint64_t x = base ^ (static_cast<std::uint64_t>(onset) * 0xD6E8FEB86659FD93ull);
  x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
  x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
  return x ^ (x >> 31);
}

// Whether a long cadence trill on (seed, bar, voice) opens with the
// von-unten doppelt-cadence (its lower turn note) rather than the appuy
// (upper-neighbour) opening. Pure; the single source of that choice.
bool cadenceTrillOpensVonUnten(std::uint32_t seed, int bar, VoiceId voice) {
  return ((placementHash(seed, bar, voice) >> 1) & 1ull) != 0ull;
}

namespace {

using detail::Mode;

constexpr Tick kQuarter = duration::kQuarterNote;  // 480
constexpr Tick kHalf = duration::kHalfNote;        // 960
constexpr Tick kEighth = duration::kEighthNote;    // 240
constexpr int kMidiMin = 0;
constexpr int kMidiMax = 127;
constexpr int kMinorSeventh = 10;
constexpr int kMajorSeventh = 11;

// Auxiliary tones are the next letter above or below the main note in the key
// as spelled at the note (detail::spellScale): the local key and its chord when
// a plan is supplied, the home key without one. A cadence context spells the
// local dominant, so the tonic's lower auxiliary is the leading tone and the
// leading tone's is the raised 6th.
struct AuxiliarySpelling {
  int tonic_pc = 0;
  Mode mode = Mode::Major;
  detail::PcMask chord_pcs = 0;
};

AuxiliarySpelling auxiliarySpellingAt(Mode mode, bool cadence_context, const HarmonicPlan* plan,
                                      Tick tick) {
  AuxiliarySpelling spelling;
  spelling.mode = mode;
  if (plan != nullptr) {
    const rule_helpers::KeyContext key = rule_helpers::keyAt(*plan, tick);
    spelling.tonic_pc = key.tonic_pc;
    spelling.mode = key.is_minor ? Mode::Minor : Mode::Major;
    spelling.chord_pcs = rule_helpers::chordPcsAt(*plan, tick);
  }
  if (cadence_context) {
    const detail::ChordSpec dominant{static_cast<std::uint8_t>((spelling.tonic_pc + 7) % 12),
                                     false};
    spelling.chord_pcs =
        static_cast<detail::PcMask>(spelling.chord_pcs | detail::chordPcMask(dominant));
  }
  return spelling;
}

// One letter away from `pitch` in `direction`, or -1 when it leaves the MIDI
// range or is wider than a whole tone (an augmented second is no auxiliary).
int auxiliaryStep(int pitch, int direction, const AuxiliarySpelling& spelling) {
  const int cand = detail::spelledScaleStep(pitch, direction, spelling.tonic_pc, spelling.mode,
                                            spelling.chord_pcs);
  if (cand < kMidiMin || cand > kMidiMax || std::abs(cand - pitch) > 2)
    return -1;
  return cand;
}

// Diatonic upper neighbour of `pitch`. Returns -1 when no in-range neighbour
// exists.
int upperNeighbour(int pitch, Mode mode, const HarmonicPlan* plan, Tick tick) {
  return auxiliaryStep(pitch, 1, auxiliarySpellingAt(mode, /*cadence_context=*/false, plan, tick));
}

// Diatonic lower neighbour of `pitch`. `cadence_context` spells it over the
// local dominant (see auxiliarySpellingAt). Returns -1 when no in-range
// neighbour exists.
int lowerNeighbour(int pitch, Mode mode, bool cadence_context, const HarmonicPlan* plan,
                   Tick tick) {
  return auxiliaryStep(pitch, -1, auxiliarySpellingAt(mode, cadence_context, plan, tick));
}

// Whether `auxiliary` and `onward` are the letter above `pitch` in two inflections, one a semitone
// off it and the other a whole tone. A semitone above can also be the letter of `pitch` itself,
// raised, so the letter is read in `key`.
bool isOtherUpperInflection(int auxiliary, int onward, int pitch, const KeyContext& key) {
  return onward >= 0 && auxiliary > pitch && (auxiliary - pitch) * (onward - pitch) == 2 &&
         rule_helpers::isCrossRelationPc(static_cast<std::uint8_t>(auxiliary % 12),
                                         static_cast<std::uint8_t>(onward % 12), key.tonic_pc,
                                         key.is_minor);
}

// A ready-to-emit ornament expansion: the sub-notes that replace one candidate
// over its original [start, start+dur) span. Empty when the note could not be
// ornamented (caller then keeps the original note untouched).
struct Expansion {
  std::vector<NoteEvent> notes;
};

// How a trill opens. Baroque trills start on the upper auxiliary; the long
// (>= half note) forms additionally take one of the Explication's compound
// openings before the alternation.
enum class TrillOnset : std::uint8_t {
  UpperStart,  // plain short trill: upper/main alternation from the upper tone.
  Appuy,       // held upper appoggiatura (the 4-3 suspension over V), then alternation.
  VonUnten,    // doppelt-cadence: two-note prefix from below (lower -> main), then alternation.
  MainStart,   // main/upper alternation from the main tone.
};

// Build a trill expansion over [base.start, base.start+base.duration). The
// alternation starts on the upper auxiliary (Baroque standard; at a cadence
// the upper tone is the suspension over the dominant) and ends with a
// lower-neighbour Nachschlag pair before the final main tone. Appuy opens with
// a single held upper-neighbour note (max(span/4, eighth), capped at a half
// note); VonUnten opens with a lower -> main two-note prefix; MainStart takes
// the main tone first and strikes it again where the appuy would end, so the
// upper tone does not come in with a bass that moves there. The sub-note
// durations sum exactly to base.duration (the final tone absorbs the
// remainder), so total time is preserved.
Expansion buildTrill(const NoteEvent& base, int upper, int lower, Tick sub, TrillOnset onset) {
  Expansion exp;
  const Tick span_end = base.start_tick + base.duration;

  std::vector<NoteEvent> figure;
  Tick cursor = base.start_tick;
  const auto push = [&](int pitch, Tick dur) {
    NoteEvent note = base;
    note.start_tick = cursor;
    note.duration = dur;
    note.pitch = static_cast<std::uint8_t>(pitch);
    note.source = BachNoteSource::Ornament;
    figure.push_back(note);
    cursor += dur;
  };

  // Opening prefix.
  bool next_is_upper = true;  // the alternation proper starts on the upper tone.
  const Tick appuy = std::min(std::max(base.duration / 4, kEighth), kHalf);
  if (onset == TrillOnset::MainStart) {
    push(base.pitch, appuy / sub % 2 == 0 ? sub : 2 * sub);
  } else if (onset == TrillOnset::Appuy) {
    push(upper, appuy);
    next_is_upper = false;  // the held upper tone already sounded; continue on main.
  } else if (onset == TrillOnset::VonUnten) {
    push(lower, sub);
    push(base.pitch, sub);
  }
  const std::size_t prefix = figure.size();

  // Alternation slots; the last two are re-pitched into the Nachschlag below.
  while (cursor + sub <= span_end) {
    push(next_is_upper ? upper : base.pitch, sub);
    next_is_upper = !next_is_upper;
  }
  // Need at least upper + main + Nachschlag-lower + main to be a trill.
  if (figure.size() - prefix < 4)
    return exp;  // caller keeps the original note.
  // The Nachschlag turns from the main tone: drop a slot when the alternation
  // would reach it from the upper one; the final tone absorbs the time.
  if (figure[figure.size() - 3].pitch != base.pitch)
    figure.pop_back();

  // Nachschlag: penultimate slot becomes the lower neighbour, last slot the
  // resolved main tone.
  figure[figure.size() - 2].pitch = static_cast<std::uint8_t>(lower);
  figure[figure.size() - 1].pitch = base.pitch;

  // Absorb any rounding remainder into the final tone so the span is covered
  // exactly without changing total duration.
  figure.back().duration = span_end - figure.back().start_tick;

  exp.notes = std::move(figure);
  return exp;
}

// Build an appoggiatura expansion: the accented neighbour leans on the beat
// for half the note's value (two thirds when the value is dotted -- the
// Explication's dotted-note rule), then resolves into the main tone for the
// remainder. The caller supplies the neighbour; the descending resolution
// from the upper neighbour (accent fallend) is the default form.
Expansion buildAppoggiatura(const NoteEvent& base, int neighbour) {
  Expansion exp;
  constexpr Tick kDottedEighth = duration::kEighthNote * 3 / 2;
  const bool dotted = (base.duration % kDottedEighth) == 0;
  const Tick lean = dotted ? base.duration * 2 / 3 : base.duration / 2;
  if (lean == 0 || lean >= base.duration)
    return exp;

  NoteEvent first = base;
  first.duration = lean;
  first.pitch = static_cast<std::uint8_t>(neighbour);
  first.source = BachNoteSource::Ornament;

  NoteEvent second = base;
  second.start_tick = base.start_tick + lean;
  second.duration = base.duration - lean;
  second.source = BachNoteSource::Ornament;

  exp.notes = {first, second};
  return exp;
}

// Build a turn expansion (gruppetto): upper - main - lower in 32nds, then the
// main tone holds the remainder of the span. Total duration is preserved.
Expansion buildTurn(const NoteEvent& base, int upper, int lower) {
  Expansion exp;
  const Tick sub = duration::kThirtySecondNote;
  if (base.duration < 4 * sub)
    return exp;  // the held tail must remain the longest tone.

  Tick cursor = base.start_tick;
  const auto push = [&](int pitch, Tick dur) {
    NoteEvent note = base;
    note.start_tick = cursor;
    note.duration = dur;
    note.pitch = static_cast<std::uint8_t>(pitch);
    note.source = BachNoteSource::Ornament;
    exp.notes.push_back(note);
    cursor += dur;
  };
  push(upper, sub);
  push(base.pitch, sub);
  push(lower, sub);
  push(base.pitch, base.duration - 3 * sub);
  return exp;
}

// Build a slide expansion (Schleifer): two rising 32nds from the diatonic
// third below (two steps below, then one step below), then the held main
// tone -- the figure fills the gap a rising leap left open underneath the
// arrival tone. Total duration is preserved.
Expansion buildSlide(const NoteEvent& base, Mode mode, const HarmonicPlan* plan) {
  Expansion exp;
  const Tick sub = duration::kThirtySecondNote;
  if (base.duration < 4 * sub)
    return exp;
  const int below1 =
      lowerNeighbour(base.pitch, mode, /*cadence_context=*/false, plan, base.start_tick);
  const int below2 =
      below1 >= 0 ? lowerNeighbour(below1, mode, /*cadence_context=*/false, plan, base.start_tick)
                  : -1;
  if (below2 < 0)
    return exp;

  Tick cursor = base.start_tick;
  const auto push = [&](int pitch, Tick dur) {
    NoteEvent note = base;
    note.start_tick = cursor;
    note.duration = dur;
    note.pitch = static_cast<std::uint8_t>(pitch);
    note.source = BachNoteSource::Ornament;
    exp.notes.push_back(note);
    cursor += dur;
  };
  push(below2, sub);
  push(below1, sub);
  push(base.pitch, base.duration - 2 * sub);
  return exp;
}

// Build a mordent expansion: main (short) -> lower neighbour (short) -> main
// (remainder). Sub-note durations sum exactly to base.duration. The short
// tones never go below a 32nd (60 ticks): an eighth-note mordent is played
// 32nd-32nd-16th, not with 64th flickers.
Expansion buildMordent(const NoteEvent& base, int lower) {
  Expansion exp;
  const Tick span_end = base.start_tick + base.duration;
  const Tick short_dur = std::max(base.duration / 8, duration::kThirtySecondNote);
  if (short_dur == 0 || 2 * short_dur >= base.duration)
    return exp;  // too short to subdivide meaningfully.

  NoteEvent first = base;
  first.duration = short_dur;
  first.source = BachNoteSource::Ornament;
  first.pitch = base.pitch;

  NoteEvent second = base;
  second.start_tick = base.start_tick + short_dur;
  second.duration = short_dur;
  second.source = BachNoteSource::Ornament;
  second.pitch = static_cast<std::uint8_t>(lower);

  NoteEvent third = base;
  third.start_tick = base.start_tick + 2 * short_dur;
  third.duration = span_end - third.start_tick;
  third.source = BachNoteSource::Ornament;
  third.pitch = base.pitch;

  exp.notes = {first, second, third};
  return exp;
}

// The written texture as the clean-bass, top-line and crossing guards read it, voices ranked
// top first.
struct WrittenTexture {
  ThemeToneRegistry tones;
  VoiceId num_voices = 0;
};

// Lowest pitch sounding at `tick`, or 256 when nothing sounds.
int lowestSoundingPitch(const WrittenTexture& written, Tick tick) {
  int lowest = -1;
  int highest = -1;
  written.tones.pitchRangeAt(tick, 0, written.num_voices, lowest, highest);
  return lowest < 0 ? 256 : lowest;
}

// Lowest concurrent pitch in a higher-ranked voice, or 256 when none sounds.
// Ornament tones in a lower voice must stay strictly below it even when the two
// base notes are already close; selecting the ceiling by the candidate's current
// pitch misses exactly the case where a lower neighbour reaches or crosses a
// higher voice.
int nextHigherVoiceCeiling(const WrittenTexture& written, VoiceId ref_voice, Tick tick) {
  int lowest = -1;
  int highest = -1;
  written.tones.pitchRangeAt(tick, 0, ref_voice, lowest, highest);
  return lowest < 0 ? 256 : lowest;
}

// Highest concurrent pitch in a lower-ranked voice, or -1 when none sounds.
// Ornament tones in a higher voice must stay strictly above it even when both
// base notes initially share a pitch; otherwise a lower-neighbour turn can
// create a new crossing.
int nextLowerVoiceFloor(const WrittenTexture& written, VoiceId ref_voice, Tick tick) {
  int lowest = -1;
  int highest = -1;
  written.tones.pitchRangeAt(tick, static_cast<VoiceId>(ref_voice + 1), written.num_voices, lowest,
                             highest);
  return highest;
}

// Highest pitch sounding at `tick` in any voice other than `voice`, or -1 when
// no other voice sounds. Used to keep the cadence ornament on the TOP line only:
// two voices trilling the final cadence simultaneously clash at the alternation
// level.
int highestOtherSoundingPitch(const WrittenTexture& written, VoiceId voice, Tick tick) {
  int lowest = -1;
  int highest = -1;
  written.tones.pitchRangeAt(tick, 0, voice, lowest, highest);
  return std::max(highest, nextLowerVoiceFloor(written, voice, tick));
}

bool isExempt(const std::vector<VoiceId>& exempt, VoiceId voice) {
  return std::find(exempt.begin(), exempt.end(), voice) != exempt.end();
}

// Latest tick reached by any note (start + duration), i.e. the piece length.
Tick longestEnd(const std::vector<NoteEvent>& notes) {
  Tick last = 0;
  for (const auto& note : notes) {
    const Tick end = note.start_tick + note.duration;
    if (end > last)
      last = end;
  }
  return last;
}

std::vector<VoiceId> voicesForIntent(const VoicePlan& plan,
                                     std::initializer_list<VoiceIntent> intents) {
  std::vector<VoiceId> voices;
  for (const auto& span : plan.spans) {
    for (const auto intent : intents) {
      if (span.intent == intent) {
        voices.push_back(span.voice);
        break;
      }
    }
  }
  std::sort(voices.begin(), voices.end());
  voices.erase(std::unique(voices.begin(), voices.end()), voices.end());
  return voices;
}

}  // namespace

void resolveFixtureOrnamentContext(const HarnessFixture& fixture, FormType form,
                                   std::uint32_t total_ticks, OrnamentParams* params) {
  if (params == nullptr)
    return;
  const Tick ticks_per_bar = fixture.harmony.ticksPerBar();
  params->ticks_per_bar = ticks_per_bar;
  params->ts_numerator = fixture.harmony.ts_numerator;
  params->meter_profile = fixture.harmony.meter_profile;
  params->harmonic_plan = &fixture.harmony;
  params->pedal_points = &fixture.material.pedal_points;
  params->exempt_voices = voicesForIntent(
      fixture.voice_plan, {VoiceIntent::GroundCarrier, VoiceIntent::PassacagliaGround,
                           VoiceIntent::GoldbergBassCarrier});
  params->skeleton_exempt_voices =
      voicesForIntent(fixture.voice_plan, {VoiceIntent::CantusFirmusCarrier});
  params->aria_end_tick = form == FormType::GoldbergVariations ? 4 * ticks_per_bar : 0;
  params->section_cadence_ticks = fixture.section_cadence_ticks;
  params->tonic_arrival_ticks = fixture.tonic_arrival_ticks;
  params->aimed_trill_ticks = fixture.aimed_trill_ticks;
  // The window sits on the tick the registration peaks at, so the decoration and
  // the dynamic summit coincide.
  const bool declared = fixture.climax_end_tick > fixture.climax_start_tick;
  const std::uint16_t bars =
      ticks_per_bar > 0
          ? static_cast<std::uint16_t>((total_ticks + ticks_per_bar - 1) / ticks_per_bar)
          : 0;
  const Tick climax_tick =
      macroArcClimaxTick(macroArcCycleCount(bars, formSpec(form).snap_bars), ticks_per_bar,
                         total_ticks, declared ? fixture.climax_start_tick : 0);
  if (declared) {
    params->climax_start_tick = climax_tick;
    params->climax_end_tick = climax_tick + (fixture.climax_end_tick - fixture.climax_start_tick);
  } else {
    params->climax_start_tick = climax_tick > ticks_per_bar ? climax_tick - ticks_per_bar : 0;
    params->climax_end_tick = climax_tick + ticks_per_bar;
  }
}

std::uint8_t effectiveOrnamentDensity(SubjectCharacter character, InstrumentType instrument) {
  int density = detail::characterProfile(character).ornament_density;
  switch (instrument) {
    case InstrumentType::Harpsichord:
      density += 1;
      break;
    case InstrumentType::Violin:
    case InstrumentType::Cello:
    case InstrumentType::Guitar:
      density -= 1;
      break;
    case InstrumentType::Organ:
    case InstrumentType::Piano:
      break;
  }
  if (density < 0)
    density = 0;
  if (density > 2)
    density = 2;
  return static_cast<std::uint8_t>(density);
}

void applyOrnamentPass(ComposeResult& result, const OrnamentParams& params,
                       const std::vector<SuspensionPattern>& declared_suspensions) {
  if (result.notes.empty())
    return;
  if (result.notes.size() != result.provenance.size())
    return;  // index-parallel invariant broken upstream; refuse to corrupt it.
  // Ornament sub-notes mean this pass already ran. Every site is chosen against
  // the plain texture, so a second run returns the result unchanged instead of
  // judging candidates against its own figures.
  for (std::size_t idx = 0; idx < result.notes.size(); ++idx) {
    if (result.notes[idx].source == BachNoteSource::Ornament ||
        result.provenance[idx].source == NoteSource::Ornament)
      return;
  }

  const Tick tpb = params.ticks_per_bar > 0 ? params.ticks_per_bar : kTicksPerBar;
  const std::uint8_t beats_per_bar = params.ts_numerator == 0 ? 4 : params.ts_numerator;
  const Tick beat_ticks = tpb / beats_per_bar;
  const std::uint8_t density = effectiveOrnamentDensity(params.character, params.instrument);
  // A figure may not rise past the instrument's top read back through the key and the
  // whole-octave shift, a rule whose domain is a shift that fits: where none fits,
  // placement moves bars not chosen yet, so the composed top holds.
  const int compass_top = static_cast<int>(pitchRangeFor(params.instrument).high);
  const std::optional<int> fitting_shift =
      fittingOutputOctaveShift(result.notes, params.tonic, params.instrument);
  const int ornament_pitch_ceiling =
      fitting_shift ? compass_top - keyTranspositionSemitones(params.tonic) - *fitting_shift
                    : compass_top;
  const int total_bars = static_cast<int>((longestEnd(result.notes) + tpb - 1) / tpb);

  // The cadence window is the last two bars; the penultimate bar's cadential
  // landing (see cadence_landing below) takes the priority cadence trill.
  const int cadence_window_start_bar = total_bars >= 2 ? total_bars - 2 : 0;

  // Interior section-cadence bars: each entry of section_cadence_ticks names
  // the bar that closes an inner section (a fugue exposition, a toccata's
  // free section). These bars behave like the final cadence -- a mandatory
  // top-line-only trill on the bar's landing -- at lower intensity (short trill).
  // Bars at or past the final cadence window are dropped: the final window's
  // long cadential trill wins.
  std::vector<int> section_cadence_bars;
  section_cadence_bars.reserve(params.section_cadence_ticks.size());
  for (const Tick tick : params.section_cadence_ticks) {
    const int bar = static_cast<int>(tick / tpb);
    if (bar < cadence_window_start_bar) {
      section_cadence_bars.push_back(bar);
    }
  }
  std::sort(section_cadence_bars.begin(), section_cadence_bars.end());
  std::vector<Tick> declared_cadence_ticks;
  if (params.harmonic_plan != nullptr) {
    declared_cadence_ticks.reserve(params.harmonic_plan->cadences.size());
    for (const CadenceEvent& cadence : params.harmonic_plan->cadences)
      declared_cadence_ticks.push_back(cadence.tick);
    std::sort(declared_cadence_ticks.begin(), declared_cadence_ticks.end());
  }

  // The designed mid-piece sub-cadence: the 4-bar phrase boundary nearest the
  // piece midpoint. Like the final cadence it bypasses the placement gate (a
  // design value, not a probabilistic site), so every character -- including
  // density 0 -- decorates at least one mid-piece phrase boundary whenever an
  // eligible note sounds there.
  const int mid_boundary_bar = total_bars >= 8 ? ((total_bars / 2) / 4) * 4 - 1 : -1;

  // Trill pacing follows tempo: 32nds at a moderate tempo, 16ths above 100 bpm
  // so the alternation never exceeds a playable rate. Mordents use a short
  // fraction of the note (handled in buildMordent).
  const Tick trill_sub = params.bpm <= 100 ? duration::kThirtySecondNote : duration::kSixteenthNote;

  // Final-note protection: the last attack of every voice is the resolution
  // tone and must sound plain, so it is never an ornament candidate.
  std::array<Tick, 256> last_onset{};
  for (const auto& note : result.notes) {
    if (note.start_tick > last_onset[note.voice])
      last_onset[note.voice] = note.start_tick;
  }

  // A single-voice piece (the solo cello line) has no bass to keep clean: the
  // clean-bass guard below only applies when at least two voices sound.
  bool multi_voice = false;
  for (const auto& note : result.notes) {
    if (note.voice != result.notes.front().voice) {
      multi_voice = true;
      break;
    }
  }

  WrittenTexture written;
  for (const NoteEvent& note : result.notes) {
    written.tones.record(note.start_tick, note.voice, static_cast<int>(note.pitch), note.duration);
    written.num_voices = std::max(written.num_voices, static_cast<VoiceId>(note.voice + 1));
  }

  // Per-note previous attack in the same voice (pitch and duration), resolved
  // in onset order. The melodic approach selects the ornament site: a falling
  // third leaves a gap the appoggiatura fills, a stepwise descent carries the
  // port-de-voix repetition, a rising leap invites the slide underneath the
  // arrival, and a tone longer than its predecessor stands isolated (turn).
  std::vector<int> prev_pitch_in_voice(result.notes.size(), -1);
  std::vector<Tick> prev_dur_in_voice(result.notes.size(), 0);
  // The written tone the same voice strikes as this one ends, or -1.
  std::vector<int> onward_in_voice(result.notes.size(), -1);
  {
    std::vector<std::size_t> order(result.notes.size());
    for (std::size_t i = 0; i < order.size(); ++i)
      order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
      return result.notes[a].start_tick < result.notes[b].start_tick;
    });
    std::array<int, 256> last_in_voice{};
    last_in_voice.fill(-1);
    for (const std::size_t k : order) {
      const VoiceId v = result.notes[k].voice;
      if (last_in_voice[v] >= 0) {
        const NoteEvent& prev = result.notes[static_cast<std::size_t>(last_in_voice[v])];
        prev_pitch_in_voice[k] = static_cast<int>(prev.pitch);
        prev_dur_in_voice[k] = prev.duration;
        if (result.notes[k].start_tick <= prev.start_tick + prev.duration)
          onward_in_voice[static_cast<std::size_t>(last_in_voice[v])] =
              static_cast<int>(result.notes[k].pitch);
      }
      last_in_voice[v] = static_cast<int>(k);
    }
  }

  // Note-level eligibility, independent of the site grammar.
  const auto decorable = [&](std::size_t idx) {
    const NoteEvent& note = result.notes[idx];
    const NoteProvenance& prov = result.provenance[idx];
    // Severe keeps the whole cantus firmus plain (the Orgelbuechlein subtype).
    const bool skeleton_plain = isExempt(params.skeleton_exempt_voices, note.voice) &&
                                params.character == SubjectCharacter::Severe;
    const bool cadence_resolution = std::binary_search(
        declared_cadence_ticks.begin(), declared_cadence_ticks.end(), note.start_tick);
    // A subject statement is the one line the ear is asked to match against
    // itself, and the grammar would decorate each entry differently. The intent
    // is read per span because the subject travels through every voice. Middle
    // entries stay decorable: they are where a fugue varies its material.
    const bool subject_statement = prov.voice_intent == VoiceIntent::SubjectCarrier ||
                                   prov.voice_intent == VoiceIntent::AnswerCarrier ||
                                   prov.voice_intent == VoiceIntent::StrettoCarrier ||
                                   prov.voice_intent == VoiceIntent::SubjectCarrierAugmented ||
                                   prov.voice_intent == VoiceIntent::SubjectCarrierDiminished ||
                                   prov.voice_intent == VoiceIntent::SubjectCarrierInverted;
    // A declared suspension's held span and resolution stay plain, whatever span carries them.
    const RuleIdMask suspension_bits =
        ruleBitMask(RuleBit::SuspensionPrepared) | ruleBitMask(RuleBit::SuspensionResolved);
    const bool declared_suspension =
        (prov.satisfied_rules & suspension_bits).any() ||
        isDeclaredSuspensionTone(declared_suspensions, note.voice, note.start_tick);
    // Eighth notes are admitted as mordent candidates at the phrase-boundary
    // sites only; sixteenths and shorter are never ornamented.
    return !declared_suspension && !cadence_resolution && !subject_statement &&
           note.duration >= kEighth && !isExempt(params.exempt_voices, note.voice) &&
           !skeleton_plain && note.start_tick != last_onset[note.voice];
  };

  // The cadential landing of a cadence bar: its longest top-line tone of a
  // quarter or longer, on whichever beat it starts (ties go to the later
  // onset). Never the bass, never a cantus-firmus tone.
  const auto cadence_landing = [&](int bar) {
    std::size_t best = result.notes.size();
    for (std::size_t idx = 0; idx < result.notes.size(); ++idx) {
      const NoteEvent& note = result.notes[idx];
      if (static_cast<int>(note.start_tick / tpb) != bar || note.duration < kQuarter ||
          isExempt(params.skeleton_exempt_voices, note.voice) || !decorable(idx))
        continue;
      if (multi_voice && note.pitch <= lowestSoundingPitch(written, note.start_tick))
        continue;
      if (highestOtherSoundingPitch(written, note.voice, note.start_tick) > note.pitch)
        continue;
      if (best == result.notes.size() || note.duration > result.notes[best].duration ||
          (note.duration == result.notes[best].duration &&
           note.start_tick > result.notes[best].start_tick))
        best = idx;
    }
    return best;
  };
  const std::size_t final_landing =
      total_bars >= 2 ? cadence_landing(total_bars - 2) : result.notes.size();
  std::vector<std::size_t> section_landings;
  for (const int bar : section_cadence_bars) {
    const std::size_t landing = cadence_landing(bar);
    if (landing < result.notes.size())
      section_landings.push_back(landing);
  }
  std::sort(section_landings.begin(), section_landings.end());

  // Build replacement views WITHOUT mutating the live note list until the full
  // plan is assembled (build-then-swap).

  // Ornament windows already committed in this pass: (voice, start, end, base
  // pitch). Two voices alternating ornaments at the SAME time with their base
  // tones a perfect interval apart chain parallel octaves/fifths at the
  // alternation grain (each upper-neighbour strike moves both voices the same
  // direction into the same interval class) -- the dense-ornament characters
  // measured up to four such chains per piece. A candidate whose window
  // overlaps an already-committed ornament in another voice at ic 0/7 stays a
  // plain tone instead; any other interval keeps its ornament (the moving
  // seconds/thirds are ordinary heterophony, not parallels).
  struct OrnamentWindow {
    VoiceId voice;
    Tick start;
    Tick end;
    int base_pitch;
  };
  std::vector<OrnamentWindow> committed_ornaments;
  auto clashes_committed_ornament = [&](const NoteEvent& cand) {
    for (const OrnamentWindow& win : committed_ornaments) {
      if (win.voice == cand.voice)
        continue;
      if (cand.start_tick >= win.end || win.start >= cand.start_tick + cand.duration)
        continue;
      const int ic = std::abs(static_cast<int>(cand.pitch) - win.base_pitch) % 12;
      if (ic == 0 || ic == 7)
        return true;
    }
    return false;
  };

  // Voices present, for the per-voice guards below.
  std::array<bool, 16> voice_present{};
  for (const NoteEvent& n : result.notes) {
    if (n.voice < 16) {
      voice_present[n.voice] = true;
    }
  }

  // The pass's own picture of the texture as it ships, gone when it returns: every
  // tone plain until its figure is admitted.
  ThemeToneRegistry sounding = written.tones;
  const VoiceId num_voices = written.num_voices;

  // Heard-fault guard. A figure replaces the arrival tone the form builder judged
  // and adds tones nothing has judged, so each is read as the shipped counters
  // read it: the step into it against every voice's motion, and the tone itself
  // for a cross relation. A line is heard on across a rest shorter than two bars.
  // Every figure closes on the written tone, asserted where one is admitted, so its
  // departure stays the builder's.
  // A cross relation the written tone forms by being struck again is not read.
  const Tick longest_rest = 2 * tpb;
  std::vector<ConcurrentMotion> motions;
  std::vector<HeardTone> heard_tones;
  const auto forms_cross_relation = [&](const NoteEvent& tone) {
    if (params.harmonic_plan == nullptr)
      return false;
    sounding.tonesHeardAgainst(tone.start_tick, tone.duration, tone.voice, num_voices, heard_tones);
    return formsCrossRelation(static_cast<int>(tone.pitch), heard_tones, *params.harmonic_plan);
  };
  const auto expansion_adds_heard_fault = [&](const Expansion& cand_exp, const NoteEvent& base) {
    motions.assign(
        1, ConcurrentMotion{base.voice,
                            sounding.soundingPitchInVoice(base.voice, base.start_tick - 1), 0});
    sounding.hearAcrossRests(base.start_tick, longest_rest, motions);
    int from = motions.front().prev;
    for (const NoteEvent& tone : cand_exp.notes) {
      const int pitch = static_cast<int>(tone.pitch);
      const bool written_arrival = tone.start_tick == base.start_tick && tone.pitch == base.pitch;
      if (from >= 0 && from != pitch && !written_arrival) {
        sounding.motionsIntoOnset(tone.start_tick, base.voice, num_voices, motions);
        sounding.hearAcrossRests(tone.start_tick, longest_rest, motions);
        if (perfectFaultRank(from, pitch, motions) != 0)
          return true;
      }
      if (tone.pitch != base.pitch && forms_cross_relation(tone))
        return true;
      from = pitch;
    }
    return false;
  };

  // Whether the step into the written tone itself is one of those faults.
  const auto arrives_on_perfect_fault = [&](const NoteEvent& base) {
    motions.assign(
        1, ConcurrentMotion{base.voice,
                            sounding.soundingPitchInVoice(base.voice, base.start_tick - 1), 0});
    sounding.hearAcrossRests(base.start_tick, longest_rest, motions);
    const int from = motions.front().prev;
    const int pitch = static_cast<int>(base.pitch);
    if (from < 0 || from == pitch)
      return false;
    sounding.motionsIntoOnset(base.start_tick, base.voice, num_voices, motions);
    sounding.hearAcrossRests(base.start_tick, longest_rest, motions);
    return perfectFaultRank(from, pitch, motions) != 0;
  };

  // An upper auxiliary takes the inflection its own voice goes on to, unless another voice
  // sounds against it there.
  const auto agreeing_with_onward = [&](int upper, std::size_t idx) {
    NoteEvent tone = result.notes[idx];
    const int onward = onward_in_voice[idx];
    if (params.harmonic_plan == nullptr ||
        !isOtherUpperInflection(upper, onward, tone.pitch,
                                localKeyAt(*params.harmonic_plan, tone.start_tick)))
      return upper;
    tone.pitch = static_cast<std::uint8_t>(onward);
    return forms_cross_relation(tone) ? upper : onward;
  };

  // Whether the voice comes to the first tone of `figure` by an augmented or diminished step.
  const auto opens_by_melodic_fault = [&](const Expansion& figure, std::size_t idx) {
    const int from = prev_pitch_in_voice[idx];
    const Tick onset = result.notes[idx].start_tick;
    return from >= 0 && params.harmonic_plan != nullptr &&
           rule_helpers::isForbiddenMelodicLeap(static_cast<std::uint8_t>(from),
                                                figure.notes.front().pitch, *params.harmonic_plan,
                                                onset - prev_dur_in_voice[idx], onset);
  };

  // Whether `figure` opens on an auxiliary the voice reaches by a seventh with the written tone
  // nearer, or by a chromatic semitone up from the same letter.
  const auto written_tone_opens_better = [&](const Expansion& figure, std::size_t idx) {
    const NoteEvent& base = result.notes[idx];
    const int from = prev_pitch_in_voice[idx];
    const int opening = static_cast<int>(figure.notes.front().pitch);
    const int main = static_cast<int>(base.pitch);
    if (from < 0 || opening <= main)
      return false;
    const int leap = std::abs(opening - from);
    if (leap == kMinorSeventh || leap == kMajorSeventh)
      return std::abs(main - from) < leap;
    return from < opening && params.harmonic_plan != nullptr &&
           isOtherUpperInflection(opening, from, main,
                                  localKeyAt(*params.harmonic_plan, base.start_tick));
  };

  // The figure with each auxiliary that forms a cross relation taking the inflection
  // the other voice sounds. Empty when none does, or when that inflection would open
  // a step of the figure past a whole tone.
  const auto respelled_as_heard = [&](const Expansion& cand_exp, const NoteEvent& base) {
    Expansion respelled = cand_exp;
    bool changed = false;
    for (std::size_t idx = 0; idx < respelled.notes.size(); ++idx) {
      const NoteEvent tone = respelled.notes[idx];
      if (tone.pitch == base.pitch || !forms_cross_relation(tone))
        continue;
      const KeyContext key = localKeyAt(*params.harmonic_plan, tone.start_tick);
      const auto agreeing =
          std::find_if(heard_tones.begin(), heard_tones.end(), [&](const HeardTone& other) {
            const int semis = ((other.pitch - tone.pitch) % 12 + 12) % 12;
            return (semis == 1 || semis == 11) &&
                   rule_helpers::isCrossRelationPc(static_cast<std::uint8_t>(tone.pitch % 12),
                                                   static_cast<std::uint8_t>(other.pitch % 12),
                                                   key.tonic_pc, key.is_minor);
          });
      if (agreeing == heard_tones.end())
        return Expansion{};
      const int step = ((agreeing->pitch - tone.pitch) % 12 + 12) % 12 == 1 ? 1 : -1;
      for (NoteEvent& same : respelled.notes) {
        if (same.pitch == tone.pitch)
          same.pitch = static_cast<std::uint8_t>(tone.pitch + step);
      }
      changed = true;
    }
    for (std::size_t idx = 1; idx < respelled.notes.size(); ++idx) {
      const int step = std::abs(static_cast<int>(respelled.notes[idx].pitch) -
                                static_cast<int>(respelled.notes[idx - 1].pitch));
      if (step == 0 || step > 2)
        return Expansion{};
    }
    return changed ? respelled : Expansion{};
  };

  // Sustained-dissonance guard. An expansion may replace the arrival tone
  // with a leaning neighbour held for half the note's value (appoggiatura,
  // appuy trill opening). The base tone was validated against the texture,
  // but the neighbour was not -- held against another voice's sustained tone
  // it can sound a m2/M7/tritone for a beat or more, and the validator never
  // re-checks ornament output. Suppress the ornament when any pitch-altered
  // sub-note would hold a sharp interval class (1, 6 or 11) against any
  // sounding voice for a quarter note or longer; shorter decoration tones
  // (32nd/16th neighbours) pass untouched.
  auto expansion_sustains_dissonance = [&](const Expansion& cand_exp, const NoteEvent& base) {
    constexpr Tick kSlot = duration::kSixteenthNote;
    const int sustain_slots = static_cast<int>(kQuarter / kSlot);
    for (const NoteEvent& sub : cand_exp.notes) {
      if (sub.pitch == base.pitch || sub.duration < kQuarter) {
        continue;  // unchanged tone, or too short to sustain a clash.
      }
      for (VoiceId v = 0; v < static_cast<VoiceId>(voice_present.size()); ++v) {
        if (!voice_present[v] || v == base.voice) {
          continue;
        }
        int run = 0;
        for (Tick t = sub.start_tick; t < sub.start_tick + sub.duration; t += kSlot) {
          const int other = sounding.soundingPitchInVoice(v, t);
          bool sharp = false;
          if (other >= 0) {
            const int ic = std::abs(static_cast<int>(sub.pitch) - other) % 12;
            sharp = (ic == 1 || ic == 6 || ic == 11);
          }
          run = sharp ? run + 1 : 0;
          if (run >= sustain_slots) {
            return true;
          }
        }
      }
    }
    return false;
  };

  // Voice-order guard. Every decoration tone is a neighbour of a base tone the
  // texture already placed in order, but a neighbour reaches a semitone or two
  // past it, and the voices are often barely a step apart where an inner line
  // runs under a sustained one. An upper auxiliary can therefore lift this
  // voice above a concurrently sounding higher-numbered part -- or a lower one
  // drop it below a lower part -- and the per-tick order V0 >= V1 >= V2 is not
  // re-checked after this pass, so the crossing ships. The other part is read over
  // the tone's whole length, for it may move under a tone held through its beat.
  // Suppress the ornament rather than trim the tone: the decoration is optional,
  // the order is not.
  auto expansion_crosses_voice = [&](const Expansion& cand_exp, const NoteEvent& base) {
    for (const NoteEvent& sub : cand_exp.notes) {
      if (sub.pitch == base.pitch) {
        continue;  // unchanged tone: already ordered where the base was placed.
      }
      for (VoiceId v = 0; v < static_cast<VoiceId>(voice_present.size()); ++v) {
        if (!voice_present[v] || v == base.voice) {
          continue;
        }
        int lowest = -1;
        int highest = -1;
        sounding.pitchRangeDuring(v, sub.start_tick, sub.start_tick + sub.duration, lowest,
                                  highest);
        if (lowest < 0) {
          continue;
        }
        // A lower voice index sounds higher, so this tone must stay at or below
        // every lower-numbered part and at or above every higher-numbered one.
        if (v < base.voice ? static_cast<int>(sub.pitch) > lowest
                           : static_cast<int>(sub.pitch) < highest) {
          return true;
        }
      }
    }
    return false;
  };

  // Figures against the bass: their tones are too short for the sustained guard.
  struct LowestTone {
    int pitch = -1;
    VoiceId voice = 0;
  };
  const auto lowest_at = [&](Tick tick) {
    LowestTone lowest;
    for (VoiceId voice = 0; voice < num_voices; ++voice) {
      const int pitch = sounding.soundingPitchInVoice(voice, tick);
      if (pitch >= 0 && (lowest.pitch < 0 || pitch < lowest.pitch))
        lowest = {pitch, voice};
    }
    return lowest;
  };
  // The fourth over the bass included.
  const auto dissonant_over = [](int bass, int pitch) {
    return !isConsonantIc(pitch - bass) || (pitch - bass) % 12 == 5;
  };
  const auto is_step = [](int from, int onto) {
    const int size = std::abs(onto - from);
    return size == 1 || size == 2;
  };

  // The onset of a figure's written tone, where the figure opens on a dissonance with the bass that
  // this tone does not resolve: another bass has come, and it is dissonant with that one too.
  const auto unresolved_landing = [&](const Expansion& figure,
                                      const NoteEvent& base) -> std::optional<Tick> {
    const NoteEvent& opening = figure.notes.front();
    const int bass = lowest_at(opening.start_tick).pitch;
    if (opening.pitch == base.pitch || bass == base.pitch || !dissonant_over(bass, opening.pitch))
      return std::nullopt;
    const Tick landing =
        std::find_if(figure.notes.begin(), figure.notes.end(), [&](const NoteEvent& tone) {
          return tone.pitch == base.pitch;
        })->start_tick;
    const int bass_under = lowest_at(landing).pitch;
    if (bass_under == bass || !dissonant_over(bass_under, base.pitch))
      return std::nullopt;
    return landing;
  };

  // How the lines, as written, go on from such a landing. Into a consonance: the lowest voice steps
  // on under the written tone, or the figure's own voice steps on over it, or both move at once.
  // Apart from these, both at once where one of them leaps. A repeat of the written tone is the
  // same tone.
  enum class Onward { kOpen, kTogetherByLeap, kResolved };
  const auto goes_on_from = [&](const NoteEvent& base, Tick landing) {
    const auto next_in_voice = [&](Tick from) {
      const NoteEvent* next = nullptr;
      for (const NoteEvent& note : result.notes) {
        if (note.voice == base.voice && note.start_tick >= from &&
            (next == nullptr || note.start_tick < next->start_tick))
          next = &note;
      }
      return next != nullptr && next->start_tick - from <= duration::kThirtySecondNote ? next
                                                                                       : nullptr;
    };
    Tick end = base.start_tick + base.duration;
    const NoteEvent* next = next_in_voice(end);
    while (next != nullptr && next->pitch == base.pitch) {
      end = next->start_tick + next->duration;
      next = next_in_voice(end);
    }
    const LowestTone under = lowest_at(landing);
    Tick moved = end;
    for (const NoteEvent& note : result.notes) {
      for (const Tick tick : {note.start_tick, note.start_tick + note.duration}) {
        if (tick > landing && tick < moved && lowest_at(tick).pitch != under.pitch)
          moved = tick;
      }
    }
    if (moved < end) {
      const LowestTone onward = lowest_at(moved);
      return onward.voice == under.voice && is_step(under.pitch, onward.pitch) &&
                     !dissonant_over(onward.pitch, base.pitch)
                 ? Onward::kResolved
                 : Onward::kOpen;
    }
    if (next == nullptr)
      return Onward::kOpen;
    const LowestTone onward = lowest_at(next->start_tick);
    if (onward.voice == base.voice || dissonant_over(onward.pitch, next->pitch))
      return Onward::kOpen;
    const bool line_steps = is_step(base.pitch, next->pitch);
    if (onward.pitch == under.pitch)
      return line_steps ? Onward::kResolved : Onward::kOpen;
    const bool bass_steps = onward.voice == under.voice && is_step(under.pitch, onward.pitch);
    // The seventh of a chord, which steps on whatever the bass does.
    const bool seventh = (static_cast<int>(base.pitch) - under.pitch) % 12 == 10;
    return line_steps && (bass_steps || seventh) ? Onward::kResolved : Onward::kTogetherByLeap;
  };

  // Bach lands about one lean in five so over a moving bass, but the lines go on to resolve about
  // four of every five: only a figure they leave open is refused.
  const auto stays_unresolved = [&](const Expansion& figure, const NoteEvent& base) {
    const std::optional<Tick> landing = unresolved_landing(figure, base);
    return landing && goes_on_from(base, *landing) == Onward::kOpen;
  };

  // Whether the lines leave a lean's dissonant landing together, one of them by a leap. Bach does
  // so in two of 459 leans. The step from a minor seventh over a leaping bass is let through: one
  // of the 459 is such a step, down, in the F sharp minor fugue of Well-Tempered Clavier II.
  const auto left_by_leap = [&](const Expansion& lean, const NoteEvent& base) {
    const std::optional<Tick> landing = unresolved_landing(lean, base);
    return landing && goes_on_from(base, *landing) == Onward::kTogetherByLeap;
  };

  // Whether the written tone itself strikes a dissonance over the bass that the lines leave open.
  const auto strikes_unresolved = [&](const NoteEvent& base) {
    const int bass = lowest_at(base.start_tick).pitch;
    return bass < base.pitch && dissonant_over(bass, base.pitch) &&
           goes_on_from(base, base.start_tick) == Onward::kOpen;
  };

  // Bach strikes no upper auxiliary a tritone from the bass, and his lower ones stand there
  // far less often a whole tone under the note than a semitone under, so only the last may.
  // Read at both ends of the auxiliary, as the bass may move under it.
  const auto turn_meets_tritone = [&](const Expansion& turn, const NoteEvent& base) {
    for (const NoteEvent& tone : turn.notes) {
      const int pitch = static_cast<int>(tone.pitch);
      const int step = pitch - static_cast<int>(base.pitch);
      if (step == 0 || step == -1)
        continue;
      for (const Tick tick : {tone.start_tick, tone.start_tick + tone.duration - 1}) {
        if ((pitch - lowest_at(tick).pitch) % 12 == 6)
          return true;
      }
    }
    return false;
  };

  // Bach opens a slide on a fourth over a bass struck with it on the beat once in 171. Over a held
  // bass and off the beat he does not avoid it.
  const auto opens_on_struck_fourth = [&](const Expansion& slide) {
    const NoteEvent& opening = slide.notes.front();
    const LowestTone lowest = lowest_at(opening.start_tick);
    return opening.start_tick % kTicksPerBeat == 0 &&
           (static_cast<int>(opening.pitch) - lowest.pitch) % 12 == interval::kPerfect4th &&
           std::any_of(result.notes.begin(), result.notes.end(), [&](const NoteEvent& tone) {
             return tone.voice == lowest.voice && tone.start_tick == opening.start_tick;
           });
  };

  // Bach holds a lean onto a beat over its resolution or a diminished fifth. An augmented fourth he
  // holds only over the tone the lean was struck on; no other bass tone comes in under it there.
  const auto held_over_augmented_fourth = [&](const Expansion& figure, const NoteEvent& base) {
    for (const NoteEvent& tone : figure.notes) {
      if (tone.pitch == base.pitch)
        continue;
      const Tick end = tone.start_tick + tone.duration;
      for (Tick beat = (tone.start_tick / kTicksPerBeat + 1) * kTicksPerBeat; beat < end;
           beat += kTicksPerBeat) {
        const int under = lowest_at(beat).pitch;
        if (under == lowest_at(tone.start_tick).pitch)
          continue;
        const AuxiliarySpelling key =
            auxiliarySpellingAt(params.mode, /*cadence_context=*/false, params.harmonic_plan, beat);
        const detail::SpelledInterval over =
            detail::spelledInterval(under, static_cast<int>(tone.pitch), key.tonic_pc, key.mode);
        if (over.number == 4 && over.quality == detail::SpelledQuality::Augmented)
          return true;
      }
    }
    return false;
  };

  const auto leading_tone_arrives_at = [&](Tick tick) {
    return std::binary_search(params.tonic_arrival_ticks.begin(), params.tonic_arrival_ticks.end(),
                              tick);
  };
  const auto opens_on_ninth_or_fourth = [&](const Expansion& figure) {
    const NoteEvent& opening = figure.notes.front();
    const int above = (static_cast<int>(opening.pitch) - lowest_at(opening.start_tick).pitch) % 12;
    return above == interval::kMajor2nd || above == interval::kPerfect4th;
  };

  // Whether the voice leaps from the bar such an arrival opens into a ninth or fourth.
  const auto leaps_on_from_arrival = [&](const Expansion& figure, std::size_t idx) {
    const int step = static_cast<int>(figure.notes.front().pitch) - prev_pitch_in_voice[idx];
    return std::any_of(params.tonic_arrival_ticks.begin(), params.tonic_arrival_ticks.end(),
                       [&](Tick head) { return head + tpb == result.notes[idx].start_tick; }) &&
           std::abs(step) > interval::kMajor2nd && opens_on_ninth_or_fourth(figure);
  };

  const auto opening_is_aimed_at = [&](Tick tick) {
    return std::binary_search(params.aimed_trill_ticks.begin(), params.aimed_trill_ticks.end(),
                              tick);
  };
  // Whether `upper`, struck with the note, is a second or seventh from a voice that `lower` is not,
  // figures placed so far included. Asked only of an opening the step would turn: it adds no such
  // stroke, but cures neither one of a hashed opening from above nor a clash `lower` makes.
  const auto upper_alone_clashes = [&](int upper, int lower, const NoteEvent& base) {
    const auto clashes = [](int pitch, int other) {
      const int semis = std::abs(pitch - other) % 12;
      return semis == 1 || semis == 2 || semis == 10 || semis == 11;
    };
    for (VoiceId voice = 0; voice < num_voices; ++voice) {
      const int other = sounding.soundingPitchInVoice(voice, base.start_tick);
      if (voice != base.voice && other >= 0 && clashes(upper, other) && !clashes(lower, other))
        return true;
    }
    return false;
  };

  // Declared-suspension guard. The final validation measures each declared suspension
  // against the lowest other voice at its three ticks; a figure that changes that tone
  // (decorating it, or dropping below it) voids the declaration, so it stays plain.
  std::vector<VoiceId> present_voices;
  for (VoiceId voice = 0; voice < static_cast<VoiceId>(voice_present.size()); ++voice) {
    if (voice_present[voice])
      present_voices.push_back(voice);
  }
  auto expansion_moves_suspension_read = [&](const Expansion& cand_exp, const NoteEvent& base) {
    const Tick base_end = base.start_tick + base.duration;
    for (const SuspensionPattern& pattern : declared_suspensions) {
      if (pattern.voice == base.voice)
        continue;
      for (const Tick tick :
           {pattern.preparation_tick, pattern.suspension_tick, pattern.resolution_tick}) {
        if (tick < base.start_tick || tick >= base_end)
          continue;
        int figured = static_cast<int>(base.pitch);
        for (const NoteEvent& sub : cand_exp.notes) {
          if (sub.start_tick <= tick && tick < sub.start_tick + sub.duration)
            figured = static_cast<int>(sub.pitch);
        }
        const auto read = [&](int own_pitch) {
          return lowestOtherSoundingPitch(
              present_voices, pattern.voice, tick, [&](VoiceId other, Tick at) {
                if (other == base.voice)
                  return own_pitch;
                return std::max(sounding.soundingPitchInVoice(other, at), 0);
              });
        };
        if (read(static_cast<int>(base.pitch)) != read(figured))
          return true;
      }
    }
    return false;
  };

  const auto breaks_texture = [&](const Expansion& figure, const NoteEvent& base) {
    for (const NoteEvent& tone : figure.notes) {
      if (static_cast<int>(tone.pitch) > ornament_pitch_ceiling ||
          static_cast<int>(tone.pitch) <= nextLowerVoiceFloor(written, base.voice, tone.start_tick))
        return true;
    }
    return expansion_adds_heard_fault(figure, base) ||
           expansion_sustains_dissonance(figure, base) || expansion_crosses_voice(figure, base) ||
           expansion_moves_suspension_read(figure, base) ||
           held_over_augmented_fourth(figure, base);
  };

  // The figure of each note, empty where the note stays plain.
  std::vector<Expansion> figures(result.notes.size());
  // The trills whose written tone is the better one to come to, opened on it.
  struct OtherOpening {
    std::size_t idx;
    Expansion figure;
  };
  std::vector<OtherOpening> better_on_main;
  std::vector<std::size_t> slides;
  std::vector<std::size_t> leans;

  for (std::size_t idx = 0; idx < result.notes.size(); ++idx) {
    const NoteEvent& note = result.notes[idx];

    Expansion exp;
    bool is_turn = false;
    bool is_slide = false;
    bool is_lean = false;
    // A mandatory cadence trill whose opening a guard refuses tries the other
    // long opening before the landing is left plain.
    Expansion cadence_fallback;
    // The trill on its written tone, for one whose opening would stay unresolved.
    Expansion opened_on_main;
    // The upper auxiliary as the key spells it, and as it agrees with the tone after the note.
    int key_upper = -1;
    int onward_upper = -1;

    // Skeleton-exempt voices (cantus firmus) keep their bar-head onsets
    // immutable but may decorate within-bar tones.
    const bool skeleton_voice = isExempt(params.skeleton_exempt_voices, note.voice);

    if (decorable(idx)) {
      const int bar = static_cast<int>(note.start_tick / tpb);
      const Tick pos_in_bar = note.start_tick % tpb;
      const bool is_downbeat = pos_in_bar == 0;
      const bool in_cadence_window = bar >= cadence_window_start_bar;
      const bool in_section_cadence =
          std::binary_search(section_cadence_bars.begin(), section_cadence_bars.end(), bar);
      // Strong-beat sites are derived from the real beat grid. A half-bar is
      // not a beat in 3/4 (720 is between beats 2 and 3), and Sarabande alone
      // promotes beat 2 to a secondary accent.
      const bool on_beat = beat_ticks > 0 && (pos_in_bar % beat_ticks) == 0;
      const Tick beat_index = beat_ticks > 0 ? pos_in_bar / beat_ticks : 0;
      const bool is_strong_beat =
          on_beat && (beat_index == 0 || (beats_per_bar == 4 && beat_index == 2) ||
                      (beats_per_bar == 3 &&
                       params.meter_profile == MeterProfile::SarabandeTriple && beat_index == 1));
      const bool final_cadence_site = idx == final_landing;
      const bool section_cadence_site =
          std::binary_search(section_landings.begin(), section_landings.end(), idx);

      // Clean-bass guard: never ornament the lowest-sounding voice. A
      // single-voice piece has no bass to protect, so the guard is multi-voice
      // only.
      const int lowest = lowestSoundingPitch(written, note.start_tick);
      const bool is_bass = multi_voice && note.pitch <= lowest;

      // Cadence ornaments belong to the TOP sounding line only: simultaneous
      // trills in two voices clash at the alternation level, so a note with a
      // higher voice sounding above it takes no ornament inside the cadence
      // window or an interior section-cadence bar. A note with NO other voice
      // sounding is a solo entry -- the one context where the clean-bass guard
      // lifts (pedal-solo mordent).
      const int highest_other = highestOtherSoundingPitch(written, note.voice, note.start_tick);
      const bool is_top = highest_other <= static_cast<int>(note.pitch);
      const bool solo_now = highest_other < 0;

      // Neighbour availability.
      const int upper =
          upperNeighbour(note.pitch, params.mode, params.harmonic_plan, note.start_tick);
      const bool leading_tone_below = in_cadence_window || leading_tone_arrives_at(note.start_tick);
      const int lower = lowerNeighbour(note.pitch, params.mode, leading_tone_below,
                                       params.harmonic_plan, note.start_tick);

      const bool neighbours_ok = upper >= 0 && lower >= 0;

      // Ceiling guard: the upper neighbour must not cross above the next-higher
      // voice's concurrent pitch.
      const int ceiling = nextHigherVoiceCeiling(written, note.voice, note.start_tick);
      const bool upper_clears_ceiling = upper >= 0 && upper < ceiling;
      const int floor = nextLowerVoiceFloor(written, note.voice, note.start_tick);
      const bool lower_clears_floor = lower >= 0 && lower > floor;

      if (neighbours_ok && upper_clears_ceiling && lower_clears_floor &&
          (is_top || (!in_cadence_window && !in_section_cadence))) {
        const std::uint64_t roll = notePlacementHash(params.seed, bar, note.voice, note.start_tick);

        // Climax uplift window: decoration intensifies where the macro energy
        // arc peaks. Inside the window the density reads one tier higher
        // (cap 2) and the generic gate below opens more often.
        const bool in_climax = params.climax_end_tick > params.climax_start_tick &&
                               note.start_tick >= params.climax_start_tick &&
                               note.start_tick < params.climax_end_tick;
        const std::uint8_t local_density =
            (in_climax && density < 2) ? static_cast<std::uint8_t>(density + 1) : density;

        // Phrase boundaries: the last bar of each 4-bar phrase (outside the
        // final cadence window) is a natural sub-cadence; ornaments cluster
        // there so decoration spreads across the piece instead of bunching in
        // the closing bars. These are candidates only -- the deterministic
        // gate below still applies (never mandatory).
        const bool is_phrase_boundary = (bar % 4 == 3) && !in_cadence_window;
        // The density-0 boundary sites and their figure: the percussive
        // characters strike a mordent, the suspension-leaning ones lean.
        const bool sparse_site =
            (bar % 8 == 7 || bar == mid_boundary_bar) && !in_cadence_window && is_downbeat;
        const bool sparse_mordent = params.character == SubjectCharacter::Restless ||
                                    params.character == SubjectCharacter::Playful;

        // Melodic approach context (same-voice previous attack).
        const int prev_pitch = prev_pitch_in_voice[idx];
        const Tick prev_dur = prev_dur_in_voice[idx];
        const bool falling_third_gap =
            prev_pitch >= 0 && (prev_pitch - static_cast<int>(note.pitch) == 3 ||
                                prev_pitch - static_cast<int>(note.pitch) == 4);
        const bool stepwise_descent = prev_pitch >= 0 && prev_pitch == upper;
        const bool rising_leap = prev_pitch >= 0 && static_cast<int>(note.pitch) - prev_pitch >= 5;
        const bool isolated_long = prev_pitch >= 0 && prev_dur > 0 && prev_dur < note.duration;

        // Character x vocabulary grammar (design table, Reduce Generation:
        // the figure each character places at each site class is a design
        // value, not a search). The cadence rows are shared and mandatory --
        // every character closes with the long cadential trill, and every
        // character marks an interior section-cadence landing with a short
        // trill.
        //   Severe   : boundary -> appoggiatura (the linear stile antico
        //              suspends rather than strikes); interior -> nothing
        //              beyond the section-cadence trill.
        //   Noble    : boundary -> appoggiatura on a matched approach, turn
        //              otherwise; interior -> turn on half-or-longer tones.
        //   Restless : boundary -> short trill (quarter-or-longer tones) /
        //              mordent (shorter); interior -> downbeat mordent (the
        //              percussive idiom).
        //   Playful  : boundary -> slide under a leap approach / turn (long
        //              tones) / mordent (quarters, eighths); interior -> inner trill
        //              on strong-beat quarter-or-longer tones every other
        //              bar, slide under leap arrivals, downbeat mordent on
        //              quarters.
        // Approach-matched figures (appoggiatura, slide, isolated turn) carry
        // their own placement-hash quantile gate; design-value figures run
        // through the generic gate below. Priority on a contested note:
        // cadential trill > appoggiatura > turn > slide > mordent.
        bool want_trill = false;
        bool want_mordent = false;
        bool want_appoggiatura = false;
        bool want_turn = false;
        bool want_slide = false;
        bool self_gated = false;  // the site already consumed its own quantile gate.

        if (is_bass) {
          // Pedal-solo mordent (the organ-toccata idiom): the clean-bass
          // guard lifts ONLY while no other voice sounds at the onset, so a
          // solo pedal entry may strike a downbeat mordent; the bass under
          // ensemble texture stays plain.
          if (solo_now && is_downbeat && note.duration >= kQuarter && !in_cadence_window)
            want_mordent = true;
        } else if (skeleton_voice) {
          // Embellished cantus firmus: the bar-head onsets are the immutable
          // skeleton (the validator matches them verbatim) and always stay
          // plain; within-bar tones of a quarter or longer may carry a turn
          // (a short trill for the percussive Restless) -- the chorale CF
          // moves in quarters, so the embellishment lives on its passing
          // tones. The window keeps off the cadence so the closing CF phrase
          // stays chorale-plain.
          if (!is_downbeat && note.duration >= kQuarter && !in_cadence_window) {
            if (params.character == SubjectCharacter::Restless)
              want_trill = true;
            else
              want_turn = true;
          }
        } else if (final_cadence_site && note.duration >= kQuarter) {
          // One priority cadence trill in the final approach window.
          want_trill = true;
        } else if (section_cadence_site && note.duration >= kQuarter) {
          // Interior section cadence: every character marks the section close
          // with a short trill, the same rhetoric as the final cadence at
          // lower intensity.
          want_trill = true;
        } else if (note.start_tick < params.aria_end_tick && note.duration >= kHalf) {
          // Goldberg aria showcase: the opening aria decorates its long tones
          // for every character (one density tier above the normal grammar),
          // alternating the lean and the gruppetto by placement hash.
          if (((roll >> 2) & 1ull) == 0ull)
            want_appoggiatura = true;
          else
            want_turn = true;
        } else if (local_density == 0) {
          // Sparse uplift: a density-0 character marks every other phrase
          // boundary (and the designed mid-piece boundary) with its boundary
          // figure, so the piece is not bare until the final cadence. These
          // are design values (one site per 8 bars), not gated sites.
          if (sparse_site) {
            want_mordent = sparse_mordent;
            want_appoggiatura = !sparse_mordent;
          }
        } else if (!in_cadence_window) {
          switch (params.character) {
            case SubjectCharacter::Severe:
              // Density above 0 only via instrument scaling (harpsichord):
              // the old-style character still confines itself to boundary
              // suspensions.
              if (is_phrase_boundary && is_strong_beat && note.duration >= kQuarter)
                want_appoggiatura = true;
              break;
            case SubjectCharacter::Noble:
              if (is_phrase_boundary && is_strong_beat && note.duration >= kQuarter) {
                if ((falling_third_gap || stepwise_descent) && ((roll >> 2) & 1ull) == 0ull) {
                  // Matched approach: the lean fills the falling-third gap
                  // (primary) or repeats the previous tone (port de voix).
                  want_appoggiatura = true;
                  self_gated = true;
                } else {
                  want_turn = true;
                }
              } else if (note.duration >= kHalf) {
                // Interior turns animate the long tones only.
                if (is_downbeat && (bar % 2 == 0)) {
                  want_turn = true;
                } else if (isolated_long && ((roll >> 3) & 3ull) == 0ull) {
                  want_turn = true;
                  self_gated = true;
                }
              }
              break;
            case SubjectCharacter::Restless:
              if (is_phrase_boundary && is_strong_beat) {
                // Quarter-or-longer boundary tones take a short trill, the
                // rest a mordent.
                if (note.duration >= kQuarter)
                  want_trill = true;
                else
                  want_mordent = true;
              } else if (is_downbeat && (bar % 2 == 0) &&
                         (note.duration == kQuarter || note.duration == kHalf)) {
                want_mordent = true;
              }
              break;
            case SubjectCharacter::Playful:
              if (is_phrase_boundary && is_strong_beat) {
                // Boundary eighths take the mordent too, as they do for the
                // sparser Restless.
                if (note.duration >= kQuarter && rising_leap && ((roll >> 5) & 1ull) == 0ull) {
                  want_slide = true;
                  self_gated = true;
                } else if (note.duration >= kHalf) {
                  want_turn = true;
                } else {
                  want_mordent = true;
                }
              } else if (rising_leap && note.duration >= kQuarter && ((roll >> 5) & 1ull) == 0ull) {
                // Slide underneath a tone entered by a rising leap of a
                // fourth or more: the Schleifer fills the gap the leap left.
                want_slide = true;
                self_gated = true;
              } else if (note.duration >= kQuarter && is_strong_beat && (bar % 2 == 0)) {
                // Inner trills on strong-beat quarter-or-longer notes every
                // 2 bars.
                want_trill = true;
              } else if (is_downbeat && (bar % 2 == 0) && note.duration == kQuarter) {
                // Downbeat quarter mordents keep the densest character at
                // least as active as the sparser ones on plain textures.
                want_mordent = true;
              }
              break;
          }
          // A denser character keeps every density-0 site: where its own
          // grammar chose nothing, the site takes the character's boundary
          // figure (Noble's turn, the percussive mordent, Severe's lean).
          if (sparse_site && !want_trill && !want_mordent && !want_appoggiatura && !want_turn &&
              !want_slide) {
            want_turn = params.character == SubjectCharacter::Noble;
            want_mordent = !want_turn && sparse_mordent;
            want_appoggiatura = !want_turn && !sparse_mordent;
          }
        }

        // A small deterministic gate so not literally every eligible note in a
        // dense passage is ornamented (keeps the texture musical). Cadence
        // trills (final and interior section cadences alike), the designed
        // mid-piece boundary, the density-0 boundary sites (already
        // one-per-8-bars sparse, at every density), and the approach-matched figures (each
        // carries its own quantile gate above) bypass the gate. Inside the
        // climax window a second hash bit joins the gate, so it opens for
        // ~3 in 4 sites instead of 1 in 2.
        const bool mandatory = final_cadence_site || section_cadence_site;
        const bool gate_open = mandatory || bar == mid_boundary_bar || sparse_site ||
                               (local_density == 0 && (want_mordent || want_appoggiatura)) ||
                               self_gated || (roll & 1ull) == 0ull ||
                               (in_climax && ((roll >> 6) & 1ull) == 0ull);

        if (gate_open) {
          key_upper = upper;
          onward_upper = agreeing_with_onward(upper, idx);
          if (want_appoggiatura) {
            exp = buildAppoggiatura(note, upper);
            is_lean = true;
          } else if (want_turn) {
            exp = buildTurn(note, upper, lower);
            is_turn = true;
          } else if (want_slide) {
            exp = buildSlide(note, params.mode, params.harmonic_plan);
            is_slide = true;
          } else if (want_mordent) {
            exp = buildMordent(note, lower);
          } else if (want_trill) {
            // Long trills (>= half) open with the held upper appoggiatura
            // (appuy); at the cadence the placement hash deterministically
            // mixes in the von-unten doppelt-cadence opening so closing
            // formulas are not all identical. Short trills alternate plain
            // from the upper tone. A line that comes down from the upper
            // auxiliary keeps the appuy, a cadential six-four's resolution
            // included: a lower prefix would leave that tone by a third.
            const bool keeps_upper_opening = stepwise_descent &&
                                             !opening_is_aimed_at(note.start_tick) &&
                                             !upper_alone_clashes(upper, lower, note);
            TrillOnset onset = TrillOnset::UpperStart;
            if (note.duration >= kHalf) {
              const bool von_unten = in_cadence_window && !keeps_upper_opening &&
                                     cadenceTrillOpensVonUnten(params.seed, bar, note.voice);
              onset = von_unten ? TrillOnset::VonUnten : TrillOnset::Appuy;
            }
            // Long trills (longer than a quarter) pace at sixteenths: a
            // stately alternation suits the held cadential tone, where a
            // run of 32nds would read as a buzz.
            const Tick sub = note.duration > kQuarter
                                 ? std::max(trill_sub, duration::kSixteenthNote)
                                 : trill_sub;
            exp = buildTrill(note, upper, lower, sub, onset);
            opened_on_main = buildTrill(note, upper, lower, sub, TrillOnset::MainStart);
            if (mandatory && onset != TrillOnset::UpperStart && !keeps_upper_opening) {
              cadence_fallback =
                  buildTrill(note, upper, lower, sub,
                             onset == TrillOnset::Appuy ? TrillOnset::VonUnten : TrillOnset::Appuy);
            }
          }
        }
      }
    }

    // The entry gate checks the immediate lower neighbour. Slides additionally
    // introduce a second lower step, so verify every emitted sub-note at its
    // actual onset before committing the expansion. The compass is judged on
    // the tones the figure sounds, so a figure without the upper auxiliary is
    // never refused for it. A figure that would clash with or cross another
    // voice stays plain.
    const auto refused = [&](const Expansion& cand_exp) {
      return clashes_committed_ornament(note) || breaks_texture(cand_exp, note) ||
             (is_turn && turn_meets_tritone(cand_exp, note)) ||
             (opened_on_main.notes.empty() && stays_unresolved(cand_exp, note));
    };
    // The key's spelling stands where the other would add a fault.
    if (!exp.notes.empty() && onward_upper != key_upper) {
      const auto agreeing = [&](Expansion figure) {
        for (NoteEvent& tone : figure.notes) {
          if (static_cast<int>(tone.pitch) == key_upper)
            tone.pitch = static_cast<std::uint8_t>(onward_upper);
        }
        return figure;
      };
      Expansion respelled = agreeing(exp);
      const bool agrees = !refused(respelled) && (!opens_by_melodic_fault(respelled, idx) ||
                                                  opens_by_melodic_fault(exp, idx));
      if (agrees)
        exp = std::move(respelled);
      // Opened on the written tone, the trill comes to its auxiliary from there.
      if (!opened_on_main.notes.empty()) {
        Expansion main_respelled = agreeing(opened_on_main);
        if (agrees || !refused(main_respelled))
          opened_on_main = std::move(main_respelled);
      }
    }
    if (!exp.notes.empty() && refused(exp)) {
      exp = respelled_as_heard(exp, note);
      if (exp.notes.empty() || refused(exp)) {
        exp.notes.clear();
        if (!cadence_fallback.notes.empty() && !refused(cadence_fallback))
          exp = std::move(cadence_fallback);
      }
    }
    // A trill loses nothing by opening on its written tone, so it does wherever its own opening
    // would not be resolved there.
    if (!exp.notes.empty() && !opened_on_main.notes.empty() && unresolved_landing(exp, note) &&
        !refused(opened_on_main))
      exp = std::move(opened_on_main);

    if (exp.notes.empty())
      continue;
    if (!opened_on_main.notes.empty() &&
        (written_tone_opens_better(exp, idx) || leaps_on_from_arrival(exp, idx)))
      better_on_main.push_back({idx, std::move(opened_on_main)});
    committed_ornaments.push_back({note.voice, note.start_tick, note.start_tick + note.duration,
                                   static_cast<int>(note.pitch)});
    assert(exp.notes.back().pitch == note.pitch);
    sounding.replaceTone(note.voice, note.start_tick, exp.notes);
    figures[idx] = std::move(exp);
    if (is_slide)
      slides.push_back(idx);
    if (is_lean)
      leans.push_back(idx);
  }

  const auto sound_figures = [&] {
    sounding = written.tones;
    for (std::size_t idx = 0; idx < figures.size(); ++idx)
      sounding.replaceTone(result.notes[idx].voice, result.notes[idx].start_tick,
                           figures[idx].notes);
  };

  // Those slides and leans, and the figures that open on a ninth or fourth where a leading tone
  // arrives, go back to the written tone once every figure stands, so that no other is gained by
  // it. The figures struck with one are then read again under the guard that let them in beside it,
  // until a round takes none.
  std::vector<std::size_t> plain_again;
  std::copy_if(slides.begin(), slides.end(), std::back_inserter(plain_again),
               [&](std::size_t idx) { return opens_on_struck_fourth(figures[idx]); });
  std::copy_if(leans.begin(), leans.end(), std::back_inserter(plain_again),
               [&](std::size_t idx) { return left_by_leap(figures[idx], result.notes[idx]); });
  for (std::size_t idx = 0; idx < figures.size(); ++idx) {
    if (!figures[idx].notes.empty() && leading_tone_arrives_at(result.notes[idx].start_tick) &&
        opens_on_ninth_or_fourth(figures[idx]))
      plain_again.push_back(idx);
  }
  while (!plain_again.empty()) {
    for (const std::size_t idx : plain_again)
      figures[idx].notes.clear();
    sound_figures();
    std::vector<std::size_t> exposed;
    for (std::size_t other = 0; other < figures.size(); ++other) {
      const NoteEvent& note = result.notes[other];
      const bool struck_with_one = std::any_of(
          plain_again.begin(), plain_again.end(),
          [&](std::size_t idx) { return result.notes[idx].start_tick == note.start_tick; });
      if (struck_with_one && !figures[other].notes.empty() && breaks_texture(figures[other], note))
        exposed.push_back(other);
    }
    plain_again = std::move(exposed);
  }

  // A line comes to those trills on the written tone once every figure stands, so that no other
  // figure gives way to it, and where the written tone brings no fault the auxiliary covered.
  for (OtherOpening& other : better_on_main) {
    const NoteEvent& note = result.notes[other.idx];
    if (arrives_on_perfect_fault(note) || strikes_unresolved(note) ||
        breaks_texture(other.figure, note))
      continue;
    figures[other.idx] = std::move(other.figure);
    sound_figures();
  }

  std::vector<NoteEvent> out_notes;
  std::vector<NoteProvenance> out_prov;
  out_notes.reserve(result.notes.size() * 2);
  out_prov.reserve(result.provenance.size() * 2);
  for (std::size_t idx = 0; idx < result.notes.size(); ++idx) {
    const NoteEvent& note = result.notes[idx];
    const NoteProvenance& prov = result.provenance[idx];
    if (figures[idx].notes.empty()) {
      out_notes.push_back(note);
      out_prov.push_back(prov);
      continue;
    }

    // Expand: each ornament sub-note inherits the original note's provenance
    // (span_id, voice_intent) but is re-sourced as Ornament so the post-pass
    // provenance is honest and the validator's Compose-only strong-beat rule
    // skips these mode-constrained decoration tones.
    for (const auto& sub : figures[idx].notes) {
      out_notes.push_back(sub);
      NoteProvenance sub_prov = prov;
      sub_prov.source = NoteSource::Ornament;
      // A scored-search note is authored at candidate-selection time, not by
      // replaying immutable Material.  Preserve that authored window through
      // decoration so FinalScore can attribute a finding to the generated
      // context while retaining the normal declaration-integrity check for
      // Material-derived ornaments.
      if (prov.source == NoteSource::Compose) {
        sub_prov.has_authored_note = true;
        sub_prov.authored_start_tick = note.start_tick;
        sub_prov.authored_duration = note.duration;
        sub_prov.authored_pitch = note.pitch;
      }
      sub_prov.satisfied_rules |= ruleBitMask(RuleBit::OrnamentRealized);
      out_prov.push_back(sub_prov);
    }
  }

  result.notes = std::move(out_notes);
  result.provenance = std::move(out_prov);

  // Re-render tracks from the ornamented note list so the per-voice copies
  // mirror result.notes exactly (the Renderer groups by voice and clamps
  // same-voice overlap; it never moves pitch or onset).
  result.tracks = Renderer{}.render(result.notes);

  // Refresh the embedded texture metrics so they describe the FINAL
  // (ornamented) note list: downstream JSON consumers recompute metrics from
  // the emitted notes and must see the same values.
  if (!result.validation.texture_metrics.empty()) {
    result.validation.texture_metrics.clear();
    result.validation.texture_metrics.push_back(computeTextureMetrics(result.notes));
  }
  // The strong-beat tally is refreshed the same way, keeping the composed entry intact.
  if (!result.validation.strong_beat_tally.empty() && params.harmonic_plan != nullptr) {
    auto& tallies = result.validation.strong_beat_tally;
    tallies.erase(std::remove_if(tallies.begin(), tallies.end(),
                                 [](const StrongBeatTally& tally) {
                                   return tally.surface == StrongBeatSurface::Shipped;
                                 }),
                  tallies.end());
    static const std::vector<PedalPointDecl> kNoPedals;
    StrongBeatTally shipped = computeStrongBeatTally(
        result.notes, result.provenance, *params.harmonic_plan, declared_suspensions,
        params.pedal_points != nullptr ? *params.pedal_points : kNoPedals);
    shipped.surface = StrongBeatSurface::Shipped;
    tallies.push_back(shipped);
  }
}

}  // namespace bach::composer
