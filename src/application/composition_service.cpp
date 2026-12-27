#include "application/composition_service.h"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <utility>

#include "composer/compass_placement.h"
#include "composer/counterpoint_budget.h"
#include "composer/expression_events.h"
#include "composer/figuration_palette.h"
#include "composer/form_director.h"
#include "composer/harness_fixture.h"
#include "composer/json_export.h"
#include "composer/ornament_pass.h"
#include "composer/renderer.h"
#include "composer/validator.h"
#include "core/instrument_program.h"
#include "core/pitch_utils.h"
#include "core/rng_util.h"
#include "midi/midi_writer.h"
#include "midi/velocity_curve.h"

namespace bach::application {
namespace {

void mergeControlChanges(std::vector<CcEvent>* events) {
  if (events == nullptr || events->empty())
    return;
  std::stable_sort(events->begin(), events->end(), [](const CcEvent& lhs, const CcEvent& rhs) {
    if (lhs.tick != rhs.tick)
      return lhs.tick < rhs.tick;
    return lhs.controller < rhs.controller;
  });
  std::vector<CcEvent> merged;
  merged.reserve(events->size());
  for (const CcEvent& event : *events) {
    if (!merged.empty() && merged.back().tick == event.tick &&
        merged.back().controller == event.controller) {
      merged.back().value = std::max(merged.back().value, event.value);
    } else {
      merged.push_back(event);
    }
  }
  *events = std::move(merged);
}

std::uint32_t totalTicks(const std::vector<NoteEvent>& notes) {
  std::uint32_t result = 0;
  for (const auto& note : notes) {
    result = std::max(result, note.start_tick + note.duration);
  }
  return result;
}

bool hasContrastingFugueSection(FormType form) {
  return form == FormType::PreludeAndFugue || form == FormType::ToccataAndFugue ||
         form == FormType::FantasiaAndFugue;
}

void appendSectionTempoChanges(std::vector<TempoEvent>* events, FormType form,
                               const std::vector<Tick>& cadence_ticks, Tick ticks_per_bar,
                               std::uint32_t total_ticks, std::uint16_t bpm) {
  if (events == nullptr || !hasContrastingFugueSection(form) || ticks_per_bar == 0 ||
      total_ticks == 0) {
    return;
  }
  const std::uint16_t fugue_bpm =
      static_cast<std::uint16_t>(std::max(1, (static_cast<int>(bpm) * 108 + 50) / 100));
  for (const Tick cadence_tick : cadence_ticks) {
    const Tick boundary = cadence_tick + ticks_per_bar;
    if (boundary > 0 && boundary < total_ticks) {
      events->push_back({boundary, fugue_bpm});
      return;
    }
  }
}

// Tempo of the last event at or before `tick`; `fallback` when none precede it.
std::uint16_t tempoInForceAt(const std::vector<TempoEvent>& events, Tick tick,
                             std::uint16_t fallback) {
  std::uint16_t bpm = fallback;
  Tick best_tick = 0;
  for (const TempoEvent& event : events) {
    if (event.tick <= tick && event.tick >= best_tick) {
      bpm = event.bpm;
      best_tick = event.tick;
    }
  }
  return bpm;
}

void sortTempoEvents(std::vector<TempoEvent>* events) {
  if (events == nullptr) {
    return;
  }
  std::stable_sort(
      events->begin(), events->end(),
      [](const TempoEvent& left, const TempoEvent& right) { return left.tick < right.tick; });
  events->erase(std::unique(events->begin(), events->end(),
                            [](const TempoEvent& left, const TempoEvent& right) {
                              return left.tick == right.tick;
                            }),
                events->end());
}

// Registration level shift for one character, in CC#7 steps. Terraced dynamics
// are a choice of stops made before the piece starts, so a character is loud or
// soft by being drawn on a bigger or smaller registration -- the whole curve
// moves and its shape does not. Severe is the reference the design values were
// written for.
int characterRegistrationOffset(SubjectCharacter character) {
  switch (character) {
    case SubjectCharacter::Noble:
      return 5;  // Full principal chorus.
    case SubjectCharacter::Severe:
      return 0;
    case SubjectCharacter::Playful:
      return -7;  // A light registration: one 8' with a 4' above it.
    case SubjectCharacter::Restless:
      return 2;  // Forward of the reference without reaching the plenum.
  }
  return 0;
}

}  // namespace

PerformanceProfile resolvePerformanceProfile(FormType form, InstrumentType instrument) {
  PerformanceProfile profile;
  profile.registration_terraces =
      instrument == InstrumentType::Organ || instrument == InstrumentType::Harpsichord;
  profile.continuous_expression = instrument == InstrumentType::Piano ||
                                  instrument == InstrumentType::Violin ||
                                  instrument == InstrumentType::Cello;
  switch (form) {
    case FormType::TrioSonata:
      profile.final_ritardando = composer::RitardandoStyle::None;
      break;
    case FormType::Fugue:
      profile.final_ritardando = composer::RitardandoStyle::Gentle;
      break;
    case FormType::ToccataAndFugue:
    case FormType::FantasiaAndFugue:
      profile.final_ritardando = composer::RitardandoStyle::Rhetorical;
      break;
    case FormType::PreludeAndFugue:
    case FormType::ChoralePrelude:
    case FormType::Passacaglia:
    case FormType::CelloPrelude:
    case FormType::Chaconne:
    case FormType::GoldbergVariations:
      profile.final_ritardando = composer::RitardandoStyle::Gentle;
      break;
  }
  return profile;
}

void resolveDefaults(CompositionRequest* request) {
  if (request != nullptr && request->bpm == 0) {
    request->bpm = kDefaultBpm;
  }
}

CompositionStatus compose(const CompositionRequest& request, CompositionProduct* out) {
  if (!out) {
    return CompositionStatus::InvalidArgument;
  }
  *out = CompositionProduct{};
  // The wave's veto counters are a per-thread accumulator; compose() is the
  // per-piece boundary, so clearing here is what makes the snapshot below
  // describe this piece and not every piece the process built before it.
  composer::waveVetoStats().reset();
  CompositionRequest effective = request;
  resolveDefaults(&effective);
  out->form = effective.form;
  out->key = effective.key;
  out->character = effective.character;
  out->scale = effective.scale;
  out->bpm = effective.bpm;
  out->seed = effective.seed == 0 ? rng::generateRandomSeed() : effective.seed;
  out->instrument = effective.instrument_specified ? effective.instrument
                                                   : defaultInstrumentForForm(effective.form);
  out->performance_profile = resolvePerformanceProfile(effective.form, out->instrument);
  out->form_display = formTypeToDisplayString(effective.form);

  if (!composer::isFormCharacterCompatible(effective.form, effective.character)) {
    out->status = CompositionStatus::IncompatibleCharacter;
    return out->status;
  }
  if (effective.instrument_specified &&
      !isInstrumentCompatibleWithForm(effective.form, effective.instrument)) {
    out->status = CompositionStatus::IncompatibleInstrument;
    return out->status;
  }

  out->resolved_bars =
      composer::resolveBars(effective.form, effective.scale, effective.target_bars);
  composer::ComposeRequest compose_request;
  compose_request.form = effective.form;
  compose_request.is_minor = effective.key.is_minor;
  compose_request.tonic = effective.key.tonic;
  compose_request.character = effective.character;
  compose_request.target_bars = out->resolved_bars;
  compose_request.seed = out->seed;
  compose_request.enable_free_counterpoint = effective.enable_free_counterpoint;

  composer::HarnessFixture fixture;
  const auto director_status = composer::buildFormFixture(compose_request, &fixture);
  if (director_status == composer::FormDirectorStatus::IncompatibleCharacter) {
    out->status = CompositionStatus::IncompatibleCharacter;
    return out->status;
  }
  if (director_status == composer::FormDirectorStatus::FreeCounterpointUnavailable) {
    out->status = CompositionStatus::FreeCounterpointUnavailable;
    return out->status;
  }
  if (director_status != composer::FormDirectorStatus::Ok) {
    out->status = CompositionStatus::InvalidForm;
    return out->status;
  }

  out->composition =
      composer::Composer{}.run(fixture.material, fixture.harmony, fixture.voice_plan);
  // Only the form builders drive the figuration wave, so the counters are
  // already final once buildFormFixture has returned.
  out->composition.validation.wave_veto = composer::waveVetoStats();
  out->generated_json =
      composer::emitGeneratedJson(out->composition.notes, out->composition.validation);
  out->provenance_json = composer::emitProvenanceJson(out->composition.provenance);
  if (out->composition.validation.status != composer::ValidationStatus::Ok) {
    out->diagnostic_json = composer::emitDiagnosticJson(
        out->composition.notes, out->composition.provenance, out->composition.validation);
    out->status = CompositionStatus::GenerationFailed;
    return out->status;
  }

  const Tick ticks_per_bar = fixture.harmony.ticksPerBar();
  out->total_ticks = totalTicks(out->composition.notes);

  composer::OrnamentParams ornament;
  ornament.character = effective.character;
  ornament.instrument = out->instrument;
  ornament.tonic = effective.key.tonic;
  ornament.mode =
      effective.key.is_minor ? composer::detail::Mode::Minor : composer::detail::Mode::Major;
  ornament.seed = out->seed;
  ornament.bpm = effective.bpm;
  composer::resolveFixtureOrnamentContext(fixture, effective.form, out->total_ticks, &ornament);
  composer::applyOrnamentPass(out->composition, ornament, fixture.material.suspension_patterns);
  // Vertical counterpoint findings are exempted from `failures` at the recorder
  // whenever every operand is an immutable carrier, which is every note the
  // shipped forms emit. Gating the per-rule totals is what lets those findings
  // stop a piece again: a rule this form no longer breaks anywhere fails on the
  // first match, while one it still breaks stays measured until it is repaired.
  const auto validateFinal = [&](const composer::ComposeResult& composition) {
    composer::ValidationReport report =
        composer::Validator{}.validate(composition.notes, composition.provenance, fixture.harmony,
                                       fixture.material, composer::ValidationScope::FinalScore);
    composer::applyCounterpointBudget(effective.form, &report);
    return report;
  };
  // Placed before FinalScore validation: an octave it moves changes intervals
  // the validator reads, and the report must describe the notes that sound.
  std::optional<composer::ValidationReport> placed_validation;
  const auto placement = composer::placeInOutputCompass(
      &out->composition, &fixture.material, fixture.harmony, effective.key.tonic, out->instrument,
      ticks_per_bar, [&](const composer::ComposeResult& placed) {
        composer::ValidationReport report = validateFinal(placed);
        if (!report.failures.empty())
          return false;
        placed_validation = std::move(report);
        return true;
      });
  if (!placement) {
    out->status = CompositionStatus::MidiFailed;
    return out->status;
  }
  out->output_octave_shift = placement->octave_shift;
  out->final_validation = placement->displaced_notes > 0 ? std::move(*placed_validation)
                                                         : validateFinal(out->composition);
  const int sounding_shift =
      keyTranspositionSemitones(effective.key.tonic) + out->output_octave_shift;
  composer::requireInsideCompass(out->composition.notes, out->instrument, sounding_shift,
                                 &out->final_validation);
  if (!out->final_validation.failures.empty()) {
    out->final_validation.status = composer::ValidationStatus::FailedSpan;
  }
  // The final report measured the shipped notes only; the composed tally was taken
  // before the ornament pass and travels with it.
  for (const auto& tally : out->composition.validation.strong_beat_tally) {
    if (tally.surface == composer::StrongBeatSurface::Composed) {
      auto& tallies = out->final_validation.strong_beat_tally;
      tallies.insert(tallies.begin(), tally);
    }
  }
  // After the wholesale assignment above and the budget pass, and before every
  // emitGeneratedJson call that carries `final_validation`.
  out->final_validation.wave_veto = composer::waveVetoStats();
  // The figure is only meaningful against the compass the output is placed in, which is
  // judged on sounding pitches: key transposition plus the output octave displacement.
  for (auto& metrics : out->final_validation.texture_metrics) {
    metrics.compass_violation_count =
        composer::countCompassViolations(out->composition.notes, out->instrument, sounding_shift);
  }
  if (out->final_validation.status != composer::ValidationStatus::Ok) {
    out->generated_json =
        composer::emitGeneratedJson(out->composition.notes, out->final_validation);
    out->provenance_json = composer::emitProvenanceJson(out->composition.provenance);
    out->diagnostic_json = composer::emitDiagnosticJson(
        out->composition.notes, out->composition.provenance, out->final_validation);
    out->status = CompositionStatus::FinalValidationFailed;
    return out->status;
  }
  // The composer deliberately emits instrument-neutral notes. Apply the
  // phrase-aware velocity curve only after FinalScore validation (velocity is
  // not a contrapuntal input), then re-render so MIDI and public event JSON
  // expose the same updated note attributes. This preserves pitch/onset/order
  // and therefore provenance index alignment.
  std::vector<Tick> cadence_ticks;
  cadence_ticks.reserve(fixture.harmony.cadences.size());
  for (const auto& cadence : fixture.harmony.cadences) {
    cadence_ticks.push_back(cadence.tick);
  }
  const TimeSignature time_signature{fixture.harmony.ts_numerator, fixture.harmony.ts_denominator};
  applyVelocityCurve(out->composition.notes, out->instrument, cadence_ticks, time_signature,
                     fixture.harmony.meter_profile);
  // The notated lengths, kept before the touch shortens them. The exported
  // report carries the validator's texture figures, and those measure how many
  // voices the piece has sounding, not how long a player holds them: reading an
  // articulated array would report a thinner texture than the one composed.
  // Everything that is played -- MIDI, tracks, the public event stream -- takes
  // the released lengths instead.
  const std::vector<NoteEvent> notated = out->composition.notes;
  // Touch belongs to this stage and for the same reason velocity does: an early
  // release is how the piece is played, not what is written, and letting a
  // vertical rule read one would turn an articulated line into a line of rests.
  composer::applyArticulation(fixture.articulation_plan, &out->composition.notes,
                              &out->composition.provenance);
  out->composition.tracks = composer::Renderer{}.render(out->composition.notes);
  applyInstrument(out->composition.tracks, out->instrument);

  const composer::FormSpec& spec = composer::formSpec(effective.form);
  const std::uint16_t snap = spec.snap_bars == 0 ? 1 : spec.snap_bars;
  const std::size_t cycle_count = composer::macroArcCycleCount(out->resolved_bars, snap);
  // Which stops the piece is drawn on. The registration is the organ's only
  // dynamic, so without this the four characters would be played on identical
  // stops and differ in nothing an ear can hear as loudness.
  const int registration_offset = characterRegistrationOffset(effective.character);
  if (out->performance_profile.registration_terraces) {
    const Tick registration_climax =
        fixture.climax_end_tick > fixture.climax_start_tick ? fixture.climax_start_tick : 0;
    const auto plan =
        composer::buildRegistrationPlan(out->resolved_bars, cycle_count, ticks_per_bar,
                                        out->total_ticks, registration_climax, registration_offset);
    const auto terraces = composer::buildRegistrationTerraces(
        fixture.registration_step_ticks, out->total_ticks, registration_offset);
    for (auto& track : out->composition.tracks) {
      track.cc_events.insert(track.cc_events.end(), plan.begin(), plan.end());
      track.cc_events.insert(track.cc_events.end(), terraces.begin(), terraces.end());
    }
  }
  if (out->performance_profile.continuous_expression) {
    const Tick phrase_climax =
        fixture.climax_end_tick > fixture.climax_start_tick ? fixture.climax_start_tick : 0;
    const auto phrase = composer::buildPhraseDynamics(
        cycle_count, snap, ticks_per_bar, out->total_ticks, phrase_climax, registration_offset);
    for (auto& track : out->composition.tracks) {
      track.cc_events.insert(track.cc_events.end(), phrase.begin(), phrase.end());
    }
  }
  for (auto& track : out->composition.tracks) {
    mergeControlChanges(&track.cc_events);
  }

  out->tempo_events.push_back({0, effective.bpm});
  appendSectionTempoChanges(&out->tempo_events, effective.form, fixture.section_cadence_ticks,
                            ticks_per_bar, out->total_ticks, effective.bpm);
  // The ritardando steps are percentages of the tempo in force where it starts,
  // which is the section tempo when a contrasting fugue section precedes it.
  const Tick ritard_start = out->total_ticks > 2 * ticks_per_bar
                                ? out->total_ticks - 2 * ticks_per_bar
                                : out->total_ticks / 2;
  const std::uint16_t ritard_bpm = tempoInForceAt(out->tempo_events, ritard_start, effective.bpm);
  const auto ritard =
      composer::buildFinalRitardando(ritard_bpm, out->total_ticks, ticks_per_bar,
                                     out->performance_profile.final_ritardando, spec.ts_numerator);
  out->tempo_events.insert(out->tempo_events.end(), ritard.begin(), ritard.end());
  sortTempoEvents(&out->tempo_events);
  out->time_signature_events.push_back({0, {spec.ts_numerator, spec.ts_denominator}});

  MidiWriter writer;
  if (writer.build(out->composition.tracks, out->tempo_events, out->time_signature_events,
                   effective.key, "", out->output_octave_shift) != MidiWriterStatus::Ok) {
    out->status = CompositionStatus::MidiFailed;
    return out->status;
  }
  out->midi_bytes = writer.toBytes();
  out->total_bars =
      ticks_per_bar == 0
          ? 0
          : static_cast<std::uint16_t>((out->total_ticks + ticks_per_bar - 1) / ticks_per_bar);

  composer::HomepageMeta meta;
  meta.form_name = formTypeToString(effective.form);
  meta.key_name = keySignatureToString(effective.key);
  meta.output_key = effective.key.tonic;
  meta.output_octave_shift = out->output_octave_shift;
  meta.bpm = effective.bpm;
  meta.seed = out->seed;
  meta.total_ticks = out->total_ticks;
  meta.total_bars = out->total_bars;
  meta.tempo_events = out->tempo_events;
  meta.time_signature_events = out->time_signature_events;
  meta.description = out->form_display + " in " + meta.key_name;
  out->homepage_events_json = composer::buildHomepageEventsJson(out->composition, meta);
  // The exported report must describe the notes exported beside it. The
  // ornament pass rewrote `composition.notes` after `composition.validation`
  // was produced, so only `final_validation` was measured on the note array
  // this document carries; the failure path above already uses it. For the same
  // reason the report carries the notated lengths: `final_validation` and the
  // texture figures inside it were measured before the touch was applied.
  out->generated_json =
      composer::emitGeneratedJson(notated, out->final_validation, out->tempo_events);
  out->provenance_json = composer::emitProvenanceJson(out->composition.provenance);
  out->status = CompositionStatus::Ok;
  return out->status;
}

}  // namespace bach::application
