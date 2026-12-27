#include "composer/form_fugue.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

#include "composer/cadenced_progression.h"
#include "composer/character_profile.h"
#include "composer/chord_voicing.h"
#include "composer/countersubject_line.h"
#include "composer/delayed_resolution.h"
#include "composer/figuration.h"
#include "composer/figuration_palette.h"
#include "composer/form_builders.h"
#include "composer/material.h"
#include "composer/material_pair_guard.h"
#include "composer/minor_material.h"
#include "composer/motif_ops.h"
#include "composer/rule_helpers.h"
#include "composer/span.h"
#include "composer/subject_catalog.h"
#include "composer/suspension_declaration.h"
#include "composer/texture_helpers.h"
#include "composer/tonal_answer.h"
#include "composer/voice_intent.h"
#include "core/basic_types.h"
#include "core/pitch_utils.h"
#include "core/seed_decision.h"

namespace bach::composer {

// ---------------------------------------------------------------------------
// Fugue family: the standalone fugue and the prelude+fugue pair.
//
// Both builders are dedicated assemblers. They honour ResolvedRequest length, mode, character,
// and the arc curve. The fugue is the flagship form, so it is built from a
// fixed exposition + a variable number of repeatable device-cycles of 8 to 10
// bars + a fixed coda; the prelude+fugue pair reuses the same fugue assembly behind a
// figuration prelude.
//
// EVERY note in both forms is NoteSource::Material (verbatim carriers). At
// Generation scope the validator exempts a Material x Material pair from the
// counterpoint rules (the composer cannot edit fixed inputs), leaving
// voice_crossing as the only live inter-voice constraint. At FinalScore the
// rules do evaluate such pairs: findings are recorded as failures or
// informational and gated by the form's counterpoint budget. The builders keep
// a strict per-voice register order V0 >= V1 >= V2 at every shared tick by
// confining each voice's material to a disjoint register band.
// ---------------------------------------------------------------------------

namespace {

using detail::ChordSpec;                    // NOLINT(build/namespaces)
using detail::Mode;                         // NOLINT(build/namespaces)
using detail::scaleUp;                      // NOLINT(build/namespaces)
using detail::subjectIndexFor;              // NOLINT(build/namespaces)
using tables::kSubjectCatalogMajor;         // NOLINT(build/namespaces)
using tables::kSubjectCatalogMajorRhythms;  // NOLINT(build/namespaces)
using tables::kSubjectCatalogMinor;         // NOLINT(build/namespaces)
using tables::kSubjectCatalogMinorRhythms;  // NOLINT(build/namespaces)

constexpr Tick kQuarter = kTicksPerBeat;

#include "composer/tables/entry_plan_stats.inc"

// One subject statement is 16 catalog notes spanning 4 bars. Durations come
// from the per-mode catalog rhythm rows rather than being fixed quarters.
constexpr int kSubjectNotes = 16;
constexpr int kSubjectBars = 4;

// Per-voice register bands (MIDI). The bands are disjoint and strictly ordered
// (V0 highest, V2 lowest). Every voice's material is octave-fit so its highest
// note stays at or below the band ceiling (octaveOffsetForBand is ceiling-first).
// The V0 ceiling is the practical manual compass top used by the texture gate;
// keeping it at C6 prevents the old D7-range fixture artifact from returning.
constexpr std::array<int, 3> kBandLo = {67, 51, 33};
constexpr std::array<int, 3> kBandHi = {84, 66, 50};
// The lowest tone over the answer whose return at the third entry, three degrees up and two octaves
// down, lies in the V1 band.
constexpr int kReturningLineLo = 70;

/// @brief Append a single note to a material vector.
void addNote(std::vector<MaterialNote>& dst, Tick tick, Tick dur, int pitch) {
  MaterialNote note;
  note.start_tick = tick;
  note.duration = dur;
  note.pitch = static_cast<std::uint8_t>(std::clamp(pitch, 0, 127));
  dst.push_back(note);
}

/// @brief Convert a bar index to its starting tick.
Tick barTick(int bar) {
  return static_cast<Tick>(bar) * kTicksPerBar;
}

/// @brief Mirror a mode-diatonic line around its ambit centre in degree space.
///
/// Each note is reflected through the centre of the line's degree ambit
/// (never raw semitones): with d_i the signed diatonic degree distance from
/// the first note to note i, the mirrored distance is (d_min + d_max) - d_i,
/// so every step's direction flips while the line's lowest and highest
/// degrees simply swap in place. Mirroring around the AMBIT CENTRE (rather
/// than the first note) keeps the inverted statement in the same register as
/// the upright one: a first-note mirror hangs an ascending subject downward
/// and sinks the entry to the bottom of its voice band. Because the walk is
/// done with detail::scaleUp / detail::scaleDown in the selected mode, the
/// result stays in that modal collection; the downstream octaveOffsetForBand step
/// then places it exactly where the upright line would sit.
///
/// @param pat The 16-note mode-diatonic subject line.
/// @param mode Subject mode.
/// @return The diatonic melodic inversion of `pat`.
std::array<std::uint8_t, 16> invertDiatonicLine(const std::array<std::uint8_t, 16>& pat,
                                                Mode mode) {
  const int anchor = static_cast<int>(pat[0]);
  // Signed diatonic degree distance from the anchor to each note.
  std::array<int, 16> degrees{};
  int d_min = 0;
  int d_max = 0;
  for (std::size_t idx = 0; idx < pat.size(); ++idx) {
    const int pitch = static_cast<int>(pat[idx]);
    int steps = 0;
    int walk = std::min(anchor, pitch);
    const int top = std::max(anchor, pitch);
    while (walk < top) {
      walk = scaleUp(walk, 1, mode);
      ++steps;
    }
    degrees[idx] = (pitch >= anchor) ? steps : -steps;
    d_min = std::min(d_min, degrees[idx]);
    d_max = std::max(d_max, degrees[idx]);
  }
  // Reflect through the ambit centre: d -> (d_min + d_max) - d.
  const int mirror_sum = d_min + d_max;
  std::array<std::uint8_t, 16> inverted{};
  for (std::size_t idx = 0; idx < pat.size(); ++idx) {
    const int mirrored_degrees = mirror_sum - degrees[idx];
    const int mirrored = mirrored_degrees >= 0 ? scaleUp(anchor, mirrored_degrees, mode)
                                               : scaleDown(anchor, -mirrored_degrees, mode);
    inverted[idx] = static_cast<std::uint8_t>(std::clamp(mirrored, 0, 127));
  }
  return inverted;
}

// Major-mode middle entries rotate V / vi / IV; minor-mode entries rotate
// v / III / iv. Major stations are spelled as keys -- the entry is transposed
// into the station's own collection and arrives with its accidentals. Minor
// stations are not: the shared middle-entry rule holds every note of a
// minor-mode entry inside the home minor context, so those lines are
// degree-shifted to the station's level and the station states its chord
// rather than its key.
constexpr std::array<std::uint8_t, 3> kVoiceKeyPc = {7, 9, 5};       // V0->V, V1->vi, V2->IV.
constexpr std::array<std::uint8_t, 3> kMinorVoiceKeyPc = {7, 3, 5};  // V0->v, V1->III, V2->iv.
constexpr std::array<int, 3> kMinorVoiceDegreeShift = {4, 2, 3};
// The voice whose station takes the inverted entry: the middle voice, which
// states the mediant-related key in either mode.
constexpr int kInvertedEntryVoice = 1;

std::uint8_t middleEntryKeyPc(int voice, Mode mode) {
  const std::size_t index = static_cast<std::size_t>(voice);
  return mode == Mode::Minor ? kMinorVoiceKeyPc[index] : kVoiceKeyPc[index];
}

// The canonical countersubject is derived against the answer, the subject a
// fifth up. Up a fourth (+3 degrees, octave-fit afterwards) returns it to the
// subject's own level, where any entry's realization can then carry it.
constexpr int kAnswerToSubjectDegrees = 3;

// Section-relative first bar of the answer, and the bar where its progression
// reaches its own dominant.
constexpr int kAnswerFirstBar = 4;
constexpr int kAnswerDominantBar = kAnswerFirstBar + 2;

// Stretto canon configurations in preference order: the follower's delay in
// bars and its interval above the leader's key (octave or fifth canon). The
// first kTightStrettoConfigs are the close canons; the 3-bar octave canon
// overlaps only the subject's last bar with the follower's head, and is read
// only for a subject that combines with itself at no closer distance.
struct StrettoConfig {
  int delay_bars;
  int extra_semis;
};
constexpr std::array<StrettoConfig, 5> kStrettoConfigs = {{{1, 0}, {2, 0}, {1, 7}, {2, 7}, {3, 0}}};
constexpr std::size_t kTightStrettoConfigs = 4;

struct DevelopmentWindow {
  int entry_start = 0;    // relative bars from first_bar; valid when has_entry.
  int episode_start = 0;  // relative bars from first_bar.
  int episode_len = 0;
  bool has_entry = false;
};

// Episode length floor/ceiling: every development episode spans at least 2 and
// at most 6 bars, so a full middle-entry cycle (a 4-bar subject statement plus
// its episode) is 6..10 bars long. These bound the admissible entry interval.
constexpr int kMinEpisodeBars = 2;
constexpr int kMaxEpisodeBars = 6;

constexpr int kEntryDecileCount =
    static_cast<int>(sizeof(kEntryIntervalDeciles) / sizeof(kEntryIntervalDeciles[0]));

int adaptCorpusEntryInterval(int corpus_interval_bars) {
  // The annotation corpus's principal subjects are about two bars long while
  // this builder's subject is fixed at four. Map the corpus episode component
  // (start gap minus mean subject length) into this builder's established
  // four-to-six-bar development-episode band. This preserves lower/middle/
  // upper corpus quantiles as 8/9/10-bar cycles without overcrowding the
  // generated four-bar subjects.
  const int corpus_subject_bars = std::clamp(static_cast<int>(kSubjectLengthMeanBars + 0.5), 1, 4);
  const int corpus_episode_bars = std::max(0, corpus_interval_bars - corpus_subject_bars);
  const int corpus_tail_episode_bars =
      std::max(1, kEntryIntervalDeciles[kEntryDecileCount - 1] - corpus_subject_bars);
  constexpr int kMappedMinEpisodeBars = 4;
  constexpr int kMappedEpisodeRange = kMaxEpisodeBars - kMappedMinEpisodeBars;
  const int mapped_episode =
      kMappedMinEpisodeBars +
      (std::min(corpus_episode_bars, corpus_tail_episode_bars) * kMappedEpisodeRange +
       corpus_tail_episode_bars / 2) /
          corpus_tail_episode_bars;
  return kSubjectBars + mapped_episode;
}

/// @brief The entry interval at `slot`, a position in the corpus decile table
/// counted from the seed's own starting decile.
int entryIntervalAtSlot(std::uint32_t seed, int slot) {
  const int corpus_interval =
      kEntryIntervalDeciles[(static_cast<int>(seed % kEntryDecileCount) + slot) %
                            kEntryDecileCount];
  const int raw = adaptCorpusEntryInterval(corpus_interval);
  // Clamp only to the builder's structural episode window. The old additional
  // Q1/Q3 clamp was applied to beat-valued constants and collapsed all nine
  // deciles to two outcomes; after unit normalization it would erase the
  // corpus tail again. The corrected table now produces 8-, 9-, and 10-bar
  // cycles across a full seed/cycle rotation.
  return std::clamp(raw, kSubjectBars + kMinEpisodeBars, kSubjectBars + kMaxEpisodeBars);
}

/// @brief Lay the development out as entry cycles (a subject statement plus its
/// episode), every entry on a barline.
///
/// Cycle lengths come from the corpus interval table at every fugue length, and
/// the second cycle never repeats the first, so three or more middle entries
/// never fall on an even grid. The last cycle's episode gives way to a closing
/// entry that runs into the coda wherever the minimum episode still fits before
/// it; a remainder shorter than a subject is an episode-only window, and no
/// episode is shorter than kMinEpisodeBars.
std::vector<DevelopmentWindow> buildDevelopmentWindows(int dev_start, int fugue_bars, int coda_bars,
                                                       bool short_form, std::uint32_t seed) {
  std::vector<DevelopmentWindow> windows;
  const int dev_end = fugue_bars - coda_bars;
  int cursor = dev_start;
  // The table advances two deciles per cycle, so neighbouring cycles read
  // different regions of the distribution.
  int slot = 0;
  int previous_interval = 0;
  while (cursor < dev_end) {
    const int remaining = dev_end - cursor;
    if (short_form || remaining < kSubjectBars) {
      windows.push_back(DevelopmentWindow{0, cursor, remaining, false});
      break;
    }
    const int room = remaining - kSubjectBars;
    if (room < kMinEpisodeBars) {
      // A subject fits but no full episode after it: the entry is still taken.
      windows.push_back(DevelopmentWindow{cursor, cursor + kSubjectBars, room, true});
      break;
    }

    int interval = entryIntervalAtSlot(seed, slot);
    // The second cycle reads ahead to the table's next different length; the
    // cycles after it keep their own table positions.
    const bool second_cycle = windows.size() == 1;
    for (int step = 1; second_cycle && step < kEntryDecileCount && interval == previous_interval;
         ++step) {
      interval = entryIntervalAtSlot(seed, slot + step);
    }
    slot += 2;
    int episode_len = std::min(interval - kSubjectBars, room);
    // An episode that would strand less than a subject before the coda shortens
    // to leave exactly one, unless that repeats the previous cycle's length.
    const int closing_episode = room - kSubjectBars;
    if (room - episode_len < kSubjectBars && closing_episode >= kMinEpisodeBars &&
        kSubjectBars + closing_episode != previous_interval) {
      episode_len = closing_episode;
    }
    // What this episode leaves before the coda must not end in an episode
    // shorter than the minimum, alone or behind the closing entry: the episode
    // takes the stray bar, or gives one up where it is already at its maximum.
    const int left = room - episode_len;
    const int stray = left % kSubjectBars;
    if (left < kSubjectBars + kMinEpisodeBars && stray > 0 && stray < kMinEpisodeBars) {
      episode_len = (episode_len + stray <= kMaxEpisodeBars)
                        ? episode_len + stray
                        : episode_len - (kMinEpisodeBars - stray);
    }
    previous_interval = interval;
    windows.push_back(DevelopmentWindow{cursor, cursor + kSubjectBars, episode_len, true});
    cursor += kSubjectBars + episode_len;
  }
  return windows;
}

// The fugue family is built as a strict three-voice texture.
constexpr VoiceId kFugueVoices = 3;

/// @brief Append a window-sliced verbatim carrier span.
void pushSpan(FugueAssembly& asm_ctx, VoiceId voice, int first_bar, int last_bar,
              VoiceIntent intent) {
  Span span;
  span.id = (*asm_ctx.next_id)++;
  span.start_tick = barTick(first_bar);
  span.end_tick = barTick(last_bar + 1);
  span.voice = voice;
  span.intent = intent;
  span.subdivision = Subdivision::Quarter;  // unused by verbatim replay.
  asm_ctx.out->voice_plan.spans.push_back(span);
}

void coalesceConsecutiveSamePitch(std::vector<MaterialNote>& notes) {
  if (notes.empty()) {
    return;
  }
  std::vector<MaterialNote> merged;
  merged.reserve(notes.size());
  for (const auto& note : notes) {
    if (!merged.empty() && merged.back().pitch == note.pitch &&
        merged.back().start_tick + merged.back().duration == note.start_tick) {
      merged.back().duration += note.duration;
      continue;
    }
    merged.push_back(note);
  }
  notes = std::move(merged);
}

/// @brief The tone a line sounds at each sixteenth of [start, end), repeats
/// merged: the line at the finest stride the later voices' guards read.
std::vector<MaterialNote> sixteenthReduction(const std::vector<MaterialNote>& line, Tick start,
                                             Tick end) {
  constexpr Tick kSixteenth = kTicksPerBeat / 4;
  std::vector<MaterialNote> reduced;
  for (Tick tick = start; tick < end; tick += kSixteenth) {
    const int pitch = soundingMaterialPitch(line, tick);
    if (pitch < 0) {
      continue;
    }
    if (!reduced.empty() && static_cast<int>(reduced.back().pitch) == pitch &&
        reduced.back().start_tick + reduced.back().duration == tick) {
      reduced.back().duration += kSixteenth;
      continue;
    }
    MaterialNote note;
    note.start_tick = tick;
    note.duration = kSixteenth;
    note.pitch = static_cast<std::uint8_t>(pitch);
    reduced.push_back(note);
  }
  return reduced;
}

/// @brief Add one figuration accompaniment span over [first_bar, last_bar].
///
/// Creates one FigurationSection whose window exactly matches the span (the
/// FigurationCarrier dispatch matches sections by exact window) and a matching
/// FigurationCarrier span. The bars open on chord tones drawn from `chords`,
/// which is indexed by the SECTION-RELATIVE bar (absolute bar - `plan_base`).
void addFigurationSpan(FugueAssembly& asm_ctx, VoiceId voice, int first_bar, int last_bar,
                       const std::vector<ChordSpec>& chords, int plan_base, Mode mode,
                       int notes_per_beat, int offset, bool is_pedal_prep = false,
                       bool cadential_close_last_bar = false) {
  FigurationSection section;
  section.voice = voice;
  section.start_tick = barTick(first_bar);
  section.end_tick = barTick(last_bar + 1);
  section.is_pedal_prep = is_pedal_prep;
  // Running anchor threaded across the section's bars so consecutive bar-edge
  // anchors chain stepwise (no leap at the bar boundary). Seeded by the first
  // bar's centre inside appendFigurationWaveBar (prev_anchor <= 0).
  int prev_anchor = 0;
  for (int bar = first_bar; bar <= last_bar; ++bar) {
    // When requested, the span's final bar closes on a held mid-bar anchor so
    // the ornament pass has a strong-beat quarter-or-longer top note for the
    // mandatory section-cadence trill.
    const bool cadential_close = cadential_close_last_bar && (bar == last_bar);
    const ChordSpec& chord = chords[static_cast<std::size_t>(bar - plan_base)];
    int entry_anchor = prev_anchor;
    const std::size_t heads_before = section.off_chord_anchor_ticks.size();
    const WaveVetoStats before = waveVetoStats();
    appendFigurationWaveBar(asm_ctx.theme_tones, section, bar, voice, chord, mode, notes_per_beat,
                            offset, prev_anchor, kBandLo[voice], kBandHi[voice], kFugueVoices,
                            cadential_close, &asm_ctx.out->harmony);
    if (section.off_chord_anchor_ticks.size() == heads_before)
      continue;
    // The line only reads the other voices, so the same registry serves the bar built again.
    OnChordBar on_chord;
    on_chord.off_chord_stats = waveVetoStats();
    waveVetoStats() = before;
    ThemeToneRegistry registry = asm_ctx.theme_tones;
    on_chord.section.voice = voice;
    on_chord.section.start_tick = barTick(bar);
    on_chord.section.end_tick = barTick(bar + 1);
    appendFigurationWaveBar(registry, on_chord.section, bar, voice, chord, mode, notes_per_beat,
                            offset, entry_anchor, kBandLo[voice], kBandHi[voice], kFugueVoices,
                            cadential_close, &asm_ctx.out->harmony, /*head_on_chord=*/true);
    on_chord.on_chord_stats = waveVetoStats();
    waveVetoStats() = on_chord.off_chord_stats;
    asm_ctx.on_chord_bars.push_back(std::move(on_chord));
  }
  coalesceConsecutiveSamePitch(section.notes);
  asm_ctx.out->material.figuration_sections.push_back(section);
  pushSpan(asm_ctx, voice, first_bar, last_bar, VoiceIntent::FigurationCarrier);
}

// --- Fugue tonal plan --------------------------------------------------------
// The fugue's harmony is a piece-level tonal design rather than a rotating
// 4-bar loop: every region states the function the form assigns to it.
//   exposition    subject / third-entry bars affirm the home key; the answer
//                 bars sit on the dominant (the real answer IS the dominant
//                 statement).
//   middle entry  the 4 entry bars state the entry's related key with one
//                 neighbouring pre-dominant colour.
//   episode       a diatonic descending-fifths chain constructed BACKWARD from
//                 the next station's key, so every episode drives into the
//                 following entry (or the coda's home return) instead of
//                 circling a generic loop.
//   pedal cycle   dominant prolongation under the held pedal.
//   coda          home cadence (the final two bars stay pinned V -> I).
// Every chord is spelled inside the working diatonic vocabulary (major: the
// diatonic triads with the B-rooted diminished folded out of the chain; minor:
// the harmonic-minor vocabulary kHarmonyPatternsMinor speaks -- i / III / iv /
// V / VI / VII), so figuration anchored on these chords keeps the
// figuration-stays-diatonic contract.

/// @brief Diatonic triad quality for a chord root in the home key.
ChordSpec diatonicChord(int root_pc, Mode mode) {
  const bool minor_triad = (mode == Mode::Minor) ? (root_pc == 0 || root_pc == 5)
                                                 : (root_pc == 2 || root_pc == 4 || root_pc == 9);
  return ChordSpec{static_cast<std::uint8_t>(root_pc), minor_triad};
}

/// @brief Root of the diatonic chord a fifth above `root_pc` (its predecessor
/// in a descending-fifths chain).
///
/// Major walks the closed cycle C<-G<-Dm<-Am<-Em<-F<-C (the B-rooted
/// diminished link is folded into an F->Em step, which keeps every chain chord
/// a representable diatonic triad); minor walks i<-V<-VI<-III<-VII<-iv<-i, the
/// lament circle with the harmonic-minor dominant. Roots outside the cycle
/// (the minor-mode vi station) enter through the dominant.
int fifthAboveRoot(int root_pc, Mode mode) {
  if (mode == Mode::Minor) {
    switch (root_pc) {
      case 0:
        return 7;
      case 7:
        return 8;
      case 8:
        return 3;
      case 3:
        return 10;
      case 10:
        return 5;
      case 5:
        return 0;
      default:
        return 7;
    }
  }
  switch (root_pc) {
    case 0:
      return 7;
    case 7:
      return 2;
    case 2:
      return 9;
    case 9:
      return 4;
    case 4:
      return 5;
    case 5:
      return 0;
    default:
      return 7;
  }
}

/// @brief Whether a related key is itself minor (the relative minor station).
bool isRelatedKeyMinor(std::uint8_t key_pc, Mode mode) {
  if (mode == Mode::Minor) {
    return key_pc == 5;
  }
  return key_pc == 9;
}

/// @brief How a middle entry is realized from the subject: a degree shift
/// inside the home collection, then a real transposition into `key`.
struct StationRealization {
  KeyContext key;
  int degree_shift = 0;
};

/// @brief The one derivation of a station's local key, read by the entry, the
/// countersubject restated against it and the modulation declared around it.
///
/// Major stations are spelled as their own keys. Minor stations stay in the
/// home collection at the station's degree, so their key is the home key and
/// they declare no modulation.
StationRealization stationRealization(int carry_voice, Mode mode) {
  const std::size_t index = static_cast<std::size_t>(carry_voice);
  if (mode == Mode::Minor) {
    return {KeyContext{0, true}, kMinorVoiceDegreeShift[index]};
  }
  const std::uint8_t key_pc = kVoiceKeyPc[index];
  return {KeyContext{key_pc, isRelatedKeyMinor(key_pc, mode)}, 0};
}

/// @brief The voice carrying a cycle's entry.
///
/// The pedal cycle's station is a dominant prolongation, so its entry always
/// states in the dominant on V0: a vi or IV rotation would stamp a foreign-key
/// subject over the held dominant, and a V2 carry would push the pedal into the
/// middle voice while the bass walks underneath it.
///
/// The rotation is therefore counted back from the pedal cycle, which lands V0
/// on it without displacing another voice's turn and never hands two
/// neighbouring entries to one voice. Of the two orders the lower voices can
/// take, the one that would open the development on V2 -- the voice that closed
/// the exposition -- is not used; where neither does, a seed draw picks.
/// A development without a pedal cycle holds at most one entry and states it
/// on V0.
int carryVoiceFor(int cycle, int pedal_cycle, std::uint32_t seed) {
  const int cycles_before_pedal = ((pedal_cycle - cycle) % 3 + 3) % 3;
  if (pedal_cycle < 0 || cycles_before_pedal == 0) {
    return 0;
  }
  // The descending order carries a cycle on the voice numbered by its distance
  // from the pedal, the ascending order on the other lower voice.
  const int opening_distance = pedal_cycle % 3;
  const bool descending = opening_distance == 0
                              ? rng::seedChoice(seed, rng::SeedDecision::kCarryVoiceStart, 2) == 0
                              : opening_distance == 1;
  return descending ? cycles_before_pedal : 3 - cycles_before_pedal;
}

/// @brief 4-bar harmonic progression for an entry window, keyed by the entry's
/// related key (home / V / vi / IV).
///
/// A spelled station opens on the tonic both keys share (so the bar still
/// serves as the pivot), passes through a pre-dominant, and reaches the
/// station's OWN dominant before returning to it. That dominant is the only
/// chord in the window that distinguishes the station from the home key:
/// supporting the entry entirely out of the home vocabulary leaves the whole
/// window inside the intersection of the two keys, where nothing says which one
/// is sounding, and the entry's accidentals then have to carry the modulation
/// alone against an accompaniment that contradicts them. Its root stays inside
/// the home scale, so the chord is still labelled as a degree of the home key
/// -- a secondary dominant, which is what it is.
///
/// The minor stations keep their home-vocabulary support: their entries are
/// degree-shifted inside the home collection, so a chord from the station's own
/// key would sound against a line that never left home. The v station's chord
/// is therefore the minor v: its entry carries the lowered seventh, which the
/// major dominant's leading tone would contradict. The minor-mode vi entry
/// (a degree-shifted line whose pitch set is the home MAJOR scale) gets
/// dominant-set support: V is the only minor-vocabulary triad fully inside that
/// line's pitch world.
std::array<ChordSpec, 4> entryProgression(std::uint8_t key_pc, Mode mode) {
  if (mode == Mode::Minor) {
    switch (key_pc) {
      case 7:
        return {{{7, true}, {0, true}, {8, false}, {7, true}}};
      case 3:
        // The III-related subject is degree-shifted inside C minor rather
        // than chromatically transposed. Support it with the home dominant:
        // this preserves its shared pitch collection and gives the entry the
        // same dominant arrival as the v station instead of falsely resetting
        // the tonal plan to I.
        return {{{7, false}, {0, true}, {7, false}, {7, false}}};
      case 9:
        return {{{7, false}, {0, true}, {7, false}, {7, false}}};
      case 5:
        return {{{5, true}, {0, true}, {10, false}, {5, true}}};
      default:
        return {{{0, true}, {5, true}, {7, false}, {0, true}}};
    }
  }
  switch (key_pc) {
    case 7:
      return {{{7, false}, {0, false}, {2, false}, {7, false}}};
    case 9:
      return {{{9, true}, {2, true}, {4, false}, {9, true}}};
    case 5:
      return {{{5, false}, {2, true}, {0, false}, {5, false}}};
    default:
      return {{{0, false}, {5, false}, {7, false}, {0, false}}};
  }
}

/// @brief Build the fugue's per-bar chord plan from its tonal stations.
///
/// `windows` / `pedal_cycle` / `carry_voices` (one per window) are the
/// already-computed development layout; bars
/// are section-relative. Entry windows take their key's progression (the pedal
/// cycle takes dominant prolongation instead), episode windows take the
/// backward descending-fifths chain into the next station, and the coda takes
/// the home progression. The caller pins the final V -> I afterwards.
std::vector<ChordSpec> buildFugueTonalPlan(int bars, Mode mode, int exposition_bars, int coda_bars,
                                           const std::vector<DevelopmentWindow>& windows,
                                           int pedal_cycle, const std::vector<int>& carry_voices) {
  const bool minor = (mode == Mode::Minor);
  std::vector<ChordSpec> plan(static_cast<std::size_t>(bars), ChordSpec{0, minor});
  const auto home_prog = entryProgression(0, mode);
  // The answer is a real transposition, so it takes the home progression a fifth up. The v
  // station's own row serves entries that stay in the home collection.
  auto answer_prog = home_prog;
  for (ChordSpec& chord : answer_prog)
    chord.root_pc = static_cast<std::uint8_t>((chord.root_pc + 7) % 12);
  for (int bar = 0; bar < std::min(bars, exposition_bars); ++bar) {
    const bool answer_bars = (bar >= kAnswerFirstBar && bar < kAnswerFirstBar + kSubjectBars);
    plan[static_cast<std::size_t>(bar)] =
        answer_bars ? answer_prog[static_cast<std::size_t>(bar - kAnswerFirstBar)]
                    : home_prog[static_cast<std::size_t>(bar % 4)];
  }
  // Pass 1: station chords (entries and the coda), so every episode's target
  // bar is already filled when the chains are built.
  for (int cycle = 0; cycle < static_cast<int>(windows.size()); ++cycle) {
    const DevelopmentWindow& window = windows[static_cast<std::size_t>(cycle)];
    if (!window.has_entry) {
      continue;
    }
    const std::uint8_t key_pc =
        middleEntryKeyPc(carry_voices[static_cast<std::size_t>(cycle)], mode);
    // The pedal window prolongs the dominant by alternating V with the tonic
    // 6/4 colour over the held pedal (the textbook dominant-pedal harmony). In
    // minor the dominant is the minor v, the chord of the v-station entry the
    // pedal carries.
    // The alternation also keeps the counterline's admissible chord-tone set
    // wide: a window of straight V chords starves the wave against the
    // entry's subject tail (two-tone wobble).
    const std::array<ChordSpec, 4> prog =
        (cycle == pedal_cycle)
            ? std::array<ChordSpec, 4>{{{7, minor}, {0, minor}, {7, minor}, {0, minor}}}
            : entryProgression(key_pc, mode);
    for (int k = 0; k < kSubjectBars && window.entry_start + k < bars; ++k) {
      plan[static_cast<std::size_t>(window.entry_start + k)] = prog[static_cast<std::size_t>(k)];
    }
  }
  for (int k = 0; k < coda_bars && k < 4; ++k) {
    const int bar = bars - coda_bars + k;
    if (bar >= 0 && bar < bars) {
      plan[static_cast<std::size_t>(bar)] = home_prog[static_cast<std::size_t>(k)];
    }
  }
  // Pass 2: episode chains, in reverse window order. Each chain is built
  // backward from the root of the chord on the bar RIGHT AFTER the episode --
  // the next entry's opening chord, the coda's home return, or (for an episode
  // followed by a trailing episode-only window) that window's first chain
  // chord, which the reverse order has already placed. Reading the actual next
  // bar keeps consecutive episodes one unbroken chain.
  for (int cycle = static_cast<int>(windows.size()) - 1; cycle >= 0; --cycle) {
    const DevelopmentWindow& window = windows[static_cast<std::size_t>(cycle)];
    const int after_end = window.episode_start + window.episode_len;
    int root = (after_end < bars)
                   ? static_cast<int>(plan[static_cast<std::size_t>(after_end)].root_pc)
                   : 0;
    for (int k = window.episode_len - 1; k >= 0; --k) {
      root = fifthAboveRoot(root, mode);
      if (window.episode_start + k < bars) {
        plan[static_cast<std::size_t>(window.episode_start + k)] = diatonicChord(root, mode);
      }
    }
  }
  return plan;
}

/// @brief Emit the HarmonicPlan ChordEvents from a per-bar chord plan.
void emitHarmony(HarnessFixture& out, const std::vector<ChordSpec>& plan, Mode mode, int base_bar) {
  out.harmony.tonic_pc = 0;
  out.harmony.is_minor = (mode == Mode::Minor);
  for (std::size_t bar = 0; bar < plan.size(); ++bar) {
    ChordEvent chord;
    chord.start_tick = barTick(base_bar + static_cast<int>(bar));
    chord.root_pc = plan[bar].root_pc;
    if (plan[bar].seventh) {
      chord.quality = plan[bar].minor ? ChordQuality::Minor7 : ChordQuality::Dominant7;
    } else {
      chord.quality = plan[bar].minor ? ChordQuality::Minor : ChordQuality::Major;
    }
    out.harmony.chords.push_back(chord);
  }
}

/// @brief Whether a station's entry is prepared by its own secondary dominant
/// (V/X -> X). This is chord preparation only; whether the station also
/// declares a key area is stationRealization's to say.
bool isTonicizedStation(std::uint8_t key_pc, Mode mode) {
  if (mode == Mode::Minor) {
    return key_pc == 7 || key_pc == 5;
  }
  return key_pc == 7 || key_pc == 9 || key_pc == 5;
}

/// @brief Whether a development entry takes the V/X -> X approach in the two
/// bars before it: a tonicized station, not the pedal cycle, whose approach bars
/// clear the exposition (an entry that follows the exposition directly has no
/// episode in front of it).
bool takesRelatedKeyApproach(const DevelopmentWindow& window, int cycle, int pedal_cycle,
                             int carry_voice, Mode mode, int exposition_bars) {
  return window.has_entry && cycle != pedal_cycle &&
         isTonicizedStation(middleEntryKeyPc(carry_voice, mode), mode) &&
         relatedKeyApproachClearsExposition(window.entry_start, exposition_bars);
}

/// @brief `pitch` with scale degrees 6 and 7 spelled for where it sounds: by
/// the chord at `tick` and, for its own letter, by the tone of the line it is
/// set against (`sounding`, negative when it is set against none).
int spellAgainstHarmony(const HarmonicPlan& harmony, int pitch, Tick tick, int sounding) {
  const KeyContext local = localKeyAt(harmony, tick);
  const Mode local_mode = local.is_minor ? Mode::Minor : Mode::Major;
  const detail::PcMask context = detail::withSoundingTone(rule_helpers::chordPcsAt(harmony, tick),
                                                          sounding, local.tonic_pc, local_mode);
  return detail::respellInScale(pitch, local.tonic_pc, local_mode, context);
}

RomanNumeral relatedKeyDegree(std::uint8_t key_pc, Mode mode) {
  if (mode == Mode::Minor) {
    return key_pc == 5 ? RomanNumeral::IV : RomanNumeral::V;
  }
  switch (key_pc) {
    case 9:
      return RomanNumeral::VI;
    case 5:
      return RomanNumeral::IV;
    default:
      return RomanNumeral::V;
  }
}

}  // namespace

// ---------------------------------------------------------------------------
// appendFugueSection: assemble a complete fugue (exposition + development
// cycles + coda) starting at `first_bar`, spanning `bars` bars. Reused by the
// standalone fugue (first_bar = 0) and the fugue half of a prelude+fugue pair.
//
// Layout (bars relative to first_bar):
//   exposition: the voices accumulate, each entering with its own statement --
//               subject V0 (0-3) alone, answer V1 (4-7) + V0 countersubject,
//               third entry V2 (8-11) + V1 countersubject + V0 figuration
//               (the third entry only when the exposition is the full 12 bars).
//   development: device-cycles of 8 to 10 bars (middle entry 4 bars + an
//               episode), the second never the first's length; the closing
//               entry may run straight into the coda, and a remainder shorter
//               than a subject is an episode-only half-cycle.
//   coda: final subject entry V0 + a 2-bar cadence (4 bars).
//
// All material is Material verbatim; the per-voice band confinement keeps
// V0 >= V1 >= V2 at every shared tick.
// ---------------------------------------------------------------------------
void appendFugueSection(FugueAssembly& asm_ctx, int first_bar, int bars,
                        const ResolvedRequest& req) {
  HarnessFixture& out = *asm_ctx.out;
  const Mode mode = req.mode;
  const int fig_offset = static_cast<int>(req.seed % 4);
  // One subject period per ordinal, so sibling forms draw different layouts at one seed.
  const std::uint32_t section_seed =
      req.seed +
      detail::kSubjectSeedPeriod * static_cast<std::uint32_t>(fugueSectionOrdinal(req.form));

  // Qualified-catalog subject index (character class + seed) -> the V0-band
  // subject pattern and its paired rhythm row.
  const bool minor_mode = (mode == Mode::Minor);
  const std::uint8_t slot = subjectIndexFor(req.character, minor_mode, section_seed);
  const std::array<std::uint8_t, 16>& subj_pat =
      minor_mode ? kSubjectCatalogMinor[slot] : kSubjectCatalogMajor[slot];
  const std::array<Tick, 16>& subj_rhythm =
      minor_mode ? kSubjectCatalogMinorRhythms[slot] : kSubjectCatalogMajorRhythms[slot];

  // --- Length partition. ---
  // Exposition: 12 bars normally, compressed to 8 only below the public
  // 20-bar minimum. Every shipped fugue therefore contains all three entries.
  const bool short_form = bars < kMinFugueSectionBars;
  const int exposition_bars = short_form ? 8 : 12;
  constexpr int coda_bars = 4;

  const int development_bars = bars - exposition_bars - coda_bars;
  const std::vector<DevelopmentWindow> development_windows =
      development_bars > 0
          ? buildDevelopmentWindows(exposition_bars, bars, coda_bars, short_form, section_seed)
          : std::vector<DevelopmentWindow>{};
  std::vector<int> entry_cycles;
  for (std::size_t i = 0; i < development_windows.size(); ++i) {
    if (development_windows[i].has_entry) {
      entry_cycles.push_back(static_cast<int>(i));
    }
  }

  // The canon configuration a stretto against a leader would commit, trying
  // the configurations in preference order (the densest 1-bar octave canon
  // first, then a 2-bar delay, then a fifth-up canon at each delay); index -1
  // when none qualifies. Read without committing anything, so the layout can
  // ask where a stretto is available before it places the climax.
  struct StrettoChoice {
    int config_index = -1;
    int follower_total = 0;
  };
  const auto choose_stretto_config =
      [&](const std::array<std::uint8_t, 16>& leader_pat, int leader_total, int leader_carry_voice,
          int follower_voice, int key_semis, bool allow_loose = true) -> StrettoChoice {
    const int follower_key_semis = (leader_carry_voice == 1) ? 0 : key_semis;
    // Read every configuration before committing one. The configurations differ
    // in the delay and in whether the canon sounds at the octave or at the
    // fifth, and both of those decide how often the two statements step into a
    // perfect interval together -- which the preference order has no way to see,
    // and which no later pass can answer for, since a follower that is re-aimed
    // is no longer an imitation.
    //
    // A window states its canon only if some configuration keeps clear of a
    // sustained sharp dissonance AND some configuration keeps clear of a true
    // parallel; failing either, the canon is not worth what it would cost and
    // the window is left to its ordinary texture. Among the rest the two faults
    // are ranked rather than pooled, and the parallel outranks the dissonance: a
    // beat-long second between the two theme statements is a matter of degree,
    // while the parallel is the cardinal prohibition, so a configuration that
    // sounds one is refused even when it is the only quiet one on offer. Below
    // both, a canon whose shared slots run the seconds family on more than a
    // quarter of the overlap -- the wash the pile-up below already refuses --
    // yields to one that does not. The preference order (densest canon first)
    // breaks the remaining ties.
    struct ConfigRead {
      bool considered = false;
      int parallels = 0;
      int sustains_sharp = 0;
      int washes = 0;
      int follower_total = 0;
    };
    int best_index = -1;
    int best_follower_total = 0;
    // The loose canon is read only when no tight configuration qualifies.
    for (const std::size_t tier_end : {kTightStrettoConfigs, kStrettoConfigs.size()}) {
      const std::size_t tier_begin = tier_end == kTightStrettoConfigs ? 0 : kTightStrettoConfigs;
      std::array<ConfigRead, kStrettoConfigs.size()> reads{};
      bool any_quiet = false;
      bool any_parallel_free = false;
      for (std::size_t idx = tier_begin; idx < tier_end; ++idx) {
        const StrettoConfig& candidate = kStrettoConfigs[idx];
        if (leader_carry_voice == 1 && candidate.extra_semis != 0) {
          continue;  // no in-set fifth-up canon against the modal vi leader.
        }
        if (mode == Mode::Minor && candidate.extra_semis != 0) {
          // A minor leader is degree-shifted inside the home collection; a real
          // fifth-up follower would spell the dominant key against it.
          continue;
        }
        const int candidate_semis = follower_key_semis + candidate.extra_semis;
        const int candidate_off =
            octaveOffsetForBand(subj_pat, candidate_semis, follower_voice, kBandLo, kBandHi);
        const int candidate_total = candidate_semis + candidate_off;
        const StrettoOverlapProfile profile =
            strettoOverlapProfile(leader_pat, leader_total, subj_pat, candidate_total, subj_rhythm,
                                  subj_rhythm, candidate.delay_bars, kSubjectBars);
        ConfigRead& read = reads[idx];
        read.considered = true;
        read.parallels = profile.parallel_perfects;
        read.sustains_sharp = profile.sustains_sharp ? 1 : 0;
        read.washes = 4 * profile.broad_sharp_slots > profile.overlap_slots ? 1 : 0;
        read.follower_total = candidate_total;
        any_quiet = any_quiet || !profile.sustains_sharp;
        any_parallel_free = any_parallel_free || profile.parallel_perfects == 0;
      }
      if (any_quiet && any_parallel_free) {
        for (std::size_t idx = tier_begin; idx < tier_end; ++idx) {
          const ConfigRead& read = reads[idx];
          if (!read.considered) {
            continue;
          }
          if (best_index >= 0) {
            const ConfigRead& best = reads[static_cast<std::size_t>(best_index)];
            if (read.parallels > best.parallels)
              continue;
            if (read.parallels == best.parallels && read.sustains_sharp > best.sustains_sharp)
              continue;
            if (read.parallels == best.parallels && read.sustains_sharp == best.sustains_sharp &&
                read.washes >= best.washes)
              continue;
          }
          best_index = static_cast<int>(idx);
          best_follower_total = read.follower_total;
        }
      }
      if (best_index >= 0 || !allow_loose) {
        break;
      }
    }
    return StrettoChoice{best_index, best_follower_total};
  };

  // A station's statement of a line: the degree shift and the real
  // transposition stationRealization names for the carrying voice. The
  // composer runs C-internal, so the home key is C in the piece's mode.
  const KeyContext home_key{0, mode == Mode::Minor};
  const auto realize_at_station = [&](const std::array<std::uint8_t, 16>& pat, int carry_voice) {
    const StationRealization station = stationRealization(carry_voice, mode);
    std::array<std::uint8_t, 16> real{};
    for (int note = 0; note < kSubjectNotes; ++note) {
      const int base = static_cast<int>(pat[static_cast<std::size_t>(note)]);
      const int realized = transposeIntoKey(detail::scaleUp(base, station.degree_shift, mode),
                                            home_key, station.key);
      real[static_cast<std::size_t>(note)] =
          static_cast<std::uint8_t>(std::clamp(realized, 0, 127));
    }
    return real;
  };
  // Whether an upright entry in this voice admits a stretto follower at all.
  const auto stretto_available = [&](int carry_voice, bool allow_loose) {
    const std::array<std::uint8_t, 16> real = realize_at_station(subj_pat, carry_voice);
    const int off = nearestOctaveOffsetForBand(real, carry_voice, kBandLo, kBandHi);
    const int follower_voice = (carry_voice == 0) ? 1 : 0;
    const int key_semis = static_cast<int>(stationRealization(carry_voice, mode).key.tonic_pc);
    return choose_stretto_config(real, off, carry_voice, follower_voice, key_semis, allow_loose)
               .config_index >= 0;
  };

  // Pedal cycle: the last entry cycle before the coda, whenever the
  // development has two or more entry cycles to spare one for a dominant
  // prolongation before the home return.
  const int pedal_cycle = entry_cycles.size() >= 2 ? entry_cycles.back() : -1;
  // The voice carrying each window's entry: the rotation, except where the
  // climax below has to leave it to state its stretto.
  std::vector<int> carry_voices(development_windows.size());
  for (std::size_t cycle = 0; cycle < carry_voices.size(); ++cycle) {
    carry_voices[cycle] = carryVoiceFor(static_cast<int>(cycle), pedal_cycle, section_seed);
  }
  const auto carry_voice_of = [&](int cycle) {
    return carry_voices[static_cast<std::size_t>(cycle)];
  };
  // Climax cycle: the entry nearest ~80% of the entry span (matches arcPoint's
  // climax) that the pedal does not own. The climax states the stretto, so when
  // that entry's voice admits no canon configuration the climax moves to the
  // nearest entry that does, earlier ones first, a close canon anywhere before
  // the loose one. Entries led from an upper voice are read before the bass's:
  // they leave the bass free to enter last, the order the three-voice pile-up
  // is built in. With no canon available in any rotation voice the nominal
  // entry moves to V0 where V0 admits one -- the stretto outranks the rotation
  // -- and otherwise keeps its ordinary texture.
  int climax_cycle = -1;
  if (!entry_cycles.empty()) {
    const int count = static_cast<int>(entry_cycles.size());
    const int last_free = pedal_cycle >= 0 ? count - 2 : count - 1;
    const int nominal = std::min(count * 4 / 5, last_free);
    std::vector<int> order;
    for (int idx = nominal; idx >= 0; --idx) {
      order.push_back(idx);
    }
    for (int idx = nominal + 1; idx <= last_free; ++idx) {
      order.push_back(idx);
    }
    climax_cycle = entry_cycles[static_cast<std::size_t>(nominal)];
    bool found = false;
    for (const bool allow_loose : {false, true}) {
      for (const bool upper_leader : {true, false}) {
        for (int idx : order) {
          const int cycle = entry_cycles[static_cast<std::size_t>(idx)];
          const int voice = carry_voice_of(cycle);
          if (!found && (voice != 2) == upper_leader && stretto_available(voice, allow_loose)) {
            climax_cycle = cycle;
            found = true;
          }
        }
      }
    }
    if (!found && stretto_available(0, /*allow_loose=*/true)) {
      carry_voices[static_cast<std::size_t>(climax_cycle)] = 0;
    }
  }
  // The first entry the middle voice carries -- the mediant station, III in
  // minor and vi in major -- states the subject inverted: one mirrored entry
  // per fugue, and only when the development is long enough to spare a
  // canonical restatement (>= 3 entry cycles). The inversion belongs to the
  // station rather than to a position in the entry order, so it follows the
  // voice rotation. The stretto climax and the dominant-pedal cycle keep the
  // upright subject.
  int inverted_cycle = -1;
  if (entry_cycles.size() >= 3) {
    const auto mediant_entry =
        std::find_if(entry_cycles.begin(), entry_cycles.end(),
                     [&](int cycle) { return carry_voice_of(cycle) == kInvertedEntryVoice; });
    if (mediant_entry != entry_cycles.end() && *mediant_entry != climax_cycle &&
        *mediant_entry != pedal_cycle) {
      inverted_cycle = *mediant_entry;
    }
  }
  // Second stretto moment: a development long enough to spare a canonical
  // restatement (>= 4 entry cycles) may reprise the stretto once more just
  // before the pedal/coda. Roughly one fugue in three does so -- kStrettoRate,
  // the corpus rate -- gated deterministically on the seed (23 keeps the
  // modulus prime and the truncated rate approximately corpus-accurate). The
  // dominant pedal always owns its slot, so the candidate is chosen strictly
  // before pedal_cycle and never coincides with the climax or inverted cycle.
  int second_stretto_cycle = -1;
  if (entry_cycles.size() >= 4 &&
      static_cast<int>(section_seed % 23) < static_cast<int>(kStrettoRate * 23)) {
    for (int idx = static_cast<int>(entry_cycles.size()) - 1; idx >= 0; --idx) {
      const int cyc = entry_cycles[static_cast<std::size_t>(idx)];
      if (pedal_cycle >= 0 && cyc >= pedal_cycle) {
        continue;  // the pedal owns the last entry cycle.
      }
      if (cyc == climax_cycle || cyc == inverted_cycle) {
        continue;
      }
      second_stretto_cycle = cyc;
      break;
    }
  }
  // Long fugues reserve two otherwise ordinary entry cycles for rhythmic
  // subject variants. Augmentation states the first half of the subject at
  // double values; diminution states the complete subject twice at half
  // values. Special cycles (inversion, stretto climax/reprise, dominant pedal)
  // retain their own rhetoric.
  int augmentation_cycle = -1;
  int diminution_cycle = -1;
  if (bars >= 96) {
    for (int cycle : entry_cycles) {
      if (cycle == climax_cycle || cycle == pedal_cycle || cycle == inverted_cycle ||
          cycle == second_stretto_cycle) {
        continue;
      }
      if (augmentation_cycle < 0) {
        augmentation_cycle = cycle;
      } else {
        diminution_cycle = cycle;
        break;
      }
    }
  }

  // --- Ornament/expression metadata (fixture fields only, never a note). ---
  // The exposition's final bar closes the fugue's first section: the ornament
  // pass marks it with a section-cadence trill. The climax window is the
  // climax cycle's real bar span (entry + episode), so decoration intensifies
  // exactly where the texture peaks (stretto / densest accompaniment).
  out.section_cadence_ticks.push_back(barTick(first_bar + exposition_bars - 1));
  if (climax_cycle >= 0) {
    const DevelopmentWindow& climax_window =
        development_windows[static_cast<std::size_t>(climax_cycle)];
    const int climax_first =
        climax_window.has_entry ? climax_window.entry_start : climax_window.episode_start;
    const int climax_end = climax_window.episode_start + climax_window.episode_len;
    out.climax_start_tick = barTick(first_bar + climax_first);
    out.climax_end_tick = barTick(first_bar + climax_end);
  }

  // Per-bar chord plan for the whole fugue (section-relative bars), derived
  // from the tonal stations the layout above fixes. The final two bars are
  // pinned to a V -> I authentic cadence so the explicit cadential bass
  // (dominant then tonic) is harmonically consistent and the
  // cadence_voice_leading rule reads a true V->I.
  std::vector<ChordSpec> plan = buildFugueTonalPlan(bars, mode, exposition_bars, coda_bars,
                                                    development_windows, pedal_cycle, carry_voices);
  // Prepare related-key entries with V/X -> X in the two bars immediately
  // before the station's opening chord. The target X is diatonic in the home
  // key, so it stays a chord both keys share while the preceding secondary
  // dominant gives the approach genuine directional harmonic force.
  for (int cycle = 0; cycle < static_cast<int>(development_windows.size()); ++cycle) {
    const DevelopmentWindow& window = development_windows[static_cast<std::size_t>(cycle)];
    if (!takesRelatedKeyApproach(window, cycle, pedal_cycle, carry_voice_of(cycle), mode,
                                 exposition_bars)) {
      continue;
    }
    const std::uint8_t key_pc = middleEntryKeyPc(carry_voice_of(cycle), mode);
    plan[static_cast<std::size_t>(window.entry_start - kRelatedKeyApproachBars)] =
        ChordSpec{static_cast<std::uint8_t>((key_pc + 7) % 12), false};
    plan[static_cast<std::size_t>(window.entry_start - 1)] =
        ChordSpec{key_pc, isRelatedKeyMinor(key_pc, mode)};
  }
  const bool picardy = electsPicardy(mode, req.seed);
  plan[static_cast<std::size_t>(bars - 2)] = ChordSpec{7, false};  // V (G major).
  plan[static_cast<std::size_t>(bars - 1)] =
      ChordSpec{0, mode == Mode::Minor && !picardy};  // I / Picardy I.
  // The related-key approach: the secondary dominant the loop above pinned and
  // the station's opening chord, the pivot wherever the station declares a key
  // area. Both are derived here from the same conditions the approach loop uses,
  // so the chord spelling cannot drift apart from the approach it belongs to.
  // Both keep the plain triad, for separate
  // reasons. The pivot is a harmony both keys own, and the seventh is exactly
  // the tone that stops it being shared -- G7 belongs to C alone, so spelling
  // the C-to-G pivot that way would deny the modulation the common chord it
  // turns on. The secondary dominant in front of it is chromatic already through
  // its third; giving it a seventh as well would claim a four-tone chromatic
  // chord over a bar whose voices are verbatim thematic material, chosen without
  // reference to it -- and where the subject and its countersubject happen to
  // share that pitch class, the spelling turns their plain octave into a doubled
  // seventh that no voice can be moved off.
  std::vector<int> triad_only_bars;
  for (int cycle = 0; cycle < static_cast<int>(development_windows.size()); ++cycle) {
    const DevelopmentWindow& window = development_windows[static_cast<std::size_t>(cycle)];
    if (!window.has_entry || cycle == pedal_cycle)
      continue;
    if (!isTonicizedStation(middleEntryKeyPc(carry_voice_of(cycle), mode), mode))
      continue;
    triad_only_bars.push_back(window.entry_start);
    if (takesRelatedKeyApproach(window, cycle, pedal_cycle, carry_voice_of(cycle), mode,
                                exposition_bars))
      triad_only_bars.push_back(window.entry_start - kRelatedKeyApproachBars);
  }
  // Inside a declared key area a seventh the local scale does not own would
  // contradict the entry spelled there (the dominant pedal's G7 against a
  // G-major subject's F-sharp), so those bars keep the triad.
  const auto keeps_triad_in = [&](int bar, const KeyContext& key) {
    const int seventh = detail::chordSeventhPc(plan[static_cast<std::size_t>(bar)]);
    return !rule_helpers::isDiatonicPc(static_cast<std::uint8_t>(seventh), key.tonic_pc,
                                       key.is_minor);
  };
  for (int cycle = 0; cycle < static_cast<int>(development_windows.size()); ++cycle) {
    const DevelopmentWindow& window = development_windows[static_cast<std::size_t>(cycle)];
    if (!window.has_entry)
      continue;
    const KeyContext station = stationRealization(carry_voice_of(cycle), mode).key;
    for (int local = 0; local < kSubjectBars && window.entry_start + local < bars; ++local) {
      if (keeps_triad_in(window.entry_start + local, station))
        triad_only_bars.push_back(window.entry_start + local);
    }
  }
  for (int bar = kAnswerFirstBar; bar < std::min(bars, kAnswerFirstBar + kSubjectBars); ++bar) {
    // The minor answer's own dominant is chromatic already through its third.
    if ((mode == Mode::Minor && bar == kAnswerDominantBar) ||
        keeps_triad_in(bar, KeyContext{7, mode == Mode::Minor}))
      triad_only_bars.push_back(bar);
  }
  markDominantSevenths(plan, triad_only_bars, mode, /*cyclic=*/false);
  emitHarmony(out, plan, mode, first_bar);
  stampPicardyClose(out.harmony, mode, req.seed);

  for (int cycle = 0; cycle < static_cast<int>(development_windows.size()); ++cycle) {
    const DevelopmentWindow& window = development_windows[static_cast<std::size_t>(cycle)];
    if (!takesRelatedKeyApproach(window, cycle, pedal_cycle, carry_voice_of(cycle), mode,
                                 exposition_bars)) {
      continue;
    }
    const std::uint8_t key_pc = middleEntryKeyPc(carry_voice_of(cycle), mode);
    const Tick secondary_tick = barTick(first_bar + window.entry_start - kRelatedKeyApproachBars);
    const Tick target_tick = secondary_tick + kTicksPerBar;
    for (ChordEvent& chord : out.harmony.chords) {
      if (chord.start_tick == secondary_tick) {
        chord.degree = RomanNumeral::V;
        chord.function = HarmonicFunction::D;
        chord.has_degree = true;
        chord.has_secondary_of = true;
        chord.secondary_of = relatedKeyDegree(key_pc, mode);
      } else if (chord.start_tick == target_tick) {
        chord.degree = relatedKeyDegree(key_pc, mode);
        chord.has_degree = true;
      }
    }
  }

  // The station's own dominant, inside the window. Its root is a degree of the
  // home key but its third is not, so the quality-blind label the plan would
  // otherwise carry (a major triad read as the minor degree on that root) would
  // misname the one chord that says which key is sounding. Naming it V/X and
  // the bar it resolves to X keeps the label and the spelling agreeing.
  if (mode != Mode::Minor) {
    for (int cycle = 0; cycle < static_cast<int>(development_windows.size()); ++cycle) {
      const DevelopmentWindow& window = development_windows[static_cast<std::size_t>(cycle)];
      const std::uint8_t key_pc = middleEntryKeyPc(carry_voice_of(cycle), mode);
      if (!window.has_entry || cycle == pedal_cycle || !isTonicizedStation(key_pc, mode)) {
        continue;
      }
      const Tick dominant_tick = barTick(first_bar + window.entry_start + 2);
      const Tick resolution_tick = dominant_tick + kTicksPerBar;
      for (ChordEvent& chord : out.harmony.chords) {
        if (chord.start_tick == dominant_tick) {
          chord.degree = RomanNumeral::V;
          chord.function = HarmonicFunction::D;
          chord.has_degree = true;
          chord.has_secondary_of = true;
          chord.secondary_of = relatedKeyDegree(key_pc, mode);
        } else if (chord.start_tick == resolution_tick) {
          chord.degree = relatedKeyDegree(key_pc, mode);
          chord.has_degree = true;
        }
      }
    }
  }

  // A station spelled as its own key begins on a harmony both keys share (V/I
  // for G, vi/i for A, IV/i for F). Declare that pivot and restore the home key
  // when the four-bar entry closes, so downstream consumers such as OrnamentPass
  // select local-scale auxiliaries without leaking the tonicization into the
  // following episode. A station stated inside the home collection is no key
  // area: declaring one would name a key the entry's own pitches contradict.
  // The pedal cycle's entry is spelled in its station's key like any other, so
  // it declares the key too; only its harmony is the dominant prolongation.
  for (int cycle = 0; cycle < static_cast<int>(development_windows.size()); ++cycle) {
    const DevelopmentWindow& window = development_windows[static_cast<std::size_t>(cycle)];
    if (!window.has_entry) {
      continue;
    }
    const KeyContext station = stationRealization(carry_voice_of(cycle), mode).key;
    if (station.tonic_pc == home_key.tonic_pc && station.is_minor == home_key.is_minor) {
      continue;
    }
    const Tick pivot_tick = barTick(first_bar + window.entry_start);
    out.harmony.modulations.push_back({pivot_tick, home_key.tonic_pc, station.tonic_pc,
                                       home_key.is_minor, station.is_minor, ModulationType::Pivot});
    const Tick return_tick = pivot_tick + 4 * kTicksPerBar;
    if (return_tick < barTick(first_bar + bars)) {
      out.harmony.modulations.push_back({return_tick, station.tonic_pc, home_key.tonic_pc,
                                         station.is_minor, home_key.is_minor,
                                         ModulationType::Phrase});
    }
  }
  // The answer is the subject moved by a fifth, so the exposition's second
  // entry already sounds in the dominant key, in either mode -- the real answer
  // carries that key's accidentals with it. Declaring the area is what lets the
  // countersubject above it and the bass below it be spelled there too; left
  // undeclared they keep the home scale and contradict the answer's own leading
  // tone. Nothing prepares the entry, so the boundary is the phrase rather than
  // a pivot chord.
  if (bars > 8) {
    constexpr std::uint8_t kDominantPc = 7;
    const bool minor = mode == Mode::Minor;
    out.harmony.modulations.push_back(
        {barTick(first_bar + 4), 0, kDominantPc, minor, minor, ModulationType::Phrase});
    out.harmony.modulations.push_back(
        {barTick(first_bar + 8), kDominantPc, 0, minor, minor, ModulationType::Phrase});
  }
  std::stable_sort(out.harmony.modulations.begin(), out.harmony.modulations.end(),
                   [](const ModulationEvent& left, const ModulationEvent& right) {
                     return left.tick < right.tick;
                   });

  // === EXPOSITION ===========================================================
  // Each thematic statement carries the subject in ONE voice band; at most ONE
  // figuration accompaniment voice is added per bar window (the FigurationCarrier
  // dispatch matches sections by window only, so two sections sharing a window
  // would collide -- a single accompaniment voice per window avoids that).
  const int v0_off = octaveOffsetForBand(subj_pat, 0, 0, kBandLo, kBandHi);
  // Countersubject = a genuine counterline against the entry it accompanies,
  // NOT a parallel-octave doubling. Each note is chosen to be (1) consonant with
  // the source note it sounds against (so the vertical dissonance stays low) and
  // (2) in CONTRARY motion to the source whenever the source moves (so it can
  // never form a parallel fifth/octave -- the cardinal prohibition). The chosen
  // tone stays inside the voice band and on its own side of the source line --
  // the bands overlap, so the band is cut at the source's extreme in the window
  // -- which keeps the strict V0 >= V1 >= V2 register order. Diatonic, near the
  // previous counterline pitch, so the line is smooth. A source in the bass makes
  // a fourth above it a dissonance rather than a consonance between upper voices.
  auto append_countersubject_from = [&](const std::vector<MaterialNote>& source, int voice,
                                        int source_voice, Tick start, Tick end) {
    int band_lo = kBandLo[voice];
    int band_hi = kBandHi[voice];
    for (const MaterialNote& note : source) {
      if (note.start_tick + note.duration <= start || note.start_tick >= end) {
        continue;
      }
      if (voice > source_voice) {
        band_hi = std::min(band_hi, static_cast<int>(note.pitch));
      } else {
        band_lo = std::max(band_lo, static_cast<int>(note.pitch));
      }
    }
    if (band_lo > band_hi) {
      band_lo = kBandLo[voice];
      band_hi = kBandHi[voice];
    }
    appendScoredCountersubject(source, static_cast<VoiceId>(voice), start, end, band_lo, band_hi,
                               mode, out.material.countersubject, asm_ctx.theme_tones, &out.harmony,
                               /*avoid_battuta=*/false,
                               /*source_is_lowest=*/source_voice == kFugueVoices - 1);
  };
  // The piece's ONE canonical countersubject, snapshotted from the exposition
  // (re-based to tick 0) once the answer counterline is derived. Every later
  // entry restates THIS line -- moved by whole octaves into the entry's band,
  // degree-shifted to the entry key -- so the countersubject keeps a single
  // recurring identity the ear can track, instead of a fresh reactive
  // counterline per entry. The octave move is not vetted for double
  // counterpoint; the restatement-compatibility checks below gate it.
  std::vector<MaterialNote> canonical_cs;

  // The whole-octave move that lays a line in a voice's band by its mean pitch, or none where the
  // line then leaves the band.
  const auto octave_in_band = [&](const std::vector<int>& line, int voice) -> std::optional<int> {
    int sum = 0;
    for (int pitch : line)
      sum += pitch;
    const int mean = sum / static_cast<int>(line.size());
    int octave = 0;
    while (mean + octave < kBandLo[voice])
      octave += 12;
    while (mean + octave > kBandHi[voice])
      octave -= 12;
    const auto [lowest, highest] = std::minmax_element(line.begin(), line.end());
    if (*lowest + octave < kBandLo[voice] || *highest + octave > kBandHi[voice])
      return std::nullopt;
    return octave;
  };

  // Carry the canonical countersubject to an entry by the entry's own
  // realization, so it keeps the intervals it had against the answer: back to
  // the subject's level (kAnswerToSubjectDegrees), the entry's degree shift
  // inside the home collection, the transposition into the entry's key, then an
  // octave fit of the whole line (one offset, a multiple of 12) into the
  // accompaniment voice band. Spelling the line in the entry's key is what
  // keeps it from contradicting the entry note for note. Returns false -- so
  // the caller falls back to a reactive counterline -- when there is no
  // canonical line yet or the carried line is wider than the band (a voice-band
  // violation the strict register order forbids).
  auto build_restatement = [&](const StationRealization& station, int voice, Tick anchor_start,
                               const std::vector<MaterialNote>& entry, Tick stretch,
                               std::vector<MaterialNote>* dst) -> bool {
    dst->clear();
    if (canonical_cs.empty()) {
      return false;
    }
    // The line at its entry's rate: an augmented entry states the first half
    // of the subject at `stretch` times its values, so the line is stretched
    // with it and cut at the window end.
    struct Timed {
      Tick start = 0;
      Tick duration = 0;
      std::size_t source = 0;
    };
    const Tick window = barTick(kSubjectBars);
    std::vector<Timed> timed;
    for (std::size_t idx = 0; idx < canonical_cs.size(); ++idx) {
      const Tick start = canonical_cs[idx].start_tick * stretch;
      if (start >= window) {
        break;
      }
      timed.push_back(
          Timed{start, std::min<Tick>(canonical_cs[idx].duration * stretch, window - start), idx});
    }
    const int degree_offset = kAnswerToSubjectDegrees + station.degree_shift;
    const KeyContext& to = station.key;
    std::vector<int> shifted;
    shifted.reserve(timed.size());
    for (const Timed& note : timed) {
      const int base = static_cast<int>(canonical_cs[note.source].pitch);
      const int shifted_base = (degree_offset >= 0) ? scaleUp(base, degree_offset, mode)
                                                    : scaleDown(base, -degree_offset, mode);
      // Degrees 6 and 7 take the spelling of the harmony and the entry tone
      // sounding where the note is restated, not the one it was derived over.
      const Tick restated_tick = anchor_start + note.start;
      const int pitch =
          spellAgainstHarmony(out.harmony, transposeIntoKey(shifted_base, home_key, to),
                              restated_tick, soundingMaterialPitch(entry, restated_tick));
      shifted.push_back(pitch);
    }
    const std::optional<int> octave = octave_in_band(shifted, voice);
    if (!octave)
      return false;
    for (std::size_t idx = 0; idx < timed.size(); ++idx) {
      MaterialNote note;
      note.start_tick = anchor_start + timed[idx].start;
      note.duration = timed[idx].duration;
      note.pitch = static_cast<std::uint8_t>(std::clamp(shifted[idx] + *octave, 0, 127));
      dst->push_back(note);
    }
    // The entry's own inflections can open an augmented second the line did not have over the
    // answer. Doublings stand: moving them here would cost the restatement its shape.
    CountersubjectSetting setting;
    setting.source = &entry;
    setting.voice = static_cast<VoiceId>(voice);
    setting.registry = &asm_ctx.theme_tones;
    setting.harmony = &out.harmony;
    setting.move_doublings = false;
    settleCountersubjectLine(setting, *dst);
    return true;
  };

  // Static compatibility of a candidate countersubject restatement against the
  // entry line it will sound with, over the 4-bar entry window. Both lines are
  // verbatim Material, which the Generation-scope validator does not
  // repair; this vets the two combinations the ear rejects that would otherwise ship
  // unflagged: (a) a sharp dissonance (ic 1/6/11) sustained for a half note or
  // more, and (b) a similar-motion arrival on a perfect interval (ic 0/7) at a
  // shared onset. Band violations are already ruled out by build_restatement,
  // but the bands overlap, so the line is also held to its own side of the
  // entry.
  auto restatement_compatible = [&](const std::vector<MaterialNote>& counter, int counter_voice,
                                    const std::vector<MaterialNote>& entry, int entry_voice,
                                    Tick win_start) -> bool {
    const bool entry_is_bass = entry_voice == kFugueVoices - 1;
    constexpr Tick kSlotTick = kTicksPerBeat / 4;  // sixteenth grid.
    const int total_slots = static_cast<int>(barTick(kSubjectBars) / kSlotTick);
    std::vector<int> counter_grid(static_cast<std::size_t>(total_slots), -1);
    std::vector<int> entry_grid(static_cast<std::size_t>(total_slots), -1);
    const auto lay = [&](std::vector<int>& grid, const std::vector<MaterialNote>& notes) {
      for (const auto& note : notes) {
        if (note.start_tick < win_start) {
          continue;
        }
        const Tick rel = note.start_tick - win_start;
        for (Tick tick = rel; tick < rel + note.duration; tick += kSlotTick) {
          const int slot = static_cast<int>(tick / kSlotTick);
          if (slot >= total_slots) {
            break;
          }
          grid[static_cast<std::size_t>(slot)] = static_cast<int>(note.pitch);
        }
      }
    };
    lay(counter_grid, counter);
    lay(entry_grid, entry);
    for (int slot = 0; slot < total_slots; ++slot) {
      const int cnt = counter_grid[static_cast<std::size_t>(slot)];
      const int ent = entry_grid[static_cast<std::size_t>(slot)];
      if (cnt >= 0 && ent >= 0 && (counter_voice < entry_voice ? cnt < ent : cnt > ent)) {
        return false;  // the line crosses the entry.
      }
    }
    // (a) sustained sharp dissonance.
    const int sustain_limit = static_cast<int>((2 * kQuarter) / kSlotTick);  // half note.
    int run = 0;
    for (int slot = 0; slot < total_slots; ++slot) {
      const int cnt = counter_grid[static_cast<std::size_t>(slot)];
      const int ent = entry_grid[static_cast<std::size_t>(slot)];
      bool sharp = false;
      if (cnt >= 0 && ent >= 0) {
        const int interval_class = std::abs(cnt - ent) % 12;
        sharp = (interval_class == 1 || interval_class == 6 || interval_class == 11);
      }
      run = sharp ? run + 1 : 0;
      if (run >= sustain_limit) {
        return false;
      }
    }
    // (c) a fourth over the bass: when the entry is the lowest voice, the line
    // attacking a perfect fourth above it on a strong beat leaves an unprepared
    // second inversion, the dissonance the reactive line already ranks down.
    if (entry_is_bass) {
      constexpr Tick kHalfBar = kTicksPerBar / 2;
      for (const auto& note : counter) {
        if (note.start_tick < win_start) {
          continue;
        }
        const Tick rel = note.start_tick - win_start;
        if (rel % kHalfBar != 0) {
          continue;
        }
        const int slot = static_cast<int>(rel / kSlotTick);
        if (slot >= total_slots) {
          break;
        }
        const int ent = entry_grid[static_cast<std::size_t>(slot)];
        if (ent >= 0 && ent < static_cast<int>(note.pitch) &&
            (static_cast<int>(note.pitch) - ent) % 12 == 5) {
          return false;
        }
      }
    }
    // (b) similar-motion perfect arrival at a shared onset. motion_at returns the
    // direction into `tick` (+1/-1/0), sets the arriving pitch, or -2 when the
    // line does not attack there.
    const auto motion_at = [](const std::vector<MaterialNote>& notes, Tick tick,
                              int* pitch_out) -> int {
      int prev = -1;
      for (const auto& note : notes) {
        if (note.start_tick == tick) {
          *pitch_out = static_cast<int>(note.pitch);
          if (prev < 0) {
            return 0;  // first note: oblique arrival.
          }
          const int diff = static_cast<int>(note.pitch) - prev;
          return diff > 0 ? 1 : (diff < 0 ? -1 : 0);
        }
        prev = static_cast<int>(note.pitch);
      }
      *pitch_out = -1;
      return -2;
    };
    for (const auto& note : counter) {
      int counter_pitch = -1;
      int entry_pitch = -1;
      const int counter_dir = motion_at(counter, note.start_tick, &counter_pitch);
      const int entry_dir = motion_at(entry, note.start_tick, &entry_pitch);
      if (entry_dir == -2 || counter_pitch < 0 || entry_pitch < 0) {
        continue;  // no shared onset here.
      }
      const int interval_class = std::abs(counter_pitch - entry_pitch) % 12;
      const bool perfect = (interval_class == 0 || interval_class == 7);
      const bool similar = (counter_dir != 0 && counter_dir == entry_dir);
      if (similar && perfect) {
        return false;
      }
    }
    return true;
  };

  // Restate the canonical line over an entry it combines with.
  auto restate_compatibly = [&](const StationRealization& station, int voice, int entry_voice,
                                Tick start, const std::vector<MaterialNote>& entry, Tick stretch,
                                std::vector<MaterialNote>* dst) -> bool {
    return build_restatement(station, voice, start, entry, stretch, dst) &&
           restatement_compatible(*dst, voice, entry, entry_voice, start);
  };

  // Emit the recurring countersubject over an entry window: restate the canonical
  // line by the entry's own realization and octave-fit it into `acc_voice`,
  // commit it when the static combination check passes, otherwise fall back to
  // the reactive consonant/contrary counterline derived from the entry itself.
  // The caller pushes the CountersubjectCarrier span in both cases.
  auto emit_recurring_countersubject =
      [&](const StationRealization& station, int acc_voice, int entry_voice, int win_start_bar,
          const std::vector<MaterialNote>& entry_line, Tick stretch) {
        const Tick win_start = barTick(win_start_bar);
        const Tick win_end = barTick(win_start_bar + kSubjectBars);
        std::vector<MaterialNote> restated;
        if (restate_compatibly(station, acc_voice, entry_voice, win_start, entry_line, stretch,
                               &restated)) {
          for (const auto& note : restated) {
            addNote(out.material.countersubject, note.start_tick, note.duration,
                    static_cast<int>(note.pitch));
            asm_ctx.theme_tones.record(note.start_tick, static_cast<VoiceId>(acc_voice),
                                       static_cast<int>(note.pitch), note.duration);
          }
        } else {
          append_countersubject_from(entry_line, acc_voice, entry_voice, win_start, win_end);
        }
      };
  auto stamp_subject = [&](int base_bar, int semis, int theme_voice) {
    Tick cursor = barTick(base_bar);
    for (int note = 0; note < kSubjectNotes; ++note) {
      const int pitch = static_cast<int>(subj_pat[static_cast<std::size_t>(note)]) + semis;
      addNote(out.material.subject, cursor, subj_rhythm[static_cast<std::size_t>(note)], pitch);
      asm_ctx.theme_tones.record(cursor, static_cast<VoiceId>(theme_voice), pitch,
                                 subj_rhythm[static_cast<std::size_t>(note)]);
      cursor += subj_rhythm[static_cast<std::size_t>(note)];
    }
  };
  // The third entry's line: the subject an octave down, octave-fit into the V2
  // band. Built through one definition so the canonical countersubject can be
  // vetted against the very line it will later be restated over, and the line
  // stamped at the entry cannot drift from the line that vetted it.
  auto third_entry_seed_at = [&](int base_bar) {
    const int off = octaveOffsetForBand(subj_pat, -12, 2, kBandLo, kBandHi);
    std::vector<MaterialNote> seed;
    seed.reserve(kSubjectNotes);
    Tick cursor = barTick(base_bar);
    for (int note = 0; note < kSubjectNotes; ++note) {
      MaterialNote mn;
      mn.start_tick = cursor;
      mn.duration = subj_rhythm[static_cast<std::size_t>(note)];
      mn.pitch = static_cast<std::uint8_t>(std::clamp(
          static_cast<int>(subj_pat[static_cast<std::size_t>(note)]) - 12 + off, 0, 127));
      seed.push_back(mn);
      cursor += mn.duration;
    }
    return seed;
  };

  stamp_subject(first_bar + 0, v0_off, 0);
  out.material.canonical_subject_note_count = kSubjectNotes;
  pushSpan(asm_ctx, 0, first_bar + 0, first_bar + 3, VoiceIntent::SubjectCarrier);

  // Answer (V1, bars 4-7) = real answer (subject - P4) lowered into the V1 band.
  const int answer_off = octaveOffsetForBand(subj_pat, -5, 1, kBandLo, kBandHi);
  const int answer_total = -5 + answer_off;
  const bool use_tonal_answer = shouldUseTonalAnswer(subj_pat, out.harmony.tonic_pc);
  std::vector<MaterialNote> tonal_answer_seed;
  tonal_answer_seed.reserve(kSubjectNotes);
  Tick answer_cursor = barTick(first_bar + 4);
  for (int note = 0; note < kSubjectNotes; ++note) {
    const Tick tick = answer_cursor;
    const Tick dur = subj_rhythm[static_cast<std::size_t>(note)];
    const int pitch = static_cast<int>(subj_pat[static_cast<std::size_t>(note)]) + answer_total;
    addNote(out.material.answer, tick, dur, pitch);
    MaterialNote seed_note;
    seed_note.start_tick = tick;
    seed_note.duration = dur;
    seed_note.pitch = static_cast<std::uint8_t>(std::clamp(
        static_cast<int>(subj_pat[static_cast<std::size_t>(note)]) + answer_off, 0, 127));
    tonal_answer_seed.push_back(seed_note);
    if (!use_tonal_answer) {
      asm_ctx.theme_tones.record(tick, 1, pitch, dur);
    }
    answer_cursor += dur;
  }
  if (use_tonal_answer) {
    out.material.tonal_answer = tonal_answer::deriveTonalAnswer(
        tonal_answer_seed, out.harmony.tonic_pc, barTick(first_bar + 4), 4);
    out.material.use_tonal_answer = true;
    for (const auto& note : out.material.tonal_answer) {
      asm_ctx.theme_tones.record(note.start_tick, 1, static_cast<int>(note.pitch), note.duration);
    }
  }
  pushSpan(asm_ctx, 1, first_bar + 4, first_bar + 7, VoiceIntent::AnswerCarrier);
  // V0 countersubject rides above the answer. It is fixed material rather than
  // free figuration, so the answer entry now carries a recurring counterline.
  const std::vector<MaterialNote>& answer_source =
      use_tonal_answer ? out.material.tonal_answer : out.material.answer;
  const Tick cs_start = barTick(first_bar + 4);
  const Tick cs_end = barTick(first_bar + 8);
  struct DerivedLine {
    std::vector<MaterialNote> notes;
    ThemeToneRegistry tones;
  };
  // The answer is the only voice sounding under this line: the third voice has
  // not entered yet, and in an exposition it stays silent until it does.
  const auto derive = [&](int band_lo) {
    DerivedLine derived;
    derived.tones = asm_ctx.theme_tones;
    appendScoredCountersubject(answer_source, 0, cs_start, cs_end, band_lo, kBandHi[0], mode,
                               derived.notes, derived.tones, &out.harmony, /*avoid_battuta=*/false,
                               /*source_is_lowest=*/true);
    return derived;
  };
  const auto rebased = [](const std::vector<MaterialNote>& notes) {
    std::vector<MaterialNote> line = notes;
    for (MaterialNote& note : line)
      note.start_tick -= notes.front().start_tick;
    return line;
  };
  DerivedLine line = derive(kBandLo[0]);
  // What a second line may not have more of: leaps of a fifth or wider, tritones and repeated
  // tones.
  const auto line_faults = [](const std::vector<MaterialNote>& counter) {
    std::array<int, 3> faults{};
    for (std::size_t idx = 1; idx < counter.size(); ++idx) {
      const int leap =
          std::abs(static_cast<int>(counter[idx].pitch) - static_cast<int>(counter[idx - 1].pitch));
      faults[0] += leap >= 7;
      faults[1] += leap == 6;
      faults[2] += leap == 0;
    }
    return faults;
  };
  const auto returns_at_third_entry = [&](const std::vector<MaterialNote>& counter) {
    canonical_cs = rebased(counter);
    std::vector<MaterialNote> restated;
    return restate_compatibly(StationRealization{home_key, 0}, 1, 2, barTick(first_bar + 8),
                              third_entry_seed_at(first_bar + 8), /*stretch=*/1, &restated);
  };
  // Whether the line has room at the top voice's station: moved there, its span fits the band of
  // the voice that accompanies the entry. In minor the station keeps the home key's notes; in major
  // it moves the line into its own key, so a line drawn higher can leave the band.
  const auto fits_at_station = [&](const std::vector<MaterialNote>& counter) {
    const StationRealization station = stationRealization(/*carry_voice=*/0, mode);
    std::vector<int> moved;
    for (const MaterialNote& note : counter)
      moved.push_back(
          transposeIntoKey(scaleUp(static_cast<int>(note.pitch),
                                   kAnswerToSubjectDegrees + station.degree_shift, mode),
                           home_key, station.key));
    return octave_in_band(moved, /*voice=*/1).has_value();
  };
  // A line can go below what its return at the third entry reaches in V1. It is then drawn again
  // above that floor, and kept where it returns, has no more faults and keeps its room at the
  // station.
  if (!line.notes.empty() && !returns_at_third_entry(line.notes)) {
    DerivedLine higher = derive(kReturningLineLo);
    if (!higher.notes.empty() && returns_at_third_entry(higher.notes)) {
      const std::array<int, 3> before = line_faults(line.notes);
      const std::array<int, 3> after = line_faults(higher.notes);
      if (std::equal(after.begin(), after.end(), before.begin(), std::less_equal<int>()) &&
          (fits_at_station(higher.notes) || !fits_at_station(line.notes)))
        line = std::move(higher);
    }
  }
  canonical_cs = rebased(line.notes);
  out.material.countersubject.insert(out.material.countersubject.end(), line.notes.begin(),
                                     line.notes.end());
  asm_ctx.theme_tones = line.tones;
  pushSpan(asm_ctx, 0, first_bar + 4, first_bar + 7, VoiceIntent::CountersubjectCarrier);
  // V2 stays silent under the answer. In an exposition the voices accumulate:
  // a voice's first sound IS its statement of the subject, so the bass cannot
  // be heard filling in the register four bars before its own entry arrives.
  // The answer bar-group is therefore a genuine two-voice texture (answer plus
  // countersubject) and the third entry below is the moment the bass appears.

  // Imitation entry declaration: subject leads, answer follows a bar later. The
  // declared interval is the actual pitch offset between the two band-placed
  // first notes (real answer base -5 plus the answer's octave fit).
  {
    const auto& selected_answer =
        use_tonal_answer ? out.material.tonal_answer : out.material.answer;
    ImitationEntry entry;
    entry.leader_fragment = MaterialFragment::Subject;
    entry.follower_fragment =
        use_tonal_answer ? MaterialFragment::TonalAnswer : MaterialFragment::Answer;
    entry.leader_voice = 0;
    entry.follower_voice = 1;
    const std::size_t available =
        std::min<std::size_t>(out.material.subject.size(), selected_answer.size());
    while (entry.note_count < available && out.material.subject[entry.note_count].duration ==
                                               selected_answer[entry.note_count].duration) {
      ++entry.note_count;
    }
    entry.distance_ticks =
        selected_answer.front().start_tick - out.material.subject.front().start_tick;
    entry.interval_semis = static_cast<int>(selected_answer.front().pitch) -
                           static_cast<int>(out.material.subject.front().pitch);
    if (use_tonal_answer) {
      entry.tonal_base_interval_semis = answer_total - v0_off;
      entry.has_tonal_base_interval = true;
    }
    out.material.imitation_entries.push_back(entry);
  }

  if (!short_form) {
    // Third entry (V2, bars 8-11) = subject - P8 lowered into the V2 band.
    const int third_off = octaveOffsetForBand(subj_pat, -12, 2, kBandLo, kBandHi);
    stamp_subject(first_bar + 8, -12 + third_off, 2);
    pushSpan(asm_ctx, 2, first_bar + 8, first_bar + 11, VoiceIntent::SubjectCarrier);
    // V1 countersubject plus V0 figuration makes the third entry a real 3-voice
    // texture instead of a two-voice carrier with a resting middle voice.
    const std::vector<MaterialNote> third_entry_seed = third_entry_seed_at(first_bar + 8);
    // The home-pitch third entry is the subject itself, so the restatement is
    // the canonical line returned from the answer's level to the subject's.
    // That preserves the vertical relations already sounded in the answer
    // window; keeping the line's absolute pitch instead would shift every
    // interval against the entry by a fifth, flipping half the consonances into
    // sustained sevenths. Restating it here makes the countersubject's identity
    // audible from the exposition on; the static check falls back to a
    // reactive line if dissonant.
    emit_recurring_countersubject(StationRealization{home_key, 0}, 1, 2, first_bar + 8,
                                  third_entry_seed, /*stretch=*/1);
    pushSpan(asm_ctx, 1, first_bar + 8, first_bar + 11, VoiceIntent::CountersubjectCarrier);
    // V0 figuration rides above the V2 third entry. The exposition's section
    // cadence lands on this span's final bar, so its second half closes on a
    // held mid-bar anchor -- the strong-beat top note the ornament pass needs
    // for the mandatory section-cadence trill (the running eighth wave carries
    // no such note otherwise). The Noble character runs the entry's first three
    // bars in sixteenths, the busier figuration it also takes over a chorale
    // cantus, so a subject two characters share is not accompanied identically;
    // the closing bar keeps the eighth wave into its held cadence anchor.
    if (detail::characterProfile(req.character).prefer_dotted) {
      addFigurationSpan(asm_ctx, 0, first_bar + 8, first_bar + 10, plan, first_bar, mode, 4,
                        fig_offset);
      addFigurationSpan(asm_ctx, 0, first_bar + 11, first_bar + 11, plan, first_bar, mode, 2,
                        fig_offset, /*is_pedal_prep=*/false, /*cadential_close_last_bar=*/true);
    } else {
      addFigurationSpan(asm_ctx, 0, first_bar + 8, first_bar + 11, plan, first_bar, mode, 2,
                        fig_offset, /*is_pedal_prep=*/false, /*cadential_close_last_bar=*/true);
    }
  }

  // === DEVELOPMENT ==========================================================
  // One MiddleEntryDecl per carrying voice; each decl holds all of that voice's
  // middle-entry notes and the span windows slice them.
  std::array<MiddleEntryDecl, 3> middle_decls;
  std::array<bool, 3> middle_used = {false, false, false};

  // Commit a single stretto follower against a middle-entry leader in the
  // configuration choose_stretto_config reads as cleanest. The follower
  // restates the exposition subject in the leader's key, octave-fit into its
  // own band and truncated at the leader window end. Returns true and reports
  // the committed delay / total semitone shift, so a further follower can pile
  // on after it. The climax cycle and the corpus-rate-gated pre-coda cycle both
  // drive this same path; only the climax, which owns the piece's one
  // guaranteed stretto, may fall back to the loose canon.
  auto place_stretto_follower = [&](const std::array<std::uint8_t, 16>& leader_pat,
                                    int leader_total, int leader_carry_voice, int follower_voice,
                                    int entry_bar, int key_semis, int density, bool allow_loose,
                                    int* out_delay, int* out_total) -> bool {
    const StrettoChoice choice = choose_stretto_config(leader_pat, leader_total, leader_carry_voice,
                                                       follower_voice, key_semis, allow_loose);
    const int best_index = choice.config_index;
    const int best_follower_total = choice.follower_total;
    if (best_index >= 0) {
      const StrettoConfig& config = kStrettoConfigs[static_cast<std::size_t>(best_index)];
      const int follower_total = best_follower_total;
      // material.subject[i] == subj_pat[i] + v0_off (the V0 exposition
      // statement), so the validated relation follower[i] == subject[i] +
      // interval requires interval = follower_total - v0_off. This keeps the
      // validator's stretto_overlap_valid verbatim-transposition relation exact
      // while the follower sits in its canon key.
      const int stretto_interval = follower_total - v0_off;
      StrettoDecl stretto;
      stretto.leader_voice = static_cast<VoiceId>(leader_carry_voice);
      stretto.follower_voice = static_cast<VoiceId>(follower_voice);
      stretto.leader_entry_tick = barTick(entry_bar);
      stretto.leader_length_ticks = barTick(kSubjectBars);
      stretto.follower_entry_tick = barTick(entry_bar + config.delay_bars);
      stretto.interval_semis = stretto_interval;
      Tick follower_cursor = barTick(entry_bar + config.delay_bars);
      const Tick follower_end = barTick(entry_bar + kSubjectBars);
      for (int note = 0; note < kSubjectNotes && follower_cursor < follower_end; ++note) {
        MaterialNote mn;
        mn.start_tick = follower_cursor;
        mn.duration =
            std::min(subj_rhythm[static_cast<std::size_t>(note)], follower_end - follower_cursor);
        mn.pitch = static_cast<std::uint8_t>(std::clamp(
            static_cast<int>(subj_pat[static_cast<std::size_t>(note)]) + follower_total, 0, 127));
        stretto.follower_notes.push_back(mn);
        asm_ctx.theme_tones.record(mn.start_tick, static_cast<VoiceId>(follower_voice),
                                   static_cast<int>(mn.pitch), mn.duration);
        follower_cursor += subj_rhythm[static_cast<std::size_t>(note)];
      }
      out.material.stretto_entries.push_back(stretto);
      pushSpan(asm_ctx, static_cast<VoiceId>(follower_voice), entry_bar + config.delay_bars,
               entry_bar + 3, VoiceIntent::StrettoCarrier);
      if (config.delay_bars > 1) {
        // Keep the follower's voice sounding while it waits for the delayed
        // entrance, so the window does not thin before the canon arrives.
        addFigurationSpan(asm_ctx, static_cast<VoiceId>(follower_voice), entry_bar,
                          entry_bar + config.delay_bars - 1, plan, first_bar, mode, density,
                          fig_offset);
      }
      if (out_delay != nullptr) {
        *out_delay = config.delay_bars;
      }
      if (out_total != nullptr) {
        *out_total = follower_total;
      }
      return true;
    }
    return false;
  };

  // Middle entries already stated per carrying voice.
  std::array<int, 3> entries_by_voice{};
  for (int cycle = 0; cycle < static_cast<int>(development_windows.size()); ++cycle) {
    const DevelopmentWindow& window = development_windows[static_cast<std::size_t>(cycle)];
    const bool half_cycle = !window.has_entry;
    const ArcPoint arc = req.arc(
        static_cast<std::size_t>(std::min<int>(cycle, static_cast<int>(req.cycle_count) - 1)));
    // Entries rotate through the voices, counted back from the pedal cycle: the
    // dominant pedal prepares the home-key return, so that cycle's entry is
    // ALWAYS carried by V0 -- a dominant-key (G major) statement over the
    // dominant pedal is the textbook pedal preparation, and it matches the
    // window's pinned V/I64 chord alternation. Letting the vi rotation stand
    // deflects to the relative minor at exactly the wrong moment, and letting
    // the IV rotation stand stamps an F-major subject (with its Bb) against
    // the held G AND pushes the pedal into the middle voice while the bass
    // walks underneath it -- the seconds-family grind that made every
    // pedal window the piece's roughest four bars.
    const int carry_voice = carry_voice_of(cycle);
    // Accompaniment density rises with the arc; figuration accompanies the
    // highest non-carrying voice (one accompaniment voice per window).
    const int acc_voice = (carry_voice == 0) ? 1 : 0;
    const int density = std::clamp<int>(1 + arc.density_tier, 1, 2);

    if (!half_cycle) {
      // --- Middle entry (4 bars): the selected form subject restated in the
      //     carrying voice, in the station's key where that key can be spelled
      //     (V / vi / IV) and at the station's degree inside the home minor
      //     collection where it cannot (v / III / iv). ---
      const int me_start = first_bar + window.entry_start;  // absolute.
      // The station key, the countersubject and the chord plan recur with the
      // carrying voice, and against them a quarter-note free line differs only in
      // its first tone, so every other entry in a voice takes the other subdivision.
      const bool alternate_subdivision =
          entries_by_voice[static_cast<std::size_t>(carry_voice)]++ % 2 == 1;
      const int free_density = alternate_subdivision ? 3 - density : density;
      const std::uint8_t entry_key_pc = middleEntryKeyPc(carry_voice, mode);
      const StationRealization station = stationRealization(carry_voice, mode);
      const KeyContext& entry_key = station.key;
      // Semitones from the home tonic to the station's key, the transposition a
      // stretto follower takes to share the leader's key.
      const int key_semis = static_cast<int>(entry_key.tonic_pc);
      // The inverted development cycle mirrors the selected catalog line in
      // degree space before its related-key realization.
      std::array<std::uint8_t, 16> me_pat = subj_pat;
      const bool inverted_here = (cycle == inverted_cycle);
      const bool augmented_here = (cycle == augmentation_cycle);
      const bool diminished_here = (cycle == diminution_cycle);
      if (inverted_here) {
        me_pat = invertDiatonicLine(me_pat, mode);
      }
      // Station realization. A spelled station is a real transposition that
      // preserves the degree each note occupies, so the line arrives with that
      // key's accidentals -- the audible half of the modulation. An unspelled
      // station keeps the line inside the home collection at the station's own
      // degree.
      std::array<std::uint8_t, 16> me_real = realize_at_station(me_pat, carry_voice);
      // A spelled minor station keeps the subject's leading-tone resolution a
      // semitone: its 7th rising by step to the tonic is the raised 7th. A cycle
      // that may state a stretto keeps the home collection instead, so the
      // canon against a home-key follower stays in one key.
      const bool stretto_cycle = cycle == climax_cycle || cycle == second_stretto_cycle;
      if (mode == Mode::Major && entry_key.is_minor && !stretto_cycle) {
        for (int note = 0; note + 1 < kSubjectNotes; ++note) {
          const int current = static_cast<int>(me_real[static_cast<std::size_t>(note)]);
          const int next = static_cast<int>(me_real[static_cast<std::size_t>(note + 1)]);
          if (next - current == 2 && degreeInKey(current, entry_key) == 6 &&
              degreeInKey(next, entry_key) == 0) {
            me_real[static_cast<std::size_t>(note)] = static_cast<std::uint8_t>(current + 1);
          }
        }
      }
      const int me_off = nearestOctaveOffsetForBand(me_real, carry_voice, kBandLo, kBandHi);
      MiddleEntryDecl& decl = middle_decls[static_cast<std::size_t>(carry_voice)];
      decl.voice = static_cast<VoiceId>(carry_voice);
      decl.related_key_pc = entry_key_pc;
      Tick me_cursor = barTick(me_start);
      const Tick me_end = barTick(me_start + kSubjectBars);
      int note = 0;
      while (me_cursor < me_end && (diminished_here || note < kSubjectNotes)) {
        const int source_note = note % kSubjectNotes;
        Tick duration = subj_rhythm[static_cast<std::size_t>(source_note)];
        if (augmented_here)
          duration *= 2;
        if (diminished_here)
          duration = std::max<Tick>(1, duration / 2);
        duration = std::min(duration, me_end - me_cursor);
        MaterialNote mn;
        mn.start_tick = me_cursor;
        mn.duration = duration;
        mn.pitch = static_cast<std::uint8_t>(std::clamp(
            static_cast<int>(me_real[static_cast<std::size_t>(source_note)]) + me_off, 0, 127));
        decl.notes.push_back(mn);
        asm_ctx.theme_tones.record(mn.start_tick, static_cast<VoiceId>(carry_voice),
                                   static_cast<int>(mn.pitch), mn.duration);
        me_cursor += mn.duration;
        ++note;
      }
      std::uint8_t transform =
          static_cast<std::uint8_t>(motif_ops::EpisodeMotifTransform::Original);
      if (inverted_here)
        transform = static_cast<std::uint8_t>(motif_ops::EpisodeMotifTransform::Invert);
      else if (augmented_here)
        transform = static_cast<std::uint8_t>(motif_ops::EpisodeMotifTransform::Augment);
      else if (diminished_here)
        transform = static_cast<std::uint8_t>(motif_ops::EpisodeMotifTransform::Diminish);
      if (transform != static_cast<std::uint8_t>(motif_ops::EpisodeMotifTransform::Original)) {
        decl.transform_regions.push_back({barTick(me_start), me_end, transform});
      }
      middle_used[static_cast<std::size_t>(carry_voice)] = true;
      pushSpan(asm_ctx, static_cast<VoiceId>(carry_voice), me_start, me_start + 3,
               VoiceIntent::MiddleEntryCarrier);

      // Stretto in the climax cycle: a subject statement in the accompaniment
      // voice, overlapping the leader. The follower restates the subject in the
      // leader's key, octave-fit into the follower's band, so the overlap forms
      // a single-key canon instead of clashing bi-tonally. When the leader is
      // the vi entry -- a diatonic degree shift whose pitch set is the home
      // scale -- the only real transpositions inside that set are home-key
      // statements, so place_stretto_follower drops the fifth-up configs there
      // (their F# would strike a false relation against the leader's F natural).
      // A committed follower replaces the figuration accompaniment for this
      // window; when no configuration qualifies the stretto is dropped and the
      // window keeps its normal accompaniment below.
      const bool climax = (cycle == climax_cycle);
      bool stretto_placed = false;
      bool second_stretto_placed = false;
      bool pre_coda_stretto_placed = false;
      if (climax) {
        const int follower_voice = acc_voice;
        int first_delay = 0;
        int first_total = 0;
        stretto_placed = place_stretto_follower(me_real, me_off, carry_voice, follower_voice,
                                                me_start, key_semis, density,
                                                /*allow_loose=*/true, &first_delay, &first_total);
        if (stretto_placed) {
          // Three-voice stretto: pile a SECOND follower into the remaining voice
          // (neither the leader nor the first follower) so the climax states the
          // subject in all three voices at staggered delays -- a maestrale
          // pile-up. The three subject statements OWN the texture here, so this
          // voice's normal accompaniment (bass support / middle fill / recurring
          // CS) is suppressed below via second_stretto_placed. The second
          // follower must enter after the first (delay 2 or 3, always > the
          // first delay) and is vetted for a sustained sharp dissonance TWICE --
          // against the leader and against the first follower -- both of which
          // must pass. As with the first follower, the vi leader admits only the
          // in-set (home) transposition, so its fifth-up configs are skipped.
          const int third_voice = 3 - carry_voice - follower_voice;
          struct SecondConfig {
            int delay_bars;
            int extra_semis;
          };
          constexpr std::array<SecondConfig, 4> kSecondConfigs = {{{2, 0}, {2, 7}, {3, 0}, {3, 7}}};
          // Minor stays in the home collection, as the first follower does.
          const int second_key_semis = (carry_voice == 1 || mode == Mode::Minor) ? 0 : key_semis;
          // Pile up a THIRD statement only when the committed two-voice canon
          // is itself clean: when the leader/first-follower overlap already
          // runs the seconds family on more than a quarter of its shared slots,
          // a third line can only thicken that wash, so the window keeps the
          // two-voice stretto.
          const StrettoOverlapProfile first_profile =
              strettoOverlapProfile(me_real, me_off, subj_pat, first_total, subj_rhythm,
                                    subj_rhythm, first_delay, kSubjectBars);
          const bool first_canon_clean =
              4 * first_profile.broad_sharp_slots <= first_profile.overlap_slots;
          // The third statement is a FALSE ENTRY: the subject's one-bar head
          // only. A full third statement of this catalog's subjects against
          // themselves at a 1-3 bar delay always sustains the seconds family
          // somewhere in the 3-4 shared bars, so a complete triple canon is
          // structurally unavailable; the head quotation piling in late is
          // the idiomatic maestrale gesture that stays vettable. Zero-length
          // tail durations keep the profile scan to the head's single bar.
          std::array<Tick, 16> head_rhythm{};
          int head_notes = 0;
          Tick head_span = 0;
          while (head_notes < kSubjectNotes && head_span < kTicksPerBar) {
            head_rhythm[static_cast<std::size_t>(head_notes)] =
                subj_rhythm[static_cast<std::size_t>(head_notes)];
            head_span += subj_rhythm[static_cast<std::size_t>(head_notes)];
            ++head_notes;
          }
          // Vet the head against the leader AND the first follower: no
          // sustained sharp dissonance, and the seconds family (ic
          // 1/2/6/10/11) on at most a quarter of the shared slots -- the
          // transient wash is what makes a pile-up read as mud instead of
          // tension. Failing every config keeps the two-voice stretto.
          //
          // Among the configurations that clear those, one whose head steps into
          // a true parallel with either line already sounding is refused, as it
          // is for the first follower; the preference order picks among the
          // rest. The head is a third verbatim statement of the same material,
          // so it meets both other lines on the same terms the pair below
          // already answers for.
          int best_second = -1;
          int best_second_total = 0;
          for (std::size_t idx = 0; first_canon_clean && idx < kSecondConfigs.size(); ++idx) {
            const SecondConfig& candidate = kSecondConfigs[idx];
            if (candidate.delay_bars <= first_delay) {
              continue;  // the pile-up requires a later entrance than the first.
            }
            if ((carry_voice == 1 || mode == Mode::Minor) && candidate.extra_semis != 0) {
              continue;  // no in-set fifth-up canon against the vi or a minor leader.
            }
            const int candidate_semis = second_key_semis + candidate.extra_semis;
            const int candidate_off =
                octaveOffsetForBand(subj_pat, candidate_semis, third_voice, kBandLo, kBandHi);
            const int candidate_total = candidate_semis + candidate_off;
            const StrettoOverlapProfile vs_leader =
                strettoOverlapProfile(me_real, me_off, subj_pat, candidate_total, subj_rhythm,
                                      head_rhythm, candidate.delay_bars, kSubjectBars);
            const StrettoOverlapProfile vs_first = strettoOverlapProfile(
                subj_pat, first_total, subj_pat, candidate_total, subj_rhythm, head_rhythm,
                candidate.delay_bars - first_delay, kSubjectBars);
            if (vs_leader.overlap_slots == 0 || vs_leader.sustains_sharp ||
                vs_first.sustains_sharp) {
              continue;  // no overlap to vet means no basis to commit.
            }
            if (4 * vs_leader.broad_sharp_slots > vs_leader.overlap_slots ||
                4 * vs_first.broad_sharp_slots > vs_first.overlap_slots) {
              continue;
            }
            if (vs_leader.parallel_perfects + vs_first.parallel_perfects > 0) {
              continue;
            }
            if (best_second < 0) {
              best_second = static_cast<int>(idx);
              best_second_total = candidate_total;
            }
          }
          if (best_second >= 0) {
            const SecondConfig& config = kSecondConfigs[static_cast<std::size_t>(best_second)];
            const int second_total = best_second_total;
            // Same verbatim-transposition bookkeeping as the first follower:
            // interval = second_total - v0_off so stretto_overlap_valid stays
            // exact against material.subject (the head is a prefix, so the
            // per-index relation holds).
            const int second_interval = second_total - v0_off;
            StrettoDecl stretto;
            stretto.leader_voice = static_cast<VoiceId>(carry_voice);
            stretto.follower_voice = static_cast<VoiceId>(third_voice);
            stretto.leader_entry_tick = barTick(me_start);
            stretto.leader_length_ticks = barTick(kSubjectBars);
            stretto.follower_entry_tick = barTick(me_start + config.delay_bars);
            stretto.interval_semis = second_interval;
            Tick cursor = barTick(me_start + config.delay_bars);
            const Tick end = barTick(me_start + kSubjectBars);
            for (int note = 0; note < head_notes && cursor < end; ++note) {
              MaterialNote mn;
              mn.start_tick = cursor;
              mn.duration = std::min(subj_rhythm[static_cast<std::size_t>(note)], end - cursor);
              mn.pitch = static_cast<std::uint8_t>(std::clamp(
                  static_cast<int>(subj_pat[static_cast<std::size_t>(note)]) + second_total, 0,
                  127));
              stretto.follower_notes.push_back(mn);
              asm_ctx.theme_tones.record(mn.start_tick, static_cast<VoiceId>(third_voice),
                                         static_cast<int>(mn.pitch), mn.duration);
              cursor += subj_rhythm[static_cast<std::size_t>(note)];
            }
            out.material.stretto_entries.push_back(stretto);
            pushSpan(asm_ctx, static_cast<VoiceId>(third_voice), me_start + config.delay_bars,
                     me_start + 3, VoiceIntent::StrettoCarrier);
            // The third voice RESTS until its delayed entrance: a stretto voice
            // entering out of silence is the idiomatic pile-up rhetoric, and
            // filling the wait with figuration doubles the transient
            // seconds-density of the window (the wash that reads as mud).
            second_stretto_placed = true;
          }
        }
      } else if (cycle == second_stretto_cycle) {
        // Second stretto moment: a single-follower stretto restated in
        // the last entry cycle before the pedal/coda, reusing the climax code
        // path. It replaces the recurring-countersubject accompaniment in the
        // accompaniment voice, mirroring how the climax follower replaces the
        // figuration accompaniment. When no configuration qualifies the cycle
        // keeps its recurring countersubject below.
        int delay = 0;
        int total = 0;
        pre_coda_stretto_placed =
            place_stretto_follower(me_real, me_off, carry_voice, acc_voice, me_start, key_semis,
                                   density, /*allow_loose=*/false, &delay, &total);
      }
      if (stretto_placed || pre_coda_stretto_placed) {
        // A follower already occupies the accompaniment voice this cycle.
      } else if (cycle == pedal_cycle) {
        // Dominant pedal in the cycle before the coda (N >= 32): a single held
        // dominant in the lowest non-carrying voice (voice-filtered carrier).
        const int pedal_voice = (carry_voice == 2) ? 1 : 2;
        int pedal_pitch = kBandLo[pedal_voice];
        while (pedal_pitch % 12 != 7) {  // dominant pc = G.
          ++pedal_pitch;
        }
        PedalPointDecl pedal;
        pedal.voice = static_cast<VoiceId>(pedal_voice);
        pedal.start_tick = barTick(me_start);
        pedal.duration = barTick(kSubjectBars);
        pedal.pitch = static_cast<std::uint8_t>(pedal_pitch);
        pedal.is_dominant = true;
        out.material.pedal_points.push_back(pedal);
        pushSpan(asm_ctx, static_cast<VoiceId>(pedal_voice), me_start, me_start + 3,
                 VoiceIntent::PedalCarrier);
        // The remaining voice carries figuration over the pedal. Without it the
        // pedal cycle is a two-voice texture, and once the subject reaches its
        // long-note tail the dominant-pedal bars -- the spot that should build
        // toward the coda -- decay to one or two attacks per bar. The pedal is
        // registered as a sounding tone first so the wave's consonance
        // machinery hears it (in minor the diatonic Ab would otherwise sustain
        // a minor ninth over the held G); the entry tones are already
        // registered above, so the line is the standard pedal-preparation
        // counterline.
        asm_ctx.theme_tones.record(barTick(me_start), static_cast<VoiceId>(pedal_voice),
                                   pedal_pitch, barTick(kSubjectBars));
        const int free_voice = 3 - carry_voice - pedal_voice;
        addFigurationSpan(asm_ctx, static_cast<VoiceId>(free_voice), me_start, me_start + 3, plan,
                          first_bar, mode, density, fig_offset);
      } else {
        // The ONE canonical countersubject rides in the highest non-carrying
        // voice, carried to the entry by the entry's own realization so the
        // same line recurs against every entry, keeping the intervals it had
        // against the answer, and the ear tracks a single countersubject
        // identity through the development. An augmented entry takes the line
        // at its own rate, which keeps every vertical pair. A mirrored entry
        // would turn each interval into its complement and a diminished one
        // would push the line below a sixteenth, the finest stride the voices
        // placed after it can read, so both take the reactive counterline
        // derived FROM the entry, as does a restatement the static check
        // rejects; against a diminished entry it follows the entry's tone at
        // each sixteenth.
        const Tick win_start = barTick(me_start);
        const Tick win_end = barTick(me_start + kSubjectBars);
        if (inverted_here) {
          append_countersubject_from(decl.notes, acc_voice, carry_voice, win_start, win_end);
        } else if (diminished_here) {
          append_countersubject_from(sixteenthReduction(decl.notes, win_start, win_end), acc_voice,
                                     carry_voice, win_start, win_end);
        } else {
          emit_recurring_countersubject(station, acc_voice, carry_voice, me_start, decl.notes,
                                        augmented_here ? 2 : 1);
        }
        pushSpan(asm_ctx, static_cast<VoiceId>(acc_voice), me_start, me_start + 3,
                 VoiceIntent::CountersubjectCarrier);
      }
      // When the middle entry is carried by V2, the figuration accompaniment
      // lands on V0 and the middle voice would otherwise rest. Fill V1 with
      // chord-tone figuration so all three voices sound through the entry. The
      // pedal cycle already places a held tone in V1, so it is excluded. The V1
      // figuration is verbatim Material (both-Material with the V0 figuration, so
      // Generation-scope repair never touches the upper pair); V2 harmonic
      // support, placed afterward, avoids parallels against it. A three-voice
      // stretto pile-up already owns every voice, so both accompaniment fills
      // are suppressed for that cycle (second_stretto_placed).
      const bool add_middle_bass_support =
          (carry_voice != 2 && cycle != pedal_cycle) && !second_stretto_placed;
      const bool fill_middle_voice =
          (carry_voice == 2 && cycle != pedal_cycle) && !second_stretto_placed;
      if (fill_middle_voice) {
        addFigurationSpan(asm_ctx, 1, me_start, me_start + 3, plan, first_bar, mode, free_density,
                          fig_offset);
      }
      if (add_middle_bass_support) {
        // V2 bass support is a verbatim Material scalar-wave figuration (quarter
        // or eighth notes, one chord-tone anchor per beat connected by scale steps), matching
        // the episode-bass construction. A Material bass walks stepwise instead of
        // re-striking a single chord root, and because it is Material the Generation
        // validator does not repair parallels against the faster figuration above
        // it; band confinement keeps V0 >= V1 >= V2 so voice_crossing never fires.
        addFigurationSpan(asm_ctx, 2, me_start, me_start + 3, plan, first_bar, mode,
                          alternate_subdivision ? 2 : 1, fig_offset);
      }
    }

    // --- Episode: a full-coverage Fortspinnung sequence in V0, restated one
    //     diatonic step DOWN per 2-bar stride in lockstep with the per-bar
    //     descending-fifths chord chain (a chord pair descends by a second
    //     every 2 bars, so the melodic sequence and the harmony move
    //     together), aimed so the final stride lands around the next
    //     station's chord in the V0 band. ---
    const int ep_start = first_bar + window.episode_start;
    const int ep_len = window.episode_len;
    if (ep_len > 0) {
      const auto degree_shift = [&](int base, int degrees) {
        return degrees >= 0 ? scaleUp(base, degrees, mode) : scaleDown(base, -degrees, mode);
      };
      // Subject head rebuilt DIATONICALLY (semitone interval -> scale degrees,
      // |rel| <= 12): a real semitone transposition chained per step would walk
      // every episode out of the key (a whole-tone smear). The degrees are then
      // FOLDED into the compact ambit [-2, +4]: the V0 band is ~10 diatonic
      // degrees wide, and an unfolded octave-leaping head plus the stride
      // descent would clamp into band-edge plateaus, so wide head intervals
      // keep their pitch-class contour an octave closer.
      constexpr std::array<int, 13> kSemisToDegrees = {0, 1, 1, 2, 2, 3, 3, 4, 5, 5, 6, 6, 7};
      // A returning episode spins the NEXT four-note limb of the subject, the
      // limbs taken in order and wrapping after the fourth, so the fourth
      // episode is a fresh Fortspinnung on a fresh segment of the theme rather
      // than the opening limb stated over again. Restating the same limb is not
      // fixable by transposing the return: the model is nine diatonic degrees
      // deep in a V0 band ten degrees wide, so it has exactly two positions,
      // and the stride ladder inside every episode already steps through both
      // -- any transposed return would land on a rung an earlier episode had
      // just stated. Intervals are measured against the limb's OWN first note,
      // so each limb still opens the model on its stride's chord tone.
      const int limb_base = 4 * (cycle % (kSubjectNotes / 4));
      std::array<int, 4> head_deg{};
      for (int note = 0; note < 4; ++note) {
        const int rel = static_cast<int>(subj_pat[static_cast<std::size_t>(limb_base + note)]) -
                        static_cast<int>(subj_pat[static_cast<std::size_t>(limb_base)]);
        const int degrees = kSemisToDegrees[static_cast<std::size_t>(std::min(std::abs(rel), 12))];
        int folded = (rel >= 0) ? degrees : -degrees;
        while (folded > 3) {
          folded -= 7;
        }
        while (folded < -3) {
          folded += 7;
        }
        head_deg[static_cast<std::size_t>(note)] = folded;
      }
      // Keep the opening of every Fortspinnung model tied to the subject. It
      // is the downbeat-facing part that the accompaniment is pre-voiced
      // against; replacing it with a countersubject/inversion raised the
      // score-level vertical-dissonance rate. The closing turn rotates among
      // three contours, so consecutive episodes part company at their close as
      // well as at their subject limb.
      const int episode_model = cycle % 3;
      // 2-bar Fortspinnung model: the head (the only leaps in the model --
      // they ARE the motif) in eighths, a sixteenth Spielfigur descent to the
      // model floor, a quarter-note arrival one step below it, and a rising
      // eighth approach into a half-note close that hands over to the next
      // stride one degree below this one. The spun continuation moves by
      // single degrees or chained thirds (the melodic surfaces the scorer
      // rewards), and the rhythm covers four duration classes (sixteenth /
      // eighth / quarter / half) so the episode does not flatten the piece's
      // duration and beat-position distributions. 16 slots fill the whole
      // stride: beats 1-2 head, 3-4 Spielfigur, 5 arrival, 6 approach, 7-8
      // close.
      std::array<int, 16> model_deg{};
      std::array<Tick, 16> model_dur{};
      for (int i = 0; i < 4; ++i) {
        model_deg[static_cast<std::size_t>(i)] = head_deg[static_cast<std::size_t>(i)];
        model_dur[static_cast<std::size_t>(i)] = kTicksPerBeat / 2;
      }
      // Spielfigur (slots 4..11, sixteenths): stepwise walk from the head's
      // last degree down to -4, zigzagging upward while there is slack so
      // every move stays +-1.
      {
        int cur = head_deg[3];
        for (int slot = 4; slot < 12; ++slot) {
          const int rem = 12 - slot;    // moves left, including this one.
          const int dist = cur - (-4);  // descent still needed.
          // Whatever slack the descent leaves is spent as one contiguous rise
          // before the fall, so the figure is an arch. Spending it as alternate
          // up and down steps instead returns the line to the tone before last
          // on every other note, and the more slack the model has the longer
          // that shake between two pitches runs -- which is the one shape a
          // spun-out sixteenth figure must not settle into, since the sequence
          // then states it once per stride for the length of the episode.
          if (dist < rem - 1) {
            ++cur;
          } else {
            --cur;
          }
          model_deg[static_cast<std::size_t>(slot)] = cur;
          model_dur[static_cast<std::size_t>(slot)] = kTicksPerBeat / 4;
        }
      }
      // Slots 12..15: quarter arrival on the floor, eighth approach, half
      // close. The -2 close steps up into the next stride's opening (which
      // sits one degree below this stride's).
      model_deg[12] = -5;
      model_dur[12] = kTicksPerBeat;
      model_deg[13] = -4;
      model_dur[13] = kTicksPerBeat / 2;
      model_deg[14] = -3;
      model_dur[14] = kTicksPerBeat / 2;
      model_deg[15] = -2;
      model_dur[15] = 2 * kTicksPerBeat;
      if (episode_model == 1) {
        model_deg[15] = -1;
      } else if (episode_model == 2) {
        model_deg[15] = -3;
      }
      // One SequenceTemplate per stride (num_steps = 1 each; the verbatim
      // step-0 check in sequence_pattern_consistency covers every emitted
      // note). Strides descend one degree per 2 bars in lockstep with the
      // chain; long sequences relaunch an octave up after every third stride
      // -- the idiomatic register reset that keeps a long chain from sinking
      // out of the band (the chain harmony is octave-invariant).
      const int steps = std::max(1, (ep_len + 1) / 2);
      constexpr int kRelaunchEvery = 3;
      const auto stride_shift = [](int k) { return -k + 7 * (k / kRelaunchEvery); };
      // Goal-tone seeding: aim the walk so every stride OPENS ON ITS OWN
      // BAR'S CHAIN CHORD ROOT (stated mid-band in V0). The chain descends
      // one degree per chord pair -- the same rate as the stride descent --
      // so one offset aligns every stride at once: the opening sits on the
      // first bar's root, the Spielfigur floor (-4) on the second bar's
      // root, the arrival (-5) is its lower appoggiatura, and the half-note
      // close (-2) is the second bar's chord THIRD, consonant by
      // construction so the accompaniment wave keeps the full triad
      // admissible under it. Relative to the chord AFTER the episode, the
      // final stride's opening bar sits two fifths up (+1 degree) for a
      // 2-bar final stride, one fifth up (-3 degrees octave-folded) for a
      // clipped odd-length final stride.
      const std::uint8_t target_root =
          plan[static_cast<std::size_t>(window.episode_start + ep_len)].root_pc;
      const int band_center = (kBandLo[0] + kBandHi[0]) / 2;
      int target_pitch = kBandLo[0];
      while (target_pitch % 12 != static_cast<int>(target_root)) {
        ++target_pitch;
      }
      while (target_pitch < band_center - 6) {
        target_pitch += 12;
      }
      while (!detail::inScale(target_pitch, mode)) {
        ++target_pitch;
      }
      const int aim_offset = (ep_len % 2 == 0) ? 1 : -3;
      int seed_base = degree_shift(target_pitch, aim_offset - stride_shift(steps - 1));
      // Band fit over the whole walk, OCTAVE-quantized so the chord
      // alignment above survives (an octave keeps every degree's pitch
      // class). Only when no octave position fits does the single-degree
      // nudge trade alignment for register; per-note clamping below stays as
      // the last resort.
      const int hi_deg = *std::max_element(model_deg.begin(), model_deg.end());
      const int lo_deg = *std::min_element(model_deg.begin(), model_deg.end());
      int min_shift = 0;
      int max_shift = 0;
      for (int k = 0; k < steps; ++k) {
        min_shift = std::min(min_shift, stride_shift(k));
        max_shift = std::max(max_shift, stride_shift(k));
      }
      while (degree_shift(seed_base, hi_deg + max_shift) > kBandHi[0]) {
        seed_base -= 12;
      }
      while (degree_shift(seed_base, lo_deg + min_shift) < kBandLo[0]) {
        seed_base += 12;
      }
      while (degree_shift(seed_base, hi_deg + max_shift) > kBandHi[0]) {
        seed_base = scaleDown(seed_base, 1, mode);
      }
      const Tick stride = barTick(2);
      const Tick span_lo = barTick(ep_start);
      const Tick span_hi = barTick(ep_start + ep_len);
      const std::size_t first_template = out.material.sequence_templates.size();
      for (int kstep = 0; kstep < steps; ++kstep) {
        SequenceTemplate tmpl;
        tmpl.pattern = SequencePattern::DescendingStep;
        tmpl.target_start_tick = barTick(ep_start) + static_cast<Tick>(kstep) * stride;
        // A corpus-derived odd-length episode ends with a one-bar partial
        // stride. Declare that actual window instead of advertising two bars
        // and relying on span clipping, so sequence validation remains exact.
        tmpl.step_length_ticks = std::min(stride, span_hi - tmpl.target_start_tick);
        tmpl.num_steps = 1;
        tmpl.voice = 0;
        Tick cursor = tmpl.target_start_tick;
        for (int slot = 0; slot < static_cast<int>(model_deg.size()); ++slot) {
          if (cursor >= span_hi) {
            break;
          }
          const int deg = model_deg[static_cast<std::size_t>(slot)] + stride_shift(kstep);
          // The sequence walks the plain scale; over a minor key's dominant its
          // degrees 6 and 7 take that chord's spelling, as a restated line's do.
          const int pitch =
              std::clamp(spellAgainstHarmony(out.harmony, degree_shift(seed_base, deg), cursor,
                                             /*sounding=*/-1),
                         kBandLo[0], kBandHi[0]);
          const Tick dur = std::min(model_dur[static_cast<std::size_t>(slot)], span_hi - cursor);
          tmpl.seed_pitches.push_back(static_cast<std::uint8_t>(pitch));
          tmpl.seed_durations.push_back(dur);
          // Register the sounding tone (replicating the FortspinnungSpan
          // replay, which window-clips) so the V1/V2 accompaniment built
          // below avoids clashing with the V0 episode line.
          if (cursor >= span_lo) {
            asm_ctx.theme_tones.record(cursor, 0, pitch, dur);
          }
          cursor += dur;
        }
        out.material.sequence_templates.push_back(tmpl);
      }
      pushSpan(asm_ctx, 0, ep_start, ep_start + ep_len - 1, VoiceIntent::FortspinnungSpan);

      // The episode thins to two voices: one of the accompanying pair rests
      // through it and returns with the next subject statement, so the
      // reduction marks the form instead of one texture running end to end. The
      // episode that leads into the coda keeps all three so the home return
      // arrives on a full texture.
      //
      // Which one rests rotates, because a three-voice fugue does not always
      // reduce the same way. Measured over the reference three-voice fugues
      // after every voice has entered, the full complement sounds about half
      // the time and the middle voice is the usual one to go: it is silent for
      // about a third of the piece and takes some two thirds of every
      // two-voice moment, the outer pair carrying the sequence. The rest of
      // that time is split between the bass and the top voice, each of which is
      // silent for about a tenth of the piece. Those fugues therefore reduce
      // three ways where this form reduces two, and the share theirs gives the
      // top voice is spent on the bass here, which is what two middle-rest
      // episodes to one bass-rest episode is doing: it leaves the bass silent
      // for about a ninth of the piece, which is where the corpus keeps it,
      // against a bass that had not stopped once after its entry.
      //
      // The lower of whichever pair sounds moves at twice the rate it would
      // carry under a three-voice texture. There it is half of a two-part
      // texture rather than the support under a full one, and a line with one
      // fewer voice to answer settles on a repeated pitch, which is what turns
      // a passing fourth above it into a standing second inversion.
      //
      // Where the bass is that half it alternates its subdivision tier the way
      // the middle voice does under a full texture, so it carries the running
      // figure through every other episode and its walking support through the
      // rest. A pedal that never runs is the one thing separating this texture
      // from the reference organ fugues: all but two of them let theirs take the
      // piece's fastest value, and the middle one spends better than a third of
      // its notes on it, while every fast note here used to belong to the two
      // upper voices. Alternating rather than running throughout is what keeps
      // the pedal's share of them near the reference's own -- and the band is
      // where the reference writes those runs, low enough that the figure sounds
      // as a pedal line rather than a third manual voice.
      //
      // Both accompanying lines are verbatim Material scalar-waves whose strong
      // beats anchor on chord tones consonant with the concurrent theme tones;
      // being Material they are exempt from Generation-scope repair except
      // voice_crossing, which the disjoint per-voice bands already prevent. A free Compose line
      // here would instead be forced into parallels against the fast figuration
      // above it. Where the V1 figuration sounds under a full-length episode it
      // alternates its subdivision tier (eighths / sixteenths) across episodes
      // and rotates its register offset, so the development's counterlines vary
      // audibly and the piece keeps its sixteenth-note duration mass.
      const bool episode_keeps_all = cycle + 1 >= static_cast<int>(development_windows.size());
      const bool bass_rests = !episode_keeps_all && cycle % 3 == 2;
      const bool middle_rests = !episode_keeps_all && !bass_rests;
      std::array<int, 3> section_index = {-1, -1, -1};
      if (!middle_rests) {
        const int v1_notes_per_beat = bass_rests ? 4 : ((cycle % 2 == 1) ? 4 : 2);
        addFigurationSpan(asm_ctx, 1, ep_start, ep_start + ep_len - 1, plan, first_bar, mode,
                          v1_notes_per_beat, (fig_offset + cycle) % 4);
        section_index[1] = static_cast<int>(out.material.figuration_sections.size()) - 1;
      }
      if (!bass_rests) {
        addFigurationSpan(asm_ctx, 2, ep_start, ep_start + ep_len - 1, plan, first_bar, mode,
                          middle_rests ? ((cycle % 2 == 0) ? 4 : 2) : 1, fig_offset);
        section_index[2] = static_cast<int>(out.material.figuration_sections.size()) - 1;
      }

      // A hosting episode takes its suspension chain on one full stride drawn per episode;
      // chainEpisodeSuspensions decides whether it fits. Only the last window can fall short of
      // a full stride, so the cycle is also the episode's index.
      const int full_strides = ep_len / 2;
      const int chain_episodes = static_cast<int>(
          std::count_if(development_windows.begin(), development_windows.end(),
                        [](const DevelopmentWindow& each) { return each.episode_len >= 2; }));
      if (full_strides > 0 && episodeHostsChain(section_seed, cycle, chain_episodes)) {
        const int chain_stride = static_cast<int>(rng::seedChoice(
            section_seed, rng::SeedDecision::kEpisodeChainStart,
            static_cast<std::uint32_t>(full_strides), static_cast<std::uint32_t>(cycle)));
        EpisodeChainSite site;
        site.bar_a = barTick(ep_start + 2 * chain_stride);
        site.template_index = first_template + static_cast<std::size_t>(chain_stride);
        site.section_index = section_index;
        site.mode = mode;
        site.chord_b = plan[static_cast<std::size_t>(window.episode_start + 2 * chain_stride + 1)];
        asm_ctx.chain_sites.push_back(site);
      }
    }
  }

  // Materialize the per-voice middle-entry decls (only the used ones).
  for (int voice = 0; voice < 3; ++voice) {
    if (middle_used[static_cast<std::size_t>(voice)]) {
      out.material.middle_entries.push_back(middle_decls[static_cast<std::size_t>(voice)]);
    }
  }

  // === CODA =================================================================
  // Final subject entry (V0) over the first 2 coda bars, then an explicit 2-bar
  // V->I cadence. The cadence is voiced so the validator's cadence_voice_leading
  // rule passes: the upper voice (V0) resolves the leading tone B->C across the
  // final bar boundary, and the bass (V2) moves dominant (G) -> tonic (C).
  const int coda_start = first_bar + bars - coda_bars;  // absolute first coda bar.
  Tick coda_cursor = barTick(coda_start);
  const Tick coda_subject_end = barTick(coda_start + 2);
  // The final entry is a peroration, not a reprise of the opening bars: it
  // states the head of the subject in AUGMENTATION, at double note values, so
  // the theme broadens as it arrives home instead of returning note for note as
  // the exposition first sounded it. Two bars of doubled values reach the head
  // only, which is what makes the close weighty rather than hurried.
  constexpr Tick kCodaAugmentation = 2;
  SubjectVariantDecl coda_head;
  coda_head.voice = 0;
  coda_head.transform = static_cast<std::uint8_t>(motif_ops::EpisodeMotifTransform::Augment);
  for (int note = 0; note < kSubjectNotes && coda_cursor < coda_subject_end; ++note) {
    const Tick full = subj_rhythm[static_cast<std::size_t>(note)] * kCodaAugmentation;
    const Tick dur = std::min(full, coda_subject_end - coda_cursor);
    // addNote clamps the pitch into [0,127]; record the identical clamped value
    // into theme_tones so the V1/V2 figuration anchors below can see the V0
    // subject head and stay consonant / parallel-free against it.
    const int pitch =
        std::clamp(static_cast<int>(subj_pat[static_cast<std::size_t>(note)]) + v0_off, 0, 127);
    addNote(coda_head.notes, coda_cursor, dur, pitch);
    asm_ctx.theme_tones.record(coda_cursor, 0, pitch, dur);
    coda_cursor += full;
  }
  out.material.subject_variants.push_back(std::move(coda_head));
  pushSpan(asm_ctx, 0, coda_start, coda_start + 1, VoiceIntent::SubjectCarrierAugmented);
  // V1 alto support keeps the three-voice texture through the final entry; placed
  // after the V0 record and before the V2 bass so each lower line anchors against
  // everything already sounding above it.
  addFigurationSpan(asm_ctx, 1, coda_start, coda_start + 1, plan, first_bar, mode, 1, fig_offset);
  // V2 bass under the final subject is a verbatim Material scalar-wave figuration
  // (quarter notes), matching the development bass support: it walks chord tones
  // by scale steps instead of re-striking one root, and being Material it is not
  // repaired against the Material subject and alto above it at Generation scope.
  addFigurationSpan(asm_ctx, 2, coda_start, coda_start + 1, plan, first_bar, mode, 1, fig_offset);

  // V0 cadence figure (CodaCarrier, bars coda_start+2 .. coda_start+3): a
  // cadential I6/4 -> V -> I. The opening C above the dominant pedal is the
  // dissonant fourth of the second-inversion tonic; it resolves down to B for
  // the dominant, then the final bar holds C. The ornament pass may decorate
  // the B, but the structural pitches stay explicit in the material.
  {
    CodaDecl coda;
    coda.voice = 0;
    // The cadence takes the LOWER C of the V0 band: the body reaches the band
    // ceiling, so a close on the upper C would end the piece on its highest note.
    // The leading tone B one semitone below still lies inside the band.
    int tonic = kBandLo[0];  // lowest C at or above the band floor.
    while (tonic % 12 != 0) {
      ++tonic;
    }
    appendCadentialSixFourLanding(coda.notes, barTick(coda_start + 2), kTicksPerBar, tonic,
                                  tonic - 1);
    out.material.coda_extensions.push_back(coda);
    pushSpan(asm_ctx, 0, coda_start + 2, coda_start + 3, VoiceIntent::CodaCarrier);
  }

  // V2 cadential bass (PedalCarrier-free explicit roots). Two held half-note
  // chord roots per bar: dominant (G) through the penultimate coda bar, tonic
  // (C) on the final bar -- giving bass_prev = G at the approach beat and
  // bass_now = C at the cadence downbeat.
  {
    int bass_dominant = kBandLo[2];
    while (bass_dominant % 12 != 7) {
      ++bass_dominant;
    }
    int bass_tonic = kBandLo[2];
    while (bass_tonic % 12 != 0) {
      ++bass_tonic;
    }
    FigurationSection bass;
    bass.voice = 2;
    bass.start_tick = barTick(coda_start + 2);
    bass.end_tick = barTick(coda_start + coda_bars);
    // Penultimate coda bar: held dominant (four quarter Gs so every beat,
    // including the cadence approach beat, sounds G).
    for (int beat = 0; beat < 4; ++beat) {
      addNote(bass.notes, barTick(coda_start + 2) + static_cast<Tick>(beat) * kTicksPerBeat,
              kQuarter, bass_dominant);
    }
    // Final coda bar: held tonic (four quarter Cs).
    for (int beat = 0; beat < 4; ++beat) {
      addNote(bass.notes, barTick(coda_start + 3) + static_cast<Tick>(beat) * kTicksPerBeat,
              kQuarter, bass_tonic);
    }
    coalesceConsecutiveSamePitch(bass.notes);
    // Register the design tones like any other figuration. Everything that reads
    // the surface reads this registry, so a section missing from it is silence as
    // far as every later guard is concerned -- and the seam reliever below then
    // sees the preceding span hand over to a rest and leaves its tail alone,
    // which is how the wave walks into this arrival in parallel octaves.
    for (const MaterialNote& note : bass.notes) {
      asm_ctx.theme_tones.record(note.start_tick, 2, static_cast<int>(note.pitch), note.duration);
    }
    out.material.figuration_sections.push_back(bass);
    pushSpan(asm_ctx, 2, coda_start + 2, coda_start + 3, VoiceIntent::FigurationCarrier);
  }

  // V1 inner voice across the 2 cadence bars: held design tones filling the
  // middle register so the close sounds a full triad instead of the bare
  // V0+V2 octaves. The penultimate bar holds the dominant G (consonant with
  // the G bass and with every beat of the V0 approach run); the final bar
  // holds the third of the closing tonic triad -- E, or Eb in minor unless
  // the seed elects the Picardy lift. is_pedal_prep exempts the held tones
  // from the figuration downbeat chord-tone check: the per-bar plan already
  // pins these bars to V -> I, and the held voicing is a design value.
  {
    int inner_dominant = kBandLo[1];
    while (inner_dominant % 12 != 7) {
      ++inner_dominant;
    }
    const bool picardy_third = mode != Mode::Minor || electsPicardy(mode, req.seed);
    int inner_third = kBandLo[1];
    while (inner_third % 12 != (picardy_third ? 4 : 3)) {
      ++inner_third;
    }
    FigurationSection inner;
    inner.voice = 1;
    inner.start_tick = barTick(coda_start + 2);
    inner.end_tick = barTick(coda_start + coda_bars);
    inner.is_pedal_prep = true;
    addNote(inner.notes, barTick(coda_start + 2), kTicksPerBar, inner_dominant);
    addNote(inner.notes, barTick(coda_start + 3), kTicksPerBar, inner_third);
    for (const MaterialNote& note : inner.notes) {
      asm_ctx.theme_tones.record(note.start_tick, 1, static_cast<int>(note.pitch), note.duration);
    }
    out.material.figuration_sections.push_back(inner);
    pushSpan(asm_ctx, 1, coda_start + 2, coda_start + 3, VoiceIntent::FigurationCarrier);
  }

  // Final-cadence annotation: a perfect cadence on the final bar downbeat.
  {
    const Tick six_four_tick = barTick(coda_start + 2);
    for (ChordEvent& chord : out.harmony.chords) {
      if (chord.start_tick == six_four_tick) {
        chord.root_pc = 0;
        chord.quality = ChordQuality::Major;
        chord.degree = RomanNumeral::I;
        chord.inversion = ChordInversion::Second;
        chord.function = HarmonicFunction::T;
        chord.has_degree = true;
        break;
      }
    }
    ChordEvent dominant;
    dominant.start_tick = six_four_tick + kTicksPerBeat;
    dominant.root_pc = 7;
    dominant.quality = ChordQuality::Dominant7;
    dominant.degree = RomanNumeral::V;
    dominant.inversion = ChordInversion::Root;
    dominant.function = HarmonicFunction::D;
    dominant.has_degree = true;
    out.harmony.chords.push_back(dominant);
    std::stable_sort(out.harmony.chords.begin(), out.harmony.chords.end(),
                     [](const ChordEvent& left, const ChordEvent& right) {
                       return left.start_tick < right.start_tick;
                     });
    CadenceEvent cadence;
    cadence.tick = barTick(coda_start + coda_bars - 1);
    cadence.type = electsPicardy(mode, req.seed) ? CadenceType::PicardyThird : CadenceType::Perfect;
    out.harmony.cadences.push_back(cadence);
    out.harmony.cadential_six_fours.push_back(
        {six_four_tick, six_four_tick + kTicksPerBeat, SixFourType::Cadential});
  }
}

namespace {

/// @brief One tone moved after the span holding it was built.
struct PlacedTone {
  Tick start = 0;
  Tick duration = 0;
  VoiceId voice = 0;
  int pitch = 0;
};

/// @brief Spell the free lines of every stated key area in that key.
///
/// A key area is heard only when the lines AROUND the statement follow it. An
/// entry transposed into the dominant while the figuration and the episode keep
/// the home scale does not sound like a modulation: it sounds like a cross
/// relation, the two spellings of one degree striking together. Bending the free
/// lines into the local key removes the contradiction instead of removing the
/// accidental.
///
/// Four things are held back. The statement itself is verbatim thematic
/// material and is never touched here. The countersubject was written in the
/// local key and settled against the statement, so a bend could only undo that
/// choice (settleCountersubjectLine). A tone the bar's chord names is harmony
/// rather than scale and stays whatever key it belongs to, so the bar-downbeat
/// anchors keep satisfying their chord and no bend lands a semitone from a
/// chord tone the local key does not own. And an area whose own statement does
/// not fit its declared key is skipped: a station that states its chord rather
/// than its key leaves the material in the home collection, and re-spelling
/// around it would manufacture the very clash this pass exists to remove.
///
/// @param asm_ctx Assembly whose material is re-spelled in place.
/// @param section_start Tones starting before this tick are left as their builder wrote them.
/// @return Every tone this pass moved, so a later pass reading the placement
///         registry (which keeps the authored tone) can see the current one.
std::vector<PlacedTone> spellFreeLinesInLocalKey(FugueAssembly& asm_ctx, Tick section_start,
                                                 std::vector<PlacedTone> respelled) {
  HarnessFixture& out = *asm_ctx.out;
  const HarmonicPlan& plan = out.harmony;
  const KeyContext home{static_cast<std::uint8_t>(plan.tonic_pc % 12), plan.is_minor};

  struct KeyArea {
    Tick start = 0;
    Tick end = 0;
    KeyContext key;
  };
  Tick piece_end = 0;
  for (const Span& span : out.voice_plan.spans) {
    piece_end = std::max(piece_end, span.end_tick);
  }
  std::vector<KeyArea> areas;
  for (std::size_t idx = 0; idx < plan.modulations.size(); ++idx) {
    const ModulationEvent& modulation = plan.modulations[idx];
    const KeyContext key{static_cast<std::uint8_t>(modulation.to_tonic_pc % 12),
                         modulation.to_is_minor};
    if (key.tonic_pc == home.tonic_pc && key.is_minor == home.is_minor) {
      continue;  // the home key is not an area.
    }
    const Tick end =
        (idx + 1 < plan.modulations.size()) ? plan.modulations[idx + 1].tick : piece_end;
    areas.push_back(KeyArea{modulation.tick, end, key});
  }
  if (areas.empty()) {
    return respelled;
  }

  // A raised leading tone belongs to a minor key's dominant harmony rather than
  // to its collection, so it does not count against a statement's fit.
  const auto agrees = [](int pitch, const KeyContext& key) {
    const int pitch_class = ((pitch % 12) + 12) % 12;
    return inKey(pitch, key) ||
           (key.is_minor && pitch_class == (static_cast<int>(key.tonic_pc) + 11) % 12);
  };
  const auto states_key = [&](const KeyArea& area) {
    const auto fits = [&](const std::vector<MaterialNote>& notes) {
      for (const MaterialNote& note : notes) {
        if (note.start_tick + note.duration <= area.start || note.start_tick >= area.end) {
          continue;
        }
        if (!agrees(static_cast<int>(note.pitch), area.key)) {
          return false;
        }
      }
      return true;
    };
    if (!fits(out.material.subject) ||
        !fits(out.material.use_tonal_answer ? out.material.tonal_answer : out.material.answer)) {
      return false;
    }
    for (const MiddleEntryDecl& entry : out.material.middle_entries) {
      if (!fits(entry.notes)) {
        return false;
      }
    }
    for (const StrettoDecl& stretto : out.material.stretto_entries) {
      if (!fits(stretto.follower_notes)) {
        return false;
      }
    }
    for (const SubjectVariantDecl& variant : out.material.subject_variants) {
      if (!fits(variant.notes)) {
        return false;
      }
    }
    return true;
  };

  // The pitch a voice sounds at a tick, latest move first: the placement
  // registry keeps the authored tone, so a tone this pass has already moved is
  // read back from its own list.
  const auto sounding = [&](VoiceId voice, Tick tick) {
    for (auto moved = respelled.rbegin(); moved != respelled.rend(); ++moved) {
      if (moved->voice == voice && tick >= moved->start && tick < moved->start + moved->duration) {
        return moved->pitch;
      }
    }
    return asm_ctx.theme_tones.soundingPitchInVoice(voice, tick);
  };
  // Perfect-motion classes, ranked. A re-spelling moves a tone by a semitone,
  // which is enough to turn a clean succession into a parallel, and only the
  // motion into the onset can tell: the classes below are all defined by the
  // pair of onsets, so a check that reads one onset cannot see any of them.
  // The lowest tier is not a violation and no motion rule names it: landing on
  // a perfect class the pair was not already on. It is the material every
  // motion rule is made of, and it is invisible to all of them whenever the
  // other voice sustains -- a held theme tone makes every motion rule report
  // None at this onset, and the parallel is then born at the NEXT onset, which
  // this guard does not evaluate. Ranking the arrival itself is what closes
  // that.
  constexpr int kFaultPerfectArrival = 1;
  constexpr int kFaultBattuta = 2;
  constexpr int kFaultHidden = 3;
  constexpr int kFaultAntiParallel = 4;
  constexpr int kFaultParallel = 5;
  const auto motion_fault = [](int prev, int curr, int other_prev, int other_curr) {
    if (prev < 0 || curr < 0 || other_prev < 0 || other_curr < 0) {
      return 0;
    }
    // Which line is the upper one is read from the arrival, as the classifiers
    // themselves read it.
    const bool above = curr >= other_curr;
    const int upper_prev = above ? prev : other_prev;
    const int upper_curr = above ? curr : other_curr;
    const int lower_prev = above ? other_prev : prev;
    const int lower_curr = above ? other_curr : curr;
    switch (classifyPerfectMotion(upper_prev, upper_curr, lower_prev, lower_curr)) {
      case PerfectMotionKind::ParallelFifth:
      case PerfectMotionKind::ParallelOctave:
        return kFaultParallel;
      case PerfectMotionKind::HiddenFifth:
      case PerfectMotionKind::HiddenOctave:
        return kFaultHidden;
      default:
        break;
    }
    if (isAntiParallelPerfectMotion(upper_prev, upper_curr, lower_prev, lower_curr)) {
      return kFaultAntiParallel;
    }
    if (isBattutaMotion(upper_prev, upper_curr, lower_prev, lower_curr)) {
      return kFaultBattuta;
    }
    const int arrival_class = std::abs(upper_curr - lower_curr) % 12;
    const int previous_class = std::abs(upper_prev - lower_prev) % 12;
    if ((arrival_class == 0 || arrival_class == 7) && arrival_class != previous_class) {
      return kFaultPerfectArrival;
    }
    return 0;
  };

  // Every theme statement of the fugue, one line per entry.
  std::vector<const std::vector<MaterialNote>*> statements = {
      &out.material.subject,
      out.material.use_tonal_answer ? &out.material.tonal_answer : &out.material.answer};
  for (const MiddleEntryDecl& entry : out.material.middle_entries)
    statements.push_back(&entry.notes);
  for (const StrettoDecl& stretto : out.material.stretto_entries)
    statements.push_back(&stretto.follower_notes);
  for (const SubjectVariantDecl& variant : out.material.subject_variants)
    statements.push_back(&variant.notes);

  for (const KeyArea& area : areas) {
    if (!states_key(area)) {
      continue;
    }
    const auto respell = [&](MaterialNote& note, VoiceId voice, Tick next_tick, int next_pitch) {
      if (note.start_tick < area.start || note.start_tick >= area.end) {
        return;
      }
      if (note.start_tick < section_start) {
        return;
      }
      const int pitch = static_cast<int>(note.pitch);
      // The area's key as spelled under the chord and the statement tone at the
      // note, so a passing tone takes the leading tone either of them sounds.
      const Mode area_mode = area.key.is_minor ? Mode::Minor : Mode::Major;
      detail::PcMask harmony_pcs = rule_helpers::chordPcsAt(plan, note.start_tick);
      for (const std::vector<MaterialNote>* line : statements)
        harmony_pcs =
            detail::withSoundingTone(harmony_pcs, soundingMaterialPitch(*line, note.start_tick),
                                     area.key.tonic_pc, area_mode);
      if (detail::inSpelledScale(pitch, area.key.tonic_pc, area_mode, harmony_pcs)) {
        return;
      }
      const int bent = bendIntoKey(pitch, area.key, harmony_pcs);
      if (bent == pitch || bent < 0 || bent > 127) {
        return;
      }
      if (chordKeepsSpelling(plan, note.start_tick, pitch, bent, area.key)) {
        return;
      }
      // A moved tone is one end of two successions -- the arrival at it and the
      // departure from it -- and either can be the one that turns perfect. Both
      // are read one tick before their onset, which is where every voice still
      // sounds what it brought into it, the same reading the counterpoint audit
      // takes at its own previous onset.
      const auto worsens = [&](Tick tick, int bent_prev, int bent_curr, int held_prev,
                               int held_curr) {
        if (bent_prev < 0 || bent_curr < 0) {
          return false;
        }
        const Tick before = tick > 0 ? tick - 1 : Tick{0};
        int bent_fault = 0;
        int held_fault = 0;
        for (VoiceId other = 0; other < kFugueVoices; ++other) {
          if (other == voice) {
            continue;
          }
          const int other_prev = sounding(other, before);
          const int other_curr = sounding(other, tick);
          bent_fault =
              std::max(bent_fault, motion_fault(bent_prev, bent_curr, other_prev, other_curr));
          held_fault =
              std::max(held_fault, motion_fault(held_prev, held_curr, other_prev, other_curr));
        }
        return bent_fault > held_fault;
      };
      const int previous_pitch =
          sounding(voice, note.start_tick > 0 ? note.start_tick - 1 : Tick{0});
      if (bent == previous_pitch || bent == next_pitch) {
        return;  // a step re-spelled onto its neighbour is a repeat, not a line.
      }
      if (worsens(note.start_tick, previous_pitch, bent, previous_pitch, pitch)) {
        return;  // the spelling is not worth a worse arrival.
      }
      if (worsens(next_tick, bent, next_pitch, pitch, next_pitch)) {
        return;  // nor a worse departure.
      }
      // Nor a vertical the tone it replaces did not have: the same order of
      // preference the accompaniment's own anchor guard uses one layer down.
      bool held_consonant = true;
      bool bent_consonant = true;
      for (VoiceId other = 0; other < kFugueVoices; ++other) {
        if (other == voice) {
          continue;
        }
        const int concurrent = sounding(other, note.start_tick);
        if (concurrent < 0) {
          continue;
        }
        held_consonant = held_consonant && isConsonantPair(pitch, concurrent);
        bent_consonant = bent_consonant && isConsonantPair(bent, concurrent);
      }
      if (held_consonant && !bent_consonant) {
        return;
      }
      note.pitch = static_cast<std::uint8_t>(bent);
      respelled.push_back(PlacedTone{note.start_tick, note.duration, voice, bent});
    };
    const auto respell_line = [&](std::vector<MaterialNote>& notes, VoiceId voice) {
      for (std::size_t idx = 0; idx < notes.size(); ++idx) {
        const bool has_next = idx + 1 < notes.size();
        const Tick next_tick = has_next ? notes[idx + 1].start_tick : Tick{0};
        const int next_pitch = has_next ? static_cast<int>(notes[idx + 1].pitch) : -1;
        respell(notes[idx], voice, next_tick, next_pitch);
      }
    };
    for (FigurationSection& section : out.material.figuration_sections) {
      respell_line(section.notes, section.voice);
    }
    for (SequenceTemplate& sequence : out.material.sequence_templates) {
      std::vector<MaterialNote> notes;
      notes.reserve(sequence.seed_pitches.size());
      Tick cursor = sequence.target_start_tick;
      for (std::size_t idx = 0; idx < sequence.seed_pitches.size(); ++idx) {
        MaterialNote note;
        note.start_tick = cursor;
        note.duration = sequence.seed_durations[idx];
        note.pitch = sequence.seed_pitches[idx];
        notes.push_back(note);
        cursor += note.duration;
      }
      respell_line(notes, sequence.voice);
      for (std::size_t idx = 0; idx < notes.size(); ++idx) {
        sequence.seed_pitches[idx] = notes[idx].pitch;
      }
    }
  }
  return respelled;
}

/// @brief Keep the free figuration off the other inflection of a degree a theme
///        statement is sounding.
///
/// In minor the sixth and seventh degrees each have two spellings, and the
/// figuration chooses its own from the bar's chord while the statement above or
/// below it keeps the one it was written with. Where both sound together the
/// two spellings strike as a false relation. The figuration tone takes the
/// statement's spelling, or else the nearest tone of the bar's chord that is
/// clear of it; a candidate that would leap by an augmented second or a tritone,
/// cross a voice, form a strict parallel or leave a bar's opening tone off the
/// chord is not taken.
///
/// @param asm_ctx Assembly whose figuration is re-spelled in place.
/// @param section_start Tones starting before this tick are left as their builder wrote them.
/// @param replaced Tones already moved after their span was built.
/// @return Every tone moved so far, this pass's included.
std::vector<PlacedTone> agreeWithThemeInflections(FugueAssembly& asm_ctx, Tick section_start,
                                                  std::vector<PlacedTone> replaced) {
  HarnessFixture& out = *asm_ctx.out;
  const HarmonicPlan& plan = out.harmony;
  struct ThemeTone {
    Tick start;
    Tick end;
    int pitch;
  };
  std::vector<ThemeTone> theme;
  const auto collect = [&](const std::vector<MaterialNote>& notes) {
    for (const MaterialNote& note : notes)
      theme.push_back({note.start_tick, note.start_tick + note.duration, note.pitch});
  };
  collect(out.material.subject);
  collect(out.material.use_tonal_answer ? out.material.tonal_answer : out.material.answer);
  for (const MiddleEntryDecl& entry : out.material.middle_entries)
    collect(entry.notes);
  for (const StrettoDecl& stretto : out.material.stretto_entries)
    collect(stretto.follower_notes);
  for (const SubjectVariantDecl& variant : out.material.subject_variants)
    collect(variant.notes);

  // The two spellings of the minor sixth and seventh degrees.
  const auto inflected_pair = [](int left, int right, const KeyContext& key) {
    if (!key.is_minor)
      return false;
    const int lo = std::min((left - key.tonic_pc + 120) % 12, (right - key.tonic_pc + 120) % 12);
    const int hi = std::max((left - key.tonic_pc + 120) % 12, (right - key.tonic_pc + 120) % 12);
    return (lo == 8 && hi == 9) || (lo == 10 && hi == 11);
  };
  const auto clashing_theme = [&](int pitch, Tick start, Tick end, const KeyContext& key) {
    for (const ThemeTone& tone : theme) {
      if (tone.start < end && start < tone.end && inflected_pair(pitch, tone.pitch, key))
        return tone.pitch;
    }
    return -1;
  };
  const auto sounding = [&](VoiceId voice, Tick tick) {
    for (auto moved = replaced.rbegin(); moved != replaced.rend(); ++moved) {
      if (moved->voice == voice && tick >= moved->start && tick < moved->start + moved->duration)
        return moved->pitch;
    }
    return asm_ctx.theme_tones.soundingPitchInVoice(voice, tick);
  };

  for (FigurationSection& section : out.material.figuration_sections) {
    const VoiceId voice = section.voice;
    for (MaterialNote& note : section.notes) {
      const Tick start = note.start_tick;
      const Tick end = note.start_tick + note.duration;
      const KeyContext key = rule_helpers::keyAt(plan, start);
      const int pitch = static_cast<int>(note.pitch);
      const int theme_pitch = clashing_theme(pitch, start, end, key);
      if (theme_pitch < 0 || start == 0 || start < section_start)
        continue;
      const int prev = sounding(voice, start - 1);
      const int next = sounding(voice, end);
      std::vector<ConcurrentMotion> motions;
      for (VoiceId other = 0; other < kFugueVoices; ++other) {
        if (other != voice)
          motions.push_back({other, sounding(other, start - 1), sounding(other, start)});
      }
      std::vector<int> candidates;
      // The statement's own spelling, at the octave of the displaced tone.
      candidates.push_back(pitch + ((theme_pitch - pitch) % 12 + 12) % 12 -
                           (((theme_pitch - pitch) % 12 + 12) % 12 > 6 ? 12 : 0));
      const detail::PcMask chord_pcs = rule_helpers::chordPcsAt(plan, start);
      for (int dist = 1; dist <= 4; ++dist) {
        for (const int cand : {pitch - dist, pitch + dist}) {
          if (chord_pcs & detail::pcBit(((cand % 12) + 12) % 12))
            candidates.push_back(cand);
        }
      }
      MaterialPairChooser chooser(prev, motions);
      for (std::size_t rank = 0; rank < candidates.size(); ++rank) {
        const int cand = candidates[rank];
        if (cand < kBandLo[voice] || cand > kBandHi[voice] || cand == prev || cand == next ||
            clashing_theme(cand, start, end, key) >= 0)
          continue;
        // A bar's opening tone is its harmonic anchor and stays a chord tone.
        if (start % kTicksPerBar == 0 && !(chord_pcs & detail::pcBit(((cand % 12) + 12) % 12)))
          continue;
        bool melodic_fault = false;
        for (const int neighbour : {prev, next}) {
          if (neighbour < 0)
            continue;
          melodic_fault = melodic_fault || std::abs(cand - neighbour) % 12 == 6 ||
                          detail::isAugmentedSecondClass(neighbour, cand, key.tonic_pc,
                                                         key.is_minor ? Mode::Minor : Mode::Major);
        }
        bool departs_parallel = false;
        for (VoiceId other = 0; other < kFugueVoices && next >= 0; ++other) {
          if (other != voice)
            departs_parallel =
                departs_parallel ||
                isStrictParallelPerfect(cand, next, sounding(other, end - 1), sounding(other, end));
        }
        if (melodic_fault || departs_parallel)
          continue;
        chooser.offer(
            cand, static_cast<int>(rank),
            crossesSoundingVoices(asm_ctx.theme_tones, voice, kFugueVoices, cand, start, end));
      }
      if (chooser.best() < 0 || chooser.bestCrosses() || chooser.bestFault() == PairFault::kStrict)
        continue;
      note.pitch = static_cast<std::uint8_t>(chooser.best());
      replaced.push_back(PlacedTone{start, note.duration, voice, chooser.best()});
    }
  }
  return replaced;
}

/// A figuration section that hands its voice to a theme entry at `seam`, paired
/// with the bass figuration that starts on the same tick.
struct FigurationHandoff {
  std::size_t outgoing_section = 0;
  std::size_t bass_section = 0;
  Tick seam = 0;
};

struct HandoffToneSlot {
  MaterialNote* note = nullptr;
  VoiceId voice = 0;
  int original = -1;
  KeyContext key;
  std::vector<int> candidates;
};

struct HandoffFaultCounts {
  int parallel = 0;
  int anti_parallel = 0;
  int hidden = 0;
  int battuta = 0;
  int bass_fourths = 0;
  int seam_battuta = 0;
  int seam_bass_fourths = 0;
};

bool isFugueThemeEntry(VoiceIntent intent) {
  switch (intent) {
    case VoiceIntent::SubjectCarrier:
    case VoiceIntent::AnswerCarrier:
    case VoiceIntent::MiddleEntryCarrier:
    case VoiceIntent::StrettoCarrier:
    case VoiceIntent::SubjectCarrierAugmented:
    case VoiceIntent::SubjectCarrierDiminished:
    case VoiceIntent::SubjectCarrierInverted:
      return true;
    default:
      return false;
  }
}

bool anchorsHandoffBarHarmony(const HarmonicPlan& plan, Tick tick, int pitch) {
  if (tick % kTicksPerBar != 0)
    return true;
  const ChordEvent* chord = rule_helpers::chordAt(plan, tick);
  if (chord == nullptr)
    return false;
  std::size_t tone_count = 0;
  const auto tones = chordPitchClasses(*chord, &tone_count);
  const int pc = ((pitch % 12) + 12) % 12;
  for (std::size_t idx = 0; idx < tone_count; ++idx) {
    if (tones[idx] == pc)
      return true;
  }
  return false;
}

std::vector<int> handoffPitchCandidates(const HarmonicPlan& plan, VoiceId voice,
                                        const MaterialNote& note) {
  const KeyContext key = localKeyAt(plan, note.start_tick);
  std::vector<int> candidates;
  for (int pitch = kBandLo[voice]; pitch <= kBandHi[voice]; ++pitch) {
    if (inKey(pitch, key) && anchorsHandoffBarHarmony(plan, note.start_tick, pitch))
      candidates.push_back(pitch);
  }
  std::stable_sort(candidates.begin(), candidates.end(), [&](int a, int b) {
    const int da = std::abs(a - static_cast<int>(note.pitch));
    const int db = std::abs(b - static_cast<int>(note.pitch));
    return da == db ? a < b : da < db;
  });
  return candidates;
}

std::vector<FigurationHandoff> findFigurationHandoffs(const FugueAssembly& asm_ctx) {
  const Material& material = asm_ctx.out->material;
  std::vector<FigurationHandoff> handoffs;
  for (std::size_t outgoing_idx = 0; outgoing_idx < material.figuration_sections.size();
       ++outgoing_idx) {
    const FigurationSection& outgoing = material.figuration_sections[outgoing_idx];
    if (outgoing.voice >= kFugueVoices || outgoing.voice == 2 || outgoing.notes.empty())
      continue;
    const MaterialNote& tail = outgoing.notes.back();
    const Tick seam = tail.start_tick + tail.duration;
    if (seam != outgoing.end_tick)
      continue;
    const bool has_entry = std::any_of(asm_ctx.out->voice_plan.spans.begin(),
                                       asm_ctx.out->voice_plan.spans.end(), [&](const Span& span) {
                                         return span.voice == outgoing.voice &&
                                                span.start_tick == seam &&
                                                isFugueThemeEntry(span.intent);
                                       });
    if (!has_entry)
      continue;
    for (std::size_t bass_idx = 0; bass_idx < material.figuration_sections.size(); ++bass_idx) {
      const FigurationSection& bass = material.figuration_sections[bass_idx];
      if (bass_idx != outgoing_idx && bass.voice == 2 && bass.start_tick == seam &&
          !bass.notes.empty() && bass.notes.front().start_tick == seam &&
          bass.notes.front().duration > 0) {
        handoffs.push_back({outgoing_idx, bass_idx, seam});
      }
    }
  }
  std::stable_sort(
      handoffs.begin(), handoffs.end(),
      [](const FigurationHandoff& a, const FigurationHandoff& b) { return a.seam < b.seam; });
  return handoffs;
}

std::vector<Tick> handoffEventTicks(const Material& material) {
  std::vector<Tick> ticks;
  const auto collect = [&](const std::vector<MaterialNote>& notes) {
    for (const MaterialNote& note : notes) {
      ticks.push_back(note.start_tick);
      ticks.push_back(note.start_tick + note.duration);
    }
  };
  collect(material.subject);
  collect(material.answer);
  collect(material.tonal_answer);
  collect(material.countersubject);
  for (const FigurationSection& section : material.figuration_sections)
    collect(section.notes);
  for (const MiddleEntryDecl& entry : material.middle_entries)
    collect(entry.notes);
  for (const StrettoDecl& stretto : material.stretto_entries)
    collect(stretto.follower_notes);
  for (const SubjectVariantDecl& variant : material.subject_variants)
    collect(variant.notes);
  for (const CodaDecl& coda : material.coda_extensions)
    collect(coda.notes);
  for (const PedalPointDecl& pedal : material.pedal_points) {
    ticks.push_back(pedal.start_tick);
    ticks.push_back(pedal.start_tick + pedal.duration);
  }
  for (const SequenceTemplate& sequence : material.sequence_templates) {
    for (std::uint8_t step = 0; step < sequence.num_steps; ++step) {
      Tick cursor = sequence.target_start_tick + sequence.step_length_ticks * step;
      for (Tick duration : sequence.seed_durations) {
        ticks.push_back(cursor);
        cursor += duration;
        ticks.push_back(cursor);
      }
    }
  }
  std::sort(ticks.begin(), ticks.end());
  ticks.erase(std::unique(ticks.begin(), ticks.end()), ticks.end());
  return ticks;
}

int handoffBasePitch(const FugueAssembly& asm_ctx, const std::vector<PlacedTone>& replaced,
                     VoiceId voice, Tick tick) {
  for (auto moved = replaced.rbegin(); moved != replaced.rend(); ++moved) {
    if (moved->voice == voice && tick >= moved->start && tick < moved->start + moved->duration)
      return moved->pitch;
  }
  return asm_ctx.theme_tones.soundingPitchInVoice(voice, tick);
}

bool handoffBassIsPedal(const FugueAssembly& asm_ctx, Tick tick) {
  for (const Span& span : asm_ctx.out->voice_plan.spans) {
    if (span.voice == 2 && span.intent == VoiceIntent::PedalCarrier && span.start_tick <= tick &&
        tick < span.end_tick)
      return true;
  }
  return false;
}

bool formsHandoffAugmentedSecond(int a, int b, const KeyContext& key) {
  if (!key.is_minor || std::abs(a - b) != 3)
    return false;
  const int sixth_pc = (static_cast<int>(key.tonic_pc) + 8) % 12;
  const int leading_pc = (static_cast<int>(key.tonic_pc) + 11) % 12;
  const int a_pc = ((a % 12) + 12) % 12;
  const int b_pc = ((b % 12) + 12) % 12;
  return (a_pc == sixth_pc && b_pc == leading_pc) || (a_pc == leading_pc && b_pc == sixth_pc);
}

/// Precomputes the unchanged sounding context once for a bounded handoff
/// window. Both candidate families use the same event, motion, and quarter grid.
class HandoffWindow {
 public:
  HandoffWindow(const FugueAssembly& asm_ctx, const std::vector<PlacedTone>& replaced,
                const std::array<HandoffToneSlot, 4>& slots, std::array<bool, 4> active,
                const std::vector<Tick>& event_ticks, Tick seam)
      : asm_ctx_(asm_ctx), replaced_(replaced), slots_(slots), active_(active), seam_(seam) {
    window_start_ = std::numeric_limits<Tick>::max();
    Tick latest_release = seam;
    for (std::size_t idx = 0; idx < slots_.size(); ++idx) {
      if (!active_[idx])
        continue;
      window_start_ = std::min(window_start_, slots_[idx].note->start_tick);
      latest_release =
          std::max(latest_release, slots_[idx].note->start_tick + slots_[idx].note->duration);
    }
    window_end_ = latest_release + kQuarter;

    Tick previous_tick = 0;
    bool has_previous = false;
    std::vector<Tick> ticks;
    for (Tick tick : event_ticks) {
      if (tick < window_start_) {
        previous_tick = tick;
        has_previous = true;
      } else if (tick <= window_end_) {
        ticks.push_back(tick);
      }
    }
    ticks.push_back(seam_);
    ticks.push_back(window_end_);
    ticks.insert(ticks.begin(), has_previous ? previous_tick : window_start_);
    std::sort(ticks.begin(), ticks.end());
    ticks.erase(std::unique(ticks.begin(), ticks.end()), ticks.end());
    for (Tick tick : ticks)
      motion_.push_back({tick, basePitches(tick)});

    first_quarter_ = (window_start_ / kQuarter) * kQuarter;
    if (first_quarter_ >= kQuarter)
      first_quarter_ -= kQuarter;
    for (Tick tick = first_quarter_; tick < window_end_; tick += kQuarter) {
      quarter_.push_back({tick, basePitches(tick), basePitches(tick + kQuarter),
                          handoffBassIsPedal(asm_ctx_, tick)});
    }
    seam_base_ = basePitches(seam_);
    seam_next_base_ = basePitches(seam_ + kQuarter);
    seam_is_pedal_ = handoffBassIsPedal(asm_ctx_, seam_);

    for (std::size_t idx = 0; idx < slots_.size(); ++idx) {
      if (!active_[idx])
        continue;
      before_[idx] = handoffBasePitch(
          asm_ctx_, replaced_, slots_[idx].voice,
          slots_[idx].note->start_tick > 0 ? slots_[idx].note->start_tick - 1 : Tick{0});
      after_[idx] = handoffBasePitch(asm_ctx_, replaced_, slots_[idx].voice,
                                     slots_[idx].note->start_tick + slots_[idx].note->duration);
      for (std::size_t neighbor = 0; neighbor < slots_.size(); ++neighbor) {
        if (!active_[neighbor] || neighbor == idx || slots_[neighbor].voice != slots_[idx].voice)
          continue;
        if (slots_[neighbor].note->start_tick + slots_[neighbor].note->duration ==
            slots_[idx].note->start_tick)
          previous_slot_[idx] = static_cast<int>(neighbor);
        if (slots_[neighbor].note->start_tick ==
            slots_[idx].note->start_tick + slots_[idx].note->duration)
          next_slot_[idx] = static_cast<int>(neighbor);
      }
    }
  }

  HandoffFaultCounts evaluate(const std::array<int, 4>& pitches) const {
    HandoffFaultCounts counts;
    for (std::size_t idx = 1; idx < motion_.size(); ++idx) {
      const auto previous = soundingAt(motion_[idx - 1], pitches);
      const auto current = soundingAt(motion_[idx], pitches);
      for (VoiceId upper = 0; upper < kFugueVoices; ++upper) {
        for (VoiceId lower = static_cast<VoiceId>(upper + 1); lower < kFugueVoices; ++lower) {
          const int up_prev = previous[upper];
          const int up_now = current[upper];
          const int low_prev = previous[lower];
          const int low_now = current[lower];
          if (up_prev < 0 || up_now < 0 || low_prev < 0 || low_now < 0)
            continue;
          switch (classifyPerfectMotion(up_prev, up_now, low_prev, low_now)) {
            case PerfectMotionKind::ParallelFifth:
            case PerfectMotionKind::ParallelOctave:
              ++counts.parallel;
              break;
            case PerfectMotionKind::HiddenFifth:
            case PerfectMotionKind::HiddenOctave:
              ++counts.hidden;
              break;
            case PerfectMotionKind::None:
              break;
          }
          if (isAntiParallelPerfectMotion(up_prev, up_now, low_prev, low_now))
            ++counts.anti_parallel;
          if (isBattutaMotion(up_prev, up_now, low_prev, low_now)) {
            ++counts.battuta;
            if (motion_[idx].tick == seam_)
              ++counts.seam_battuta;
          }
        }
      }
    }
    for (const QuarterSample& sample : quarter_) {
      const auto current = soundingAt(sample.tick, sample.current, pitches);
      const auto next = soundingAt(sample.tick + kQuarter, sample.next, pitches);
      const int unresolved = unresolvedBassFourth(current, next, sample.pedal);
      counts.bass_fourths += unresolved;
      if (sample.tick == seam_)
        counts.seam_bass_fourths = unresolved;
    }
    if (seam_ < first_quarter_ || seam_ >= window_end_ || seam_ % kQuarter != 0) {
      const int unresolved = unresolvedBassFourth(
          soundingAt(seam_, seam_base_, pitches),
          soundingAt(seam_ + kQuarter, seam_next_base_, pitches), seam_is_pedal_);
      counts.seam_bass_fourths = unresolved;
    }
    return counts;
  }

  bool preservesOrderAndConsonance(const std::array<int, 4>& pitches) const {
    for (const MotionSample& sample : motion_) {
      const auto before = sample.base;
      const auto after = soundingAt(sample, pitches);
      for (VoiceId voice = 0; voice + 1 < kFugueVoices; ++voice) {
        if (after[voice] >= 0 && after[voice + 1] >= 0 && after[voice] < after[voice + 1])
          return false;
      }
      for (VoiceId upper = 0; upper < kFugueVoices; ++upper) {
        for (VoiceId lower = static_cast<VoiceId>(upper + 1); lower < kFugueVoices; ++lower) {
          if (before[upper] >= 0 && before[lower] >= 0 && after[upper] >= 0 && after[lower] >= 0 &&
              isConsonantPair(before[upper], before[lower]) &&
              !isConsonantPair(after[upper], after[lower]))
            return false;
        }
      }
    }
    return true;
  }

  bool melodyIsAdmissible(const std::array<int, 4>& pitches) const {
    for (std::size_t idx = 0; idx < slots_.size(); ++idx) {
      if (!active_[idx])
        continue;
      const HandoffToneSlot& slot = slots_[idx];
      int previous = before_[idx];
      int next = after_[idx];
      int original_previous = previous;
      int original_next = next;
      if (previous_slot_[idx] >= 0) {
        const std::size_t neighbor = static_cast<std::size_t>(previous_slot_[idx]);
        previous = pitches[neighbor];
        original_previous = slots_[neighbor].original;
      }
      if (next_slot_[idx] >= 0) {
        const std::size_t neighbor = static_cast<std::size_t>(next_slot_[idx]);
        next = pitches[neighbor];
        original_next = slots_[neighbor].original;
      }
      if (previous >= 0) {
        const int old_interval = std::abs(slot.original - original_previous);
        const int entry_limit = std::max(7, old_interval);
        if (std::abs(pitches[idx] - previous) > entry_limit ||
            (old_interval % 12 != 6 && std::abs(pitches[idx] - previous) % 12 == 6) ||
            formsHandoffAugmentedSecond(previous, pitches[idx], slot.key))
          return false;
      }
      if (next >= 0) {
        const int old_interval = std::abs(slot.original - original_next);
        const int exit_limit = std::max(12, old_interval);
        const KeyContext next_key =
            localKeyAt(asm_ctx_.out->harmony, slot.note->start_tick + slot.note->duration);
        if (std::abs(pitches[idx] - next) > exit_limit ||
            (old_interval % 12 != 6 && std::abs(pitches[idx] - next) % 12 == 6) ||
            formsHandoffAugmentedSecond(pitches[idx], next, next_key))
          return false;
      }
    }
    return true;
  }

  bool accepts(const HandoffFaultCounts& candidate, const HandoffFaultCounts& original) const {
    return candidate.parallel <= original.parallel &&
           candidate.anti_parallel <= original.anti_parallel &&
           candidate.hidden <= original.hidden && candidate.battuta <= original.battuta &&
           candidate.bass_fourths <= original.bass_fourths && candidate.seam_battuta == 0 &&
           candidate.seam_bass_fourths == 0 &&
           (candidate.battuta < original.battuta || candidate.bass_fourths < original.bass_fourths);
  }

 private:
  struct MotionSample {
    Tick tick = 0;
    std::array<int, kFugueVoices> base{};
  };
  struct QuarterSample {
    Tick tick = 0;
    std::array<int, kFugueVoices> current{};
    std::array<int, kFugueVoices> next{};
    bool pedal = false;
  };

  std::array<int, kFugueVoices> basePitches(Tick tick) const {
    std::array<int, kFugueVoices> pitches{};
    for (VoiceId voice = 0; voice < kFugueVoices; ++voice)
      pitches[voice] = handoffBasePitch(asm_ctx_, replaced_, voice, tick);
    return pitches;
  }

  std::array<int, kFugueVoices> soundingAt(const MotionSample& sample,
                                           const std::array<int, 4>& pitches) const {
    return soundingAt(sample.tick, sample.base, pitches);
  }

  std::array<int, kFugueVoices> soundingAt(Tick tick, std::array<int, kFugueVoices> base,
                                           const std::array<int, 4>& pitches) const {
    for (std::size_t idx = 0; idx < slots_.size(); ++idx) {
      if (!active_[idx])
        continue;
      const HandoffToneSlot& slot = slots_[idx];
      if (tick < slot.note->start_tick || tick >= slot.note->start_tick + slot.note->duration)
        continue;
      int latest = static_cast<int>(idx);
      for (std::size_t other = idx + 1; other < slots_.size(); ++other) {
        if (active_[other] && slots_[other].voice == slot.voice &&
            tick >= slots_[other].note->start_tick &&
            tick < slots_[other].note->start_tick + slots_[other].note->duration &&
            slots_[other].note->start_tick >=
                slots_[static_cast<std::size_t>(latest)].note->start_tick)
          latest = static_cast<int>(other);
      }
      base[slot.voice] = pitches[static_cast<std::size_t>(latest)];
    }
    return base;
  }

  static int unresolvedBassFourth(const std::array<int, kFugueVoices>& current,
                                  const std::array<int, kFugueVoices>& next, bool pedal) {
    if (pedal)
      return 0;
    int bass = std::numeric_limits<int>::max();
    int next_bass = std::numeric_limits<int>::max();
    for (VoiceId voice = 0; voice < kFugueVoices; ++voice) {
      if (current[voice] >= 0)
        bass = std::min(bass, current[voice]);
      if (next[voice] >= 0)
        next_bass = std::min(next_bass, next[voice]);
    }
    if (bass == std::numeric_limits<int>::max() || next_bass != bass)
      return 0;
    int unresolved = 0;
    for (VoiceId voice = 0; voice < kFugueVoices; ++voice) {
      const int upper = current[voice];
      if (upper > bass && (upper - bass) % 12 == 5 && next[voice] != upper - 1 &&
          next[voice] != upper - 2)
        ++unresolved;
    }
    return unresolved;
  }

  const FugueAssembly& asm_ctx_;
  const std::vector<PlacedTone>& replaced_;
  const std::array<HandoffToneSlot, 4>& slots_;
  std::array<bool, 4> active_;
  Tick seam_ = 0;
  Tick window_start_ = 0;
  Tick window_end_ = 0;
  Tick first_quarter_ = 0;
  std::array<int, kFugueVoices> seam_base_{};
  std::array<int, kFugueVoices> seam_next_base_{};
  bool seam_is_pedal_ = false;
  std::array<int, 4> before_{{-1, -1, -1, -1}};
  std::array<int, 4> after_{{-1, -1, -1, -1}};
  std::array<int, 4> previous_slot_{{-1, -1, -1, -1}};
  std::array<int, 4> next_slot_{{-1, -1, -1, -1}};
  std::vector<MotionSample> motion_;
  std::vector<QuarterSample> quarter_;
};

bool hasTargetFault(const HandoffFaultCounts& counts) {
  return counts.seam_battuta > 0 || counts.seam_bass_fourths > 0;
}

void setHandoffSlot(HandoffToneSlot* slot, MaterialNote* note, VoiceId voice,
                    const HarmonicPlan& plan) {
  slot->note = note;
  slot->voice = voice;
  slot->original = static_cast<int>(note->pitch);
  slot->key = localKeyAt(plan, note->start_tick);
  slot->candidates = handoffPitchCandidates(plan, voice, *note);
}

struct IncomingFreeHead {
  MaterialNote* note = nullptr;
  VoiceId voice = 0;
  bool ambiguous = false;
};

IncomingFreeHead findIncomingFreeHead(Material& material, const VoicePlan& voice_plan, Tick seam,
                                      VoiceId outgoing_voice, const FigurationSection* bass_section,
                                      const FigurationSection* outgoing_section) {
  IncomingFreeHead incoming;
  for (const Span& span : voice_plan.spans) {
    if (span.intent != VoiceIntent::CountersubjectCarrier || span.start_tick > seam ||
        seam >= span.end_tick)
      continue;
    for (MaterialNote& note : material.countersubject) {
      if (note.start_tick != seam || note.duration == 0)
        continue;
      if (incoming.note != nullptr && (incoming.note != &note || incoming.voice != span.voice)) {
        incoming.ambiguous = true;
        return incoming;
      }
      incoming.note = &note;
      incoming.voice = span.voice;
    }
  }
  if (incoming.note != nullptr || incoming.ambiguous)
    return incoming;
  for (FigurationSection& section : material.figuration_sections) {
    if (&section != outgoing_section && &section != bass_section &&
        section.voice != outgoing_voice && section.voice != 2 && section.start_tick == seam &&
        !section.notes.empty() && section.notes.front().start_tick == seam) {
      if (incoming.note != nullptr && incoming.voice != section.voice) {
        incoming.ambiguous = true;
        return incoming;
      }
      incoming.note = &section.notes.front();
      incoming.voice = section.voice;
    }
  }
  return incoming;
}

std::vector<PlacedTone> relieveFigurationHandoffsTwoSlot(FugueAssembly& asm_ctx, Tick section_start,
                                                         std::vector<PlacedTone> replaced) {
  Material& material = asm_ctx.out->material;
  const std::vector<FigurationHandoff> handoffs = findFigurationHandoffs(asm_ctx);
  const std::vector<Tick> event_ticks = handoffEventTicks(material);
  constexpr std::array<bool, 4> kTwoSlots = {false, true, false, true};
  for (const FigurationHandoff& handoff : handoffs) {
    FigurationSection& outgoing = material.figuration_sections[handoff.outgoing_section];
    FigurationSection& bass_section = material.figuration_sections[handoff.bass_section];
    MaterialNote& tail = outgoing.notes.back();
    MaterialNote& bass_head = bass_section.notes.front();
    if (tail.start_tick < section_start)
      continue;
    std::array<HandoffToneSlot, 4> slots{};
    setHandoffSlot(&slots[1], &tail, outgoing.voice, asm_ctx.out->harmony);
    setHandoffSlot(&slots[3], &bass_head, bass_section.voice, asm_ctx.out->harmony);
    if (slots[1].candidates.empty() || slots[3].candidates.empty())
      continue;
    const std::array<int, 4> original = {-1, slots[1].original, -1, slots[3].original};
    const HandoffWindow window(asm_ctx, replaced, slots, kTwoSlots, event_ticks, handoff.seam);
    const HandoffFaultCounts original_faults = window.evaluate(original);
    if (!hasTargetFault(original_faults))
      continue;

    bool found = false;
    int best_displacement = std::numeric_limits<int>::max();
    std::array<int, 4> best = original;
    for (int tail_pitch : slots[1].candidates) {
      for (int bass_pitch : slots[3].candidates) {
        if (tail_pitch == slots[1].original && bass_pitch == slots[3].original)
          continue;
        std::array<int, 4> candidate = original;
        candidate[1] = tail_pitch;
        candidate[3] = bass_pitch;
        const int displacement =
            std::abs(tail_pitch - original[1]) + std::abs(bass_pitch - original[3]);
        if (displacement >= best_displacement || !window.melodyIsAdmissible(candidate) ||
            !window.preservesOrderAndConsonance(candidate))
          continue;
        const HandoffFaultCounts faults = window.evaluate(candidate);
        if (!window.accepts(faults, original_faults))
          continue;
        found = true;
        best_displacement = displacement;
        best = candidate;
      }
    }
    if (!found)
      continue;
    tail.pitch = static_cast<std::uint8_t>(best[1]);
    bass_head.pitch = static_cast<std::uint8_t>(best[3]);
    replaced.push_back({tail.start_tick, tail.duration, outgoing.voice, best[1]});
    replaced.push_back({bass_head.start_tick, bass_head.duration, bass_section.voice, best[3]});
  }
  return replaced;
}

std::vector<PlacedTone> relieveFigurationHandoffsFourSlot(FugueAssembly& asm_ctx,
                                                          Tick section_start,
                                                          std::vector<PlacedTone> replaced) {
  Material& material = asm_ctx.out->material;
  const std::vector<FigurationHandoff> handoffs = findFigurationHandoffs(asm_ctx);
  const std::vector<Tick> event_ticks = handoffEventTicks(material);
  constexpr std::array<bool, 4> kFourSlots = {true, true, true, true};
  for (const FigurationHandoff& handoff : handoffs) {
    FigurationSection& outgoing = material.figuration_sections[handoff.outgoing_section];
    FigurationSection& bass_section = material.figuration_sections[handoff.bass_section];
    if (outgoing.notes.size() < 2)
      continue;
    MaterialNote& tail = outgoing.notes.back();
    MaterialNote& penultimate = outgoing.notes[outgoing.notes.size() - 2];
    MaterialNote& bass_head = bass_section.notes.front();
    if (penultimate.start_tick + penultimate.duration != tail.start_tick ||
        penultimate.start_tick < section_start)
      continue;
    const IncomingFreeHead incoming = findIncomingFreeHead(
        material, asm_ctx.out->voice_plan, handoff.seam, outgoing.voice, &bass_section, &outgoing);
    if (incoming.note == nullptr || incoming.ambiguous || incoming.voice >= kFugueVoices ||
        incoming.voice == outgoing.voice || incoming.voice == 2)
      continue;

    std::array<HandoffToneSlot, 4> slots{};
    setHandoffSlot(&slots[0], &penultimate, outgoing.voice, asm_ctx.out->harmony);
    setHandoffSlot(&slots[1], &tail, outgoing.voice, asm_ctx.out->harmony);
    setHandoffSlot(&slots[2], incoming.note, incoming.voice, asm_ctx.out->harmony);
    setHandoffSlot(&slots[3], &bass_head, bass_section.voice, asm_ctx.out->harmony);
    if (std::any_of(slots.begin(), slots.end(),
                    [](const HandoffToneSlot& slot) { return slot.candidates.empty(); }))
      continue;
    const std::array<int, 4> original = {slots[0].original, slots[1].original, slots[2].original,
                                         slots[3].original};
    const HandoffWindow window(asm_ctx, replaced, slots, kFourSlots, event_ticks, handoff.seam);
    const HandoffFaultCounts original_faults = window.evaluate(original);
    if (!hasTargetFault(original_faults))
      continue;

    bool found = false;
    int best_displacement = std::numeric_limits<int>::max();
    std::array<int, 4> best = original;
    std::array<int, 4> candidate = original;
    for (int penultimate_pitch : slots[0].candidates) {
      candidate[0] = penultimate_pitch;
      const int first_displacement = std::abs(penultimate_pitch - original[0]);
      if (first_displacement >= best_displacement)
        continue;
      for (int tail_pitch : slots[1].candidates) {
        candidate[1] = tail_pitch;
        const int second_displacement = first_displacement + std::abs(tail_pitch - original[1]);
        if (second_displacement >= best_displacement)
          continue;
        for (int inner_pitch : slots[2].candidates) {
          candidate[2] = inner_pitch;
          const int third_displacement = second_displacement + std::abs(inner_pitch - original[2]);
          if (third_displacement >= best_displacement)
            continue;
          for (int bass_pitch : slots[3].candidates) {
            candidate[3] = bass_pitch;
            const int displacement = third_displacement + std::abs(bass_pitch - original[3]);
            if (displacement == 0 || displacement >= best_displacement ||
                !window.melodyIsAdmissible(candidate) ||
                !window.preservesOrderAndConsonance(candidate))
              continue;
            const HandoffFaultCounts faults = window.evaluate(candidate);
            if (!window.accepts(faults, original_faults))
              continue;
            found = true;
            best_displacement = displacement;
            best = candidate;
          }
        }
      }
    }
    if (!found)
      continue;
    for (std::size_t idx = 0; idx < slots.size(); ++idx) {
      slots[idx].note->pitch = static_cast<std::uint8_t>(best[idx]);
      replaced.push_back(
          {slots[idx].note->start_tick, slots[idx].note->duration, slots[idx].voice, best[idx]});
    }
  }
  return replaced;
}

/// @brief Jointly voice the free tones around a figuration-to-entry handoff.
///
/// The free figuration tail and bass head are tried together first, since
/// moving either alone can exchange a battuta for a standing fourth (or vice
/// versa); the penultimate tail tone and the other upper voice's head join when
/// that is not enough. The theme entry itself is never changed, nor a tone
/// starting before `section_start`.
std::vector<PlacedTone> relieveFigurationHandoffs(FugueAssembly& asm_ctx, Tick section_start,
                                                  std::vector<PlacedTone> replaced) {
  replaced = relieveFigurationHandoffsTwoSlot(asm_ctx, section_start, replaced);
  return relieveFigurationHandoffsFourSlot(asm_ctx, section_start, replaced);
}

/// @brief Whether a relief tone leaves a fourth over the bass on a beat it spans.
///
/// Every beat the tone sounds on is read with the tone in place, by
/// standsOnBassFourth: the tone a fourth over the bass, or another voice a
/// fourth over the tone as the bass.
template <typename Sounding>
bool leavesBassFourth(const Sounding& sounding, VoiceId voice, int cand, Tick onset, Tick release) {
  const auto pitch_at = [&](VoiceId line, Tick tick) {
    return line == voice && tick >= onset && tick < release ? cand : sounding(line, tick);
  };
  const Tick first_beat = (onset + kTicksPerBeat - 1) / kTicksPerBeat * kTicksPerBeat;
  for (Tick beat = first_beat; beat < release; beat += kTicksPerBeat) {
    const bool as_bass = lowestSounding(pitch_at, kFugueVoices, beat) == cand;
    for (VoiceId line = 0; line < kFugueVoices; ++line) {
      if ((line == voice || as_bass) && standsOnBassFourth(pitch_at, line, kFugueVoices, beat))
        return true;
    }
  }
  return false;
}

/// @brief Whether `cand` at a bar head strikes a sound outside every seventh chord where
///        `original` does not.
template <typename Sounding>
bool newlyOutsideChord(const Sounding& sounding, VoiceId voice, int own_prev, int original,
                       int cand, Tick onset) {
  if (onset == 0 || onset % kTicksPerBar != 0)
    return false;
  std::array<ConcurrentMotion, kFugueVoices> motions;
  for (VoiceId other = 0; other < kFugueVoices; ++other) {
    if (other != voice)
      motions[other] = {other, sounding(other, onset - 1), sounding(other, onset)};
  }
  const ConcurrentMotion* first = motions.data();
  const ConcurrentMotion* last = first + motions.size();
  return strikesOutsideChord(cand, own_prev, first, last) &&
         !strikesOutsideChord(original, own_prev, first, last);
}

/// @brief Re-aim the tone an accompaniment span or an episode line hands over with.
///
/// A span boundary is the one place in this form where two voices can both
/// begin verbatim material on the same tick: an entry arrives in one voice
/// while another voice's accompaniment ends, and each was written without the
/// other's next tone. Neither head may move -- both are theme statements at
/// designed levels -- but the accompaniment tone handing over to one of them is
/// free, and it is what decides the interval class the pair leaves behind. Read
/// here rather than while the span is built, because the boundary's other side
/// does not exist until every voice is placed.
///
/// Every perfect-motion class is repaired, on the shared rank (true parallel,
/// contrary arrival at the same class, hidden perfect, battuta) and only onto a
/// strictly lower one, so a re-aim never pays for one class with its equal. The
/// lesser classes matter most where a span hands over to designed tones: the
/// coda's cadence doubles the dominant in the inner voice and the bass, and a
/// tail falling into that octave from above arrives on it as a battuta or a
/// hidden octave that no later pass reads. The replacement keeps the span's
/// band and its scale, and holds to the leaps the displaced tone already
/// spanned; it may take a dissonance only where the tone it replaces was
/// consonant and no consonant tone improves on the fault, which is the same
/// order of preference the accompaniment's own anchor guard uses one layer down.
/// Nor may it leave a fourth over the bass the displaced tone did not, nor strike a sound
/// outside every seventh chord at a bar head where that tone did not.
///
/// A line that stops on such a fourth and rests a beat or more is re-aimed too, whatever
/// follows: to the nearest consonant tone that worsens no motion, or, where none exists,
/// to a tone that completes a diminished sixth chord.
///
/// A line that rests two bars or less hands over to its next onset, which is still
/// heard against the tone it left on. An episode line's last tone is read the same
/// way. No later pass weighs those two, so their replacement may not approach on a
/// worse perfect motion, nor spell an augmented step the displaced tone did not, nor
/// leave unresolved a dissonance over the bass that the displaced tone resolved; an
/// episode's, a long tone, takes no dissonance at all.
///
/// @param asm_ctx Assembly whose figuration and episode tails are re-aimed in place.
/// @param section_start Tones starting before this tick are left as their builder wrote them.
/// @param replaced Tones already moved after their span was built (the local-key
///        respelling), seeded into the read-back list below for the same reason
///        the pass keeps its own: the registry cannot be amended in place.
/// @return Every tone moved so far, this pass's included.
std::vector<PlacedTone> relieveFigurationSeams(FugueAssembly& asm_ctx, Tick section_start,
                                               std::vector<PlacedTone> replaced) {
  // A figuration tone authored on a bar downbeat is the bar's harmonic anchor
  // and may only be exchanged for another tone of the same chord; anywhere else
  // in the bar the line is free to any scale tone. The chord tone set is the
  // shared one, so a seam over a dominant seventh may still be relieved onto the
  // seventh the anchor selector was allowed to place there.
  auto anchors_bar_harmony = [&](Tick tick, int pitch) {
    const ChordEvent* active = rule_helpers::chordAt(asm_ctx.out->harmony, tick);
    if (active == nullptr) {
      return false;
    }
    std::size_t tone_count = 0;
    const auto tones = chordPitchClasses(*active, &tone_count);
    const auto pitch_class = static_cast<std::uint8_t>(((pitch % 12) + 12) % 12);
    for (std::size_t tone = 0; tone < tone_count; ++tone) {
      if (tones[tone] == pitch_class)
        return true;
    }
    return false;
  };
  // Latest move wins: a tone respelled for its key area and then re-aimed here
  // must read back as the tone it ended on.
  auto sounding = [&](VoiceId voice, Tick tick) {
    for (auto rep = replaced.rbegin(); rep != replaced.rend(); ++rep) {
      if (rep->voice == voice && tick >= rep->start && tick < rep->start + rep->duration)
        return rep->pitch;
    }
    return asm_ctx.theme_tones.soundingPitchInVoice(voice, tick);
  };

  // The voice's first sounding tick from `seam` on; `seam` itself unless it rests there.
  const auto arrival_after = [&](VoiceId voice, Tick seam) {
    constexpr Tick kAttackGrain = static_cast<Tick>(kTicksPerBeat) / 8;
    const Tick limit = seam + 2 * static_cast<Tick>(kTicksPerBar);
    Tick arrival = seam;
    while (arrival < limit && sounding(voice, arrival) < 0)
      arrival += kAttackGrain;
    return arrival;
  };

  // Re-aims one tail tone; returns its pitch, the original one when it stays.
  const auto relieve_tail = [&](const MaterialNote& tail, VoiceId voice, int own_prev,
                                bool is_episode) {
    const Tick seam = tail.start_tick + tail.duration;
    const int original = static_cast<int>(tail.pitch);
    const Tick arrival = arrival_after(voice, seam);
    const int own_next = sounding(voice, arrival);
    // Before a rest of a beat or more nothing resolves a fourth the line stops on.
    const auto pitch_with = [&](int cand) {
      return [&, cand](VoiceId line, Tick tick) {
        return line == voice && tick >= tail.start_tick && tick < seam ? cand
                                                                       : sounding(line, tick);
      };
    };
    bool ends_on_fourth = false;
    for (Tick beat = (tail.start_tick + kTicksPerBeat - 1) / kTicksPerBeat * kTicksPerBeat;
         beat < seam && arrival >= seam + kTicksPerBeat; beat += kTicksPerBeat) {
      ends_on_fourth =
          ends_on_fourth || standsOnBassFourth(pitch_with(original), voice, kFugueVoices, beat);
    }
    if (own_next < 0 && !ends_on_fourth) {
      return original;  // the voice rests on: nothing hands over.
    }
    const bool read_only_here = is_episode || arrival > seam;

    // How badly the handover reads, ranked rather than pooled, so a parallel
    // seam may still be relieved onto a lesser class while a lesser seam is
    // relieved only onto a tone better than itself.
    auto seam_fault = [&](int cand) {
      int worst = kMotionRankClean;
      for (VoiceId other = 0; other < kFugueVoices; ++other) {
        if (other != voice && own_next >= 0)
          worst = std::max(worst, perfectMotionRank(cand, own_next, sounding(other, arrival - 1),
                                                    sounding(other, arrival)));
      }
      return worst;
    };
    const int original_fault = seam_fault(original);
    if (original_fault == kMotionRankClean && !ends_on_fourth) {
      return original;
    }
    const auto approach_fault = [&](int cand) {
      int worst = kMotionRankClean;
      for (VoiceId other = 0; other < kFugueVoices; ++other) {
        if (other != voice)
          worst = std::max(worst,
                           perfectMotionRank(own_prev, cand, sounding(other, tail.start_tick - 1),
                                             sounding(other, tail.start_tick)));
      }
      return worst;
    };
    const auto augmented_steps = [&](int cand) {
      const HarmonicPlan& plan = asm_ctx.out->harmony;
      return (own_prev >= 0 && isAugmentedStep(own_prev, cand, plan, tail.start_tick) ? 1 : 0) +
             (own_next >= 0 && isAugmentedStep(cand, own_next, plan, arrival) ? 1 : 0);
    };
    const int original_approach = approach_fault(original);
    const int original_augmented = augmented_steps(original);
    // The beat before the tail, read with the tail in place: a dissonance the voice holds over the
    // bass from there is resolved by a step down, and a fourth over the bass by any voice.
    const Tick beat_before =
        tail.start_tick == 0 ? 0 : (tail.start_tick - 1) / kTicksPerBeat * kTicksPerBeat;
    const auto resolves_over_bass = [&](int cand) {
      const int bass = lowestSounding(pitch_with(cand), kFugueVoices, beat_before);
      if (own_prev <= bass ||
          lowestSounding(pitch_with(cand), kFugueVoices, tail.start_tick) != bass)
        return false;
      constexpr Tick kHoldGrain = kTicksPerBeat / 8;
      for (Tick tick = beat_before; tick < tail.start_tick; tick += kHoldGrain) {
        if (sounding(voice, tick) != own_prev)
          return false;
      }
      return !rule_helpers::isConsonantAboveBass(static_cast<std::uint8_t>(own_prev),
                                                 static_cast<std::uint8_t>(bass)) &&
             (own_prev - cand == 1 || own_prev - cand == 2);
    };
    const auto leaves_fourth_before = [&](int cand) {
      return leavesBassFourth(pitch_with(cand), voice, sounding(voice, beat_before), beat_before,
                              beat_before + 1);
    };
    const bool original_resolves = resolves_over_bass(original);
    const bool original_left_fourth = leaves_fourth_before(original);
    const auto enters_no_worse = [&](int cand) {
      return approach_fault(cand) <= original_approach &&
             augmented_steps(cand) <= original_augmented &&
             (!original_resolves || resolves_over_bass(cand)) &&
             (original_left_fourth || !leaves_fourth_before(cand));
    };

    bool original_consonant = true;
    for (VoiceId other = 0; other < kFugueVoices; ++other) {
      if (other == voice)
        continue;
      const int at_tail = sounding(other, tail.start_tick);
      if (at_tail >= 0 && !isConsonantPair(original, at_tail))
        original_consonant = false;
    }
    const int entry_ceiling = own_prev < 0 ? 0 : std::max(7, std::abs(original - own_prev));
    const int exit_ceiling = own_next < 0 ? 0 : std::max(12, std::abs(own_next - original));

    const bool anchors_harmony = tail.start_tick % kTicksPerBar == 0;
    // The replacement stays in the scale the bar belongs to, which is the home
    // one everywhere except inside a stated key area: a seam relieved onto a
    // home-scale tone there would undo the area's spelling one note at a time.
    const KeyContext seam_key = localKeyAt(asm_ctx.out->harmony, tail.start_tick);
    const bool original_bass_fourth =
        leavesBassFourth(sounding, voice, original, tail.start_tick, seam);
    const auto fits_line = [&](int cand) {
      return cand >= kBandLo[voice] && cand <= kBandHi[voice] && inKey(cand, seam_key) &&
             (!anchors_harmony || anchors_bar_harmony(tail.start_tick, cand)) &&
             (own_prev < 0 || std::abs(cand - own_prev) <= entry_ceiling) &&
             (own_next < 0 || std::abs(own_next - cand) <= exit_ceiling);
    };
    // Asked last, so that it counts only tones the pass would have taken.
    const auto refused_at_head = [&](int cand) {
      const bool refused =
          newlyOutsideChord(sounding, voice, own_prev, original, cand, tail.start_tick);
      waveVetoStats().seam_relief_refused += refused ? 1 : 0;
      return refused;
    };
    auto admissible = [&](int cand, bool allow_dissonance, int worst_fault) {
      if (!fits_line(cand))
        return false;
      for (VoiceId other = 0; other < kFugueVoices; ++other) {
        if (other == voice)
          continue;
        const int at_tail = sounding(other, tail.start_tick);
        if (at_tail >= 0 && original_consonant && !allow_dissonance &&
            !isConsonantPair(cand, at_tail))
          return false;
        if (formsStrictPerfectParallel(own_prev, cand, sounding(other, tail.start_tick - 1),
                                       at_tail))
          return false;
        // An episode line ends on a long tone the other voices move under.
        for (Tick beat = tail.start_tick + kTicksPerBeat; read_only_here && beat < seam;
             beat += kTicksPerBeat) {
          const int at_beat = sounding(other, beat);
          if (at_beat >= 0 && isConsonantPair(original, at_beat) && !isConsonantPair(cand, at_beat))
            return false;
        }
      }
      if (seam_fault(cand) > worst_fault)
        return false;
      if (read_only_here && !enters_no_worse(cand))
        return false;
      return (original_bass_fourth ||
              !leavesBassFourth(sounding, voice, cand, tail.start_tick, seam)) &&
             !refused_at_head(cand);
    };

    // Dissonant pairs the tail makes at an accent, the declared chord's own seventh apart.
    const auto accent_dissonances = [&](int cand, Tick beat) {
      const ChordEvent* chord = rule_helpers::chordAt(asm_ctx.out->harmony, beat);
      const bool seventh = chord != nullptr && hasSeventh(chord->quality);
      const int bass = lowestSounding(pitch_with(cand), kFugueVoices, beat);
      int count = 0;
      for (VoiceId other = 0; other < kFugueVoices; ++other) {
        const int pitch = other == voice ? -1 : sounding(other, beat);
        if (pitch >= 0 &&
            !rule_helpers::isBassSensitiveConsonance(static_cast<std::uint8_t>(cand),
                                                     static_cast<std::uint8_t>(pitch),
                                                     static_cast<std::uint8_t>(bass)) &&
            !(seventh && anchors_bar_harmony(beat, cand) && anchors_bar_harmony(beat, pitch)))
          ++count;
      }
      return count;
    };
    const auto dissonates_no_more = [&](int cand) {
      for (Tick beat = tail.start_tick; beat < seam;
           beat = (beat / kTicksPerBeat + 1) * kTicksPerBeat) {
        if (rule_helpers::isStructuralAccent(asm_ctx.out->harmony, beat) &&
            accent_dissonances(cand, beat) > accent_dissonances(original, beat))
          return false;
      }
      return true;
    };
    // The tail agrees with each voice at its onset and wherever the original did on a later beat;
    // a tritone agrees only inside a diminished sixth chord.
    const auto agrees = [&](int cand, bool allow_sixth) {
      for (Tick beat = tail.start_tick; beat < seam;
           beat = (beat / kTicksPerBeat + 1) * kTicksPerBeat) {
        for (VoiceId other = 0; other < kFugueVoices; ++other) {
          const int pitch = other == voice ? -1 : sounding(other, beat);
          if (pitch < 0 || isConsonantPair(cand, pitch) ||
              (beat > tail.start_tick && !isConsonantPair(original, pitch)))
            continue;
          if (!allow_sixth ||
              !standsInDiminishedSixthChord(pitch_with(cand), voice, kFugueVoices, beat))
            return false;
        }
      }
      return true;
    };
    // The tail puts no fourth over the bass on a beat that had none, and on no note, however short,
    // a tritone the chord does not hold where there was none.
    const auto adds_no_fault = [&](int cand) {
      const auto over_bass_fourth = [&](int pitch, Tick beat) {
        const auto pitch_at = pitch_with(pitch);
        const int bass = lowestSounding(pitch_at, kFugueVoices, beat);
        for (VoiceId line = 0; line < kFugueVoices; ++line) {
          const int upper = pitch_at(line, beat);
          if (upper >= 0 && (upper - bass) % 12 == interval::kPerfect4th)
            return true;
        }
        return false;
      };
      for (Tick beat = tail.start_tick; beat < seam;
           beat = (beat / kTicksPerBeat + 1) * kTicksPerBeat) {
        if (over_bass_fourth(cand, beat) && !over_bass_fourth(original, beat))
          return false;
      }
      constexpr Tick kGrain = kTicksPerBeat / 8;
      for (Tick tick = tail.start_tick; tick < seam; tick += kGrain) {
        for (VoiceId other = 0; other < kFugueVoices; ++other) {
          const int pitch = other == voice ? -1 : sounding(other, tick);
          if (pitch >= 0 && std::abs(cand - pitch) % 12 == interval::kTritone &&
              std::abs(original - pitch) % 12 != interval::kTritone &&
              !standsInDiminishedSixthChord(pitch_with(cand), voice, kFugueVoices, tick))
            return false;
        }
      }
      return true;
    };
    // Moves a line's end off the fourth at no worse motion than `worst_fault` out of it: to the
    // nearest consonant tone, and only where there is none to the diminished sixth chord.
    const auto off_the_fourth = [&](int worst_fault) {
      const int widest = std::max(kBandHi[voice] - original, original - kBandLo[voice]);
      for (const bool allow_sixth : {false, true}) {
        for (int dist = 1; dist <= widest; ++dist) {
          for (const int cand : {original - dist, original + dist}) {
            if (fits_line(cand) && agrees(cand, allow_sixth) && seam_fault(cand) <= worst_fault &&
                enters_no_worse(cand) && dissonates_no_more(cand) && adds_no_fault(cand) &&
                !leavesBassFourth(sounding, voice, cand, tail.start_tick, seam) &&
                !refused_at_head(cand))
              return cand;
          }
        }
      }
      return original;
    };
    if (ends_on_fourth) {
      for (int worst_fault = kMotionRankClean; worst_fault <= original_fault; ++worst_fault) {
        const int cand = off_the_fourth(worst_fault);
        if (cand != original) {
          replaced.push_back({tail.start_tick, tail.duration, voice, cand});
          return cand;
        }
      }
    }

    const int reach = std::max(entry_ceiling, exit_ceiling);
    // The tones no later pass reads take the cleanest handover first, then the nearest.
    const int first_fault = read_only_here ? kMotionRankClean : original_fault - 1;
    for (const bool allow_dissonance : {false, true}) {
      if (allow_dissonance && (is_episode || !original_consonant))
        break;
      for (int worst_fault = first_fault; worst_fault < original_fault; ++worst_fault) {
        for (int dist = 1; dist <= reach; ++dist) {
          for (const int sgn : {-1, 1}) {
            const int cand = original + sgn * dist;
            if (admissible(cand, allow_dissonance, worst_fault)) {
              replaced.push_back({tail.start_tick, tail.duration, voice, cand});
              return cand;
            }
          }
        }
      }
    }
    return original;
  };

  const auto tone_before = [&](VoiceId voice, Tick tick) {
    return sounding(voice, tick > 0 ? tick - 1 : Tick{0});
  };
  Material& material = asm_ctx.out->material;
  for (FigurationSection& section : material.figuration_sections) {
    if (section.notes.empty() || section.notes.back().start_tick < section_start) {
      continue;
    }
    MaterialNote& tail = section.notes.back();
    const int own_prev = section.notes.size() > 1
                             ? static_cast<int>(section.notes[section.notes.size() - 2].pitch)
                             : tone_before(section.voice, tail.start_tick);
    tail.pitch = static_cast<std::uint8_t>(
        relieve_tail(tail, section.voice, own_prev, /*is_episode=*/false));
  }
  for (SequenceTemplate& tmpl : material.sequence_templates) {
    const Tick stride_end = tmpl.target_start_tick + tmpl.step_length_ticks;
    const bool runs_on =
        std::any_of(material.sequence_templates.begin(), material.sequence_templates.end(),
                    [&](const SequenceTemplate& next) {
                      return next.voice == tmpl.voice && next.target_start_tick == stride_end;
                    });
    if (tmpl.seed_pitches.empty() || runs_on) {
      continue;
    }
    MaterialNote tail;
    tail.duration = tmpl.seed_durations.back();
    tail.start_tick = stride_end - tail.duration;
    tail.pitch = tmpl.seed_pitches.back();
    if (tail.start_tick < section_start) {
      continue;
    }
    tmpl.seed_pitches.back() = static_cast<std::uint8_t>(relieve_tail(
        tail, tmpl.voice, tone_before(tmpl.voice, tail.start_tick), /*is_episode=*/true));
  }
  return replaced;
}

/// @brief Re-aim any figuration tone that moves into or out of a true parallel,
///        or into or out of the contrary arrival at the same perfect class.
///
/// The accompaniment's anchor guard reads the other voices one sixteenth before
/// its onset, so a line attacking between sixteenths -- a diminished entry --
/// can step into a parallel with it unseen, and a line laid before another
/// figuration never reads it at all. This reads every motion at the onset
/// itself, the grain the validator reads, and moves only a tone that sounds one
/// of the two: to the nearest tone of its band and local scale (a chord tone on
/// a bar downbeat) that is consonant wherever the original was and strictly
/// better on both sides. The parallel ranks above the contrary arrival, as the
/// seam relief ranks them, so a parallel may still be relieved onto a contrary
/// arrival while a contrary arrival is relieved only onto a tone free of both.
/// Nor may it leave a fourth over the bass the original did not, nor strike a sound
/// outside every seventh chord at a bar head where the original did not. Anything
/// else is left as placed.
///
/// @param asm_ctx Assembly whose figuration is re-aimed in place.
/// @param section_start Tones starting before this tick are left as their builder wrote them.
/// @param replaced Tones already moved after their span was built.
/// @return `replaced` extended by every tone this pass moved.
std::vector<PlacedTone> relieveFigurationParallels(FugueAssembly& asm_ctx, Tick section_start,
                                                   std::vector<PlacedTone> replaced) {
  const HarmonicPlan& plan = asm_ctx.out->harmony;
  auto sounding = [&](VoiceId voice, Tick tick) {
    for (auto rep = replaced.rbegin(); rep != replaced.rend(); ++rep) {
      if (rep->voice == voice && tick >= rep->start && tick < rep->start + rep->duration)
        return rep->pitch;
    }
    return asm_ctx.theme_tones.soundingPitchInVoice(voice, tick);
  };
  for (FigurationSection& section : asm_ctx.out->material.figuration_sections) {
    const VoiceId voice = section.voice;
    for (MaterialNote& note : section.notes) {
      const Tick onset = note.start_tick;
      const Tick release = note.start_tick + note.duration;
      if (onset == 0 || onset < section_start) {
        continue;
      }
      const int own_prev = sounding(voice, onset - 1);
      const int own_next = sounding(voice, release);
      // Only the two contrary-or-parallel ranks are relieved here; the lesser
      // classes rank the replacement but do not call for one.
      const auto motion_fault = [&](int cand) {
        int worst = kMotionRankClean;
        for (VoiceId other = 0; other < kFugueVoices; ++other) {
          if (other == voice)
            continue;
          worst = std::max(worst, perfectMotionRank(own_prev, cand, sounding(other, onset - 1),
                                                    sounding(other, onset)));
          if (own_next >= 0)
            worst = std::max(worst, perfectMotionRank(cand, own_next, sounding(other, release - 1),
                                                      sounding(other, release)));
        }
        return worst;
      };
      const int original = static_cast<int>(note.pitch);
      const int original_fault = motion_fault(original);
      if (original_fault < kMotionRankAntiParallel) {
        continue;
      }
      const auto consonant_with_others = [&](int cand) {
        for (VoiceId other = 0; other < kFugueVoices; ++other) {
          const int at_onset = other == voice ? -1 : sounding(other, onset);
          if (at_onset >= 0 && !isConsonantPair(cand, at_onset))
            return false;
        }
        return true;
      };
      const bool original_consonant = consonant_with_others(original);
      const bool original_bass_fourth = leavesBassFourth(sounding, voice, original, onset, release);
      const KeyContext key = localKeyAt(plan, onset);
      const ChordEvent* chord =
          onset % kTicksPerBar == 0 ? rule_helpers::chordAt(plan, onset) : nullptr;
      const auto chord_tone = [&](int cand) {
        std::size_t tone_count = 0;
        const auto tones = chordPitchClasses(*chord, &tone_count);
        for (std::size_t tone = 0; tone < tone_count; ++tone) {
          if (tones[tone] == ((cand % 12) + 12) % 12)
            return true;
        }
        return false;
      };
      // Asked last, so that it counts only tones the pass would have taken.
      const auto refused_at_head = [&](int cand) {
        const bool refused = newlyOutsideChord(sounding, voice, own_prev, original, cand, onset);
        waveVetoStats().parallel_relief_refused += refused ? 1 : 0;
        return refused;
      };
      for (int dist = 1; dist <= 7; ++dist) {
        bool placed = false;
        for (const int sgn : {-1, 1}) {
          const int cand = original + sgn * dist;
          if (cand < kBandLo[voice] || cand > kBandHi[voice] || !inKey(cand, key) ||
              (chord != nullptr && !chord_tone(cand)) ||
              (original_consonant && !consonant_with_others(cand)) ||
              motion_fault(cand) >= original_fault ||
              (!original_bass_fourth && leavesBassFourth(sounding, voice, cand, onset, release)) ||
              refused_at_head(cand)) {
            continue;
          }
          note.pitch = static_cast<std::uint8_t>(cand);
          replaced.push_back({onset, note.duration, voice, cand});
          placed = true;
          break;
        }
        if (placed)
          break;
      }
    }
  }
  return replaced;
}

/// @brief Choose again each bar head set off the chord that a later relief left dissonant.
///
/// The head was consonant with the upper voices as they were then placed. Where one of them has
/// since moved to a second, seventh or tritone with it, or to a fourth over it as the bass, the
/// nearest tone of the chord or the scale with none of these at its onset and no worse motion is
/// taken. A head that comes to repeat the tone after it is joined to it.
///
/// @param asm_ctx Assembly whose figuration is re-aimed in place.
/// @param section_start Tones starting before this tick are left as their builder wrote them.
/// @param replaced Tones already moved after their span was built.
/// @param stranded Receives the bar of each such head that has no such tone.
/// @return `replaced` extended by every tone this pass moved.
std::vector<PlacedTone> resettleOffChordHeads(FugueAssembly& asm_ctx, Tick section_start,
                                              std::vector<PlacedTone> replaced,
                                              std::vector<OnChordBar>* stranded) {
  const HarmonicPlan& plan = asm_ctx.out->harmony;
  const auto sounding = [&](VoiceId voice, Tick tick) {
    for (auto rep = replaced.rbegin(); rep != replaced.rend(); ++rep) {
      if (rep->voice == voice && tick >= rep->start && tick < rep->start + rep->duration)
        return rep->pitch;
    }
    return asm_ctx.theme_tones.soundingPitchInVoice(voice, tick);
  };
  for (FigurationSection& section : asm_ctx.out->material.figuration_sections) {
    const VoiceId voice = section.voice;
    for (std::size_t idx = 0; idx < section.notes.size(); ++idx) {
      MaterialNote& note = section.notes[idx];
      const Tick onset = note.start_tick;
      const Tick release = onset + note.duration;
      const auto head = std::find(section.off_chord_anchor_ticks.begin(),
                                  section.off_chord_anchor_ticks.end(), onset);
      if (onset == 0 || onset < section_start || head == section.off_chord_anchor_ticks.end())
        continue;
      const int own_prev = sounding(voice, onset - 1);
      const int own_next = sounding(voice, release);
      std::array<ConcurrentMotion, kFugueVoices> into;
      std::array<ConcurrentMotion, kFugueVoices> out_of;
      for (VoiceId other = 0; other < kFugueVoices; ++other) {
        if (other == voice)
          continue;
        into[other] = {other, sounding(other, onset - 1), sounding(other, onset)};
        out_of[other] = {other, sounding(other, release - 1), sounding(other, release)};
      }
      const auto lowest_with = [&](int pitch) {
        int lowest = pitch;
        for (const ConcurrentMotion& motion : into)
          lowest = motion.curr >= 0 ? std::min(lowest, motion.curr) : lowest;
        return lowest;
      };
      // Every dissonance is one class: a second, seventh, tritone, or a fourth over the bass.
      const auto dissonates = [&](int pitch) {
        const bool is_bass = lowest_with(pitch) == pitch;
        return std::any_of(into.begin(), into.end(), [&](const ConcurrentMotion& motion) {
          return motion.curr >= 0 &&
                 (!isConsonantPair(pitch, motion.curr) ||
                  (is_bass && (motion.curr - pitch) % 12 == interval::kPerfect4th));
        });
      };
      const int original = static_cast<int>(note.pitch);
      if (!dissonates(original))
        continue;
      const auto motion_fault = [&](int pitch) {
        int worst = kMotionRankClean;
        for (const ConcurrentMotion& motion : into)
          worst = std::max(worst, perfectMotionRank(own_prev, pitch, motion.prev, motion.curr));
        for (const ConcurrentMotion& motion : out_of)
          worst = std::max(worst, perfectMotionRank(pitch, own_next, motion.prev, motion.curr));
        return worst;
      };
      const auto joins = [](int from, int to) {
        const int size = std::abs(to - from);
        return from < 0 || to < 0 || (size % 12 != interval::kTritone && size <= interval::kOctave);
      };
      // Which of the other voices lie below `pitch`; a head keeps its place among them.
      const auto place = [&](int pitch) {
        std::array<bool, kFugueVoices> below{};
        for (VoiceId other = 0; other < kFugueVoices; ++other)
          below[other] = into[other].curr >= 0 && into[other].curr < pitch;
        return below;
      };
      const KeyContext key = localKeyAt(plan, onset);
      const detail::PcMask chord = rule_helpers::chordPcsAt(plan, onset);
      const auto of_the_chord = [&](int pitch) { return (chord & detail::pcBit(pitch)) != 0; };
      const auto clean = [&](int cand) {
        return cand >= kBandLo[voice] && cand <= kBandHi[voice] &&
               (of_the_chord(cand) || inKey(cand, key)) && place(cand) == place(original) &&
               !dissonates(cand) && joins(own_prev, cand) && joins(cand, own_next) &&
               motion_fault(cand) <= motion_fault(original);
      };
      int chosen = original;
      for (int dist = 1; dist <= kBandHi[voice] - kBandLo[voice] && chosen == original; ++dist) {
        for (const int cand : {original + dist, original - dist})
          chosen = clean(cand) ? cand : chosen;
      }
      if (chosen == original) {
        const auto bar = std::find_if(asm_ctx.on_chord_bars.begin(), asm_ctx.on_chord_bars.end(),
                                      [&](const OnChordBar& on_chord) {
                                        return on_chord.section.voice == voice &&
                                               on_chord.section.start_tick == onset;
                                      });
        if (bar != asm_ctx.on_chord_bars.end())
          stranded->push_back(*bar);
        continue;
      }
      note.pitch = static_cast<std::uint8_t>(chosen);
      replaced.push_back({onset, note.duration, voice, chosen});
      if (of_the_chord(chosen))
        section.off_chord_anchor_ticks.erase(head);
      if (own_next == chosen && idx + 1 < section.notes.size() &&
          section.notes[idx + 1].start_tick == release) {
        note.duration += section.notes[idx + 1].duration;
        section.notes.erase(section.notes.begin() + static_cast<std::ptrdiff_t>(idx) + 1);
      }
    }
  }
  return replaced;
}

/// @brief Put `bar`, built with its head on the chord, in place of its voice's figuration there.
/// @param replaced Extended by the bar's tones, which the placement registry does not hold.
void returnBarToChord(const FigurationSection& bar, HarnessFixture* out,
                      std::vector<PlacedTone>* replaced) {
  for (const MaterialNote& note : bar.notes)
    replaced->push_back({note.start_tick, note.duration, bar.voice, static_cast<int>(note.pitch)});
  for (FigurationSection& section : out->material.figuration_sections) {
    if (section.voice != bar.voice || section.start_tick > bar.start_tick ||
        section.end_tick < bar.end_tick)
      continue;
    std::vector<MaterialNote> notes;
    bool placed = false;
    const auto place = [&] {
      if (!placed)
        notes.insert(notes.end(), bar.notes.begin(), bar.notes.end());
      placed = true;
    };
    for (const MaterialNote& note : section.notes) {
      const Tick end = note.start_tick + note.duration;
      if (note.start_tick < bar.start_tick) {
        // A tone joined to the head this bar no longer has ends where the bar begins.
        notes.push_back(note);
        notes.back().duration = std::min(note.duration, bar.start_tick - note.start_tick);
        continue;
      }
      place();
      if (end <= bar.end_tick)
        continue;
      // A tone the bar was joined to across its end keeps what sounds after it.
      notes.push_back(note);
      notes.back().start_tick = std::max(note.start_tick, bar.end_tick);
      notes.back().duration = end - notes.back().start_tick;
    }
    place();
    coalesceConsecutiveSamePitch(notes);
    section.notes = std::move(notes);
    std::vector<Tick>& heads = section.off_chord_anchor_ticks;
    heads.erase(std::remove(heads.begin(), heads.end(), bar.start_tick), heads.end());
    section.relaxed_anchor_ticks.insert(section.relaxed_anchor_ticks.end(),
                                        bar.relaxed_anchor_ticks.begin(),
                                        bar.relaxed_anchor_ticks.end());
  }
}

/// @brief Take the seventh back out of any chord the voices do not support.
///
/// The spelling is derived from the progression, but most of what sounds at a
/// bar head is verbatim thematic material laid out without reference to it. Two
/// voices already on the pitch class the spelling would name as the seventh are
/// not a seventh chord being voiced -- they are a doubling, and naming it turns
/// a plain octave or unison into a voice-leading fault that neither line can be
/// moved off, because neither line is the composer's to move. The triad is then
/// the truthful reading of what sounds, and no note changes.
///
/// A figuration voice sounding the seventh is left alone: that tone WAS chosen
/// against the spelling, and retracting it underneath would strand the bar head
/// off its own chord.
///
/// @param asm_ctx Assembly whose harmony is re-read in place.
/// @param section_start Chords starting before this tick are left as their builder wrote them.
void retractUnsupportedSevenths(FugueAssembly& asm_ctx, Tick section_start) {
  const std::vector<FigurationSection>& sections = asm_ctx.out->material.figuration_sections;
  for (ChordEvent& chord : asm_ctx.out->harmony.chords) {
    if (chord.start_tick < section_start || !hasSeventh(chord.quality)) {
      continue;
    }
    const int seventh_pc = (chord.root_pc + seventhOffset(chord.quality)) % 12;
    auto sounds_seventh = [&](int pitch) {
      return pitch >= 0 && ((pitch % 12) + 12) % 12 == seventh_pc;
    };
    int voices_on_seventh = 0;
    for (VoiceId voice = 0; voice < kFugueVoices; ++voice) {
      if (sounds_seventh(asm_ctx.theme_tones.soundingPitchInVoice(voice, chord.start_tick))) {
        ++voices_on_seventh;
      }
    }
    if (voices_on_seventh < 2) {
      continue;
    }
    bool figuration_holds_it = false;
    for (const FigurationSection& section : sections) {
      for (const MaterialNote& note : section.notes) {
        if (note.start_tick <= chord.start_tick &&
            chord.start_tick < note.start_tick + note.duration &&
            sounds_seventh(static_cast<int>(note.pitch))) {
          figuration_holds_it = true;
        }
      }
    }
    if (figuration_holds_it) {
      continue;
    }
    chord.quality =
        chord.quality == ChordQuality::Minor7 ? ChordQuality::Minor : ChordQuality::Major;
  }
}

/// @brief One note of a voice inside a suspension-chain window.
struct ChainNote {
  Tick start = 0;
  Tick duration = 0;
  int pitch = -1;
  bool authored = false;  // copied from the episode's own material and written back to it.
};

/// @brief The three voices around one chain stride, each sorted by onset.
using ChainLines = std::array<std::vector<ChainNote>, 3>;

/// @brief Index of the note of `line` sounding at `tick`, or -1 when the voice is silent.
int chainNoteAt(const std::vector<ChainNote>& line, Tick tick) {
  auto iter = std::upper_bound(line.begin(), line.end(), tick,
                               [](Tick at, const ChainNote& note) { return at < note.start; });
  if (iter == line.begin()) {
    return -1;
  }
  --iter;
  return tick < iter->start + iter->duration ? static_cast<int>(iter - line.begin()) : -1;
}

/// @brief Pitch `line` sounds at `tick`, or -1.
int chainPitchAt(const std::vector<ChainNote>& line, Tick tick) {
  const int idx = chainNoteAt(line, tick);
  return idx < 0 ? -1 : line[static_cast<std::size_t>(idx)].pitch;
}

/// @brief `lines` as the registry a tone is heard against.
ThemeToneRegistry chainRegistry(const ChainLines& lines) {
  ThemeToneRegistry registry;
  for (VoiceId voice = 0; voice < kFugueVoices; ++voice) {
    for (const ChainNote& note : lines[voice])
      registry.record(note.start, voice, note.pitch, note.duration);
  }
  return registry;
}

/// @brief Make the note sounding at `tick` sound `pitch` from `tick` to its end.
/// @return False when the voice is silent there or the note is not the episode's to rewrite.
bool chainRepitch(std::vector<ChainNote>& line, Tick tick, int pitch) {
  const int idx = chainNoteAt(line, tick);
  if (idx < 0) {
    return false;
  }
  ChainNote& note = line[static_cast<std::size_t>(idx)];
  if (note.pitch == pitch) {
    return true;
  }
  if (!note.authored) {
    return false;
  }
  if (note.start == tick) {
    note.pitch = pitch;
    return true;
  }
  const ChainNote tail{tick, note.start + note.duration - tick, pitch, note.authored};
  note.duration = tick - note.start;
  line.insert(line.begin() + idx + 1, tail);
  return true;
}

/// @brief True when every note of `line` sounding in [start, end) is the episode's own.
bool chainAuthored(const std::vector<ChainNote>& line, Tick start, Tick end) {
  return std::all_of(line.begin(), line.end(), [&](const ChainNote& note) {
    return note.authored || note.start >= end || note.start + note.duration <= start;
  });
}

/// @brief Replace what `line` sounds over [start, end) with `notes`.
///
/// A note sounding into `start` is cut there; one starting inside the span keeps only what it
/// sounds past `end`.
void chainOverwrite(std::vector<ChainNote>& line, Tick start, Tick end,
                    const std::vector<ChainNote>& notes) {
  std::vector<ChainNote> kept;
  kept.reserve(line.size() + notes.size());
  for (ChainNote note : line) {
    const Tick note_end = note.start + note.duration;
    if (note.start >= end || note_end <= start) {
      kept.push_back(note);
      continue;
    }
    if (note.start < start) {
      kept.push_back({note.start, start - note.start, note.pitch, note.authored});
    }
    if (note_end > end) {
      kept.push_back({end, note_end - end, note.pitch, note.authored});
    }
  }
  kept.insert(kept.end(), notes.begin(), notes.end());
  std::sort(kept.begin(), kept.end(),
            [](const ChainNote& lhs, const ChainNote& rhs) { return lhs.start < rhs.start; });
  line = std::move(kept);
}

/// @brief Perfect-motion rank by (upper voice, lower voice, arrival tick), clean sites omitted.
using ChainFaults = std::map<std::tuple<std::size_t, std::size_t, Tick>, int>;

/// @brief Rank the perfect motion between every voice pair, onset to onset. A voice is read from
/// its last tone across a rest of up to a bar; a longer rest breaks the succession.
ChainFaults chainFaultsBySite(const ChainLines& lines) {
  std::vector<Tick> ticks;
  for (const std::vector<ChainNote>& line : lines) {
    for (const ChainNote& note : line) {
      ticks.push_back(note.start);
    }
  }
  std::sort(ticks.begin(), ticks.end());
  ticks.erase(std::unique(ticks.begin(), ticks.end()), ticks.end());
  ChainFaults faults;
  for (std::size_t upper = 0; upper < lines.size(); ++upper) {
    for (std::size_t lower = upper + 1; lower < lines.size(); ++lower) {
      const ChainNote* upper_prev = nullptr;
      const ChainNote* lower_prev = nullptr;
      const auto heard = [](const ChainNote* prev, Tick tick) {
        return prev != nullptr &&
               tick <= prev->start + prev->duration + static_cast<Tick>(kTicksPerBar);
      };
      for (const Tick tick : ticks) {
        const int upper_idx = chainNoteAt(lines[upper], tick);
        const int lower_idx = chainNoteAt(lines[lower], tick);
        const ChainNote* upper_now =
            upper_idx < 0 ? nullptr : &lines[upper][static_cast<std::size_t>(upper_idx)];
        const ChainNote* lower_now =
            lower_idx < 0 ? nullptr : &lines[lower][static_cast<std::size_t>(lower_idx)];
        if (upper_now != nullptr && lower_now != nullptr && heard(upper_prev, tick) &&
            heard(lower_prev, tick)) {
          const int rank = perfectMotionRank(upper_prev->pitch, upper_now->pitch, lower_prev->pitch,
                                             lower_now->pitch);
          if (rank != kMotionRankClean) {
            faults[{upper, lower, tick}] = rank;
          }
        }
        upper_prev = upper_now != nullptr ? upper_now : upper_prev;
        lower_prev = lower_now != nullptr ? lower_now : lower_prev;
      }
    }
  }
  return faults;
}

/// @brief True when some site of `after` ranks worse than the same site of `before`.
bool worsensAnyChainSite(const ChainFaults& before, const ChainFaults& after) {
  return std::any_of(after.begin(), after.end(), [&](const auto& site) {
    const auto prior = before.find(site.first);
    return site.second > (prior == before.end() ? kMotionRankClean : prior->second);
  });
}

/// @brief Every (voice, beat) whose tone is part of an unresolved fourth over a held bass.
std::set<std::pair<VoiceId, Tick>> chainFourths(const ChainLines& lines) {
  const auto sounding = [&](VoiceId voice, Tick tick) { return chainPitchAt(lines[voice], tick); };
  std::set<std::pair<VoiceId, Tick>> fourths;
  for (VoiceId voice = 0; voice < kFugueVoices; ++voice) {
    if (lines[voice].empty()) {
      continue;
    }
    const ChainNote& last = lines[voice].back();
    for (Tick beat = lines[voice].front().start / kTicksPerBeat * kTicksPerBeat;
         beat < last.start + last.duration; beat += kTicksPerBeat) {
      const int pitch = sounding(voice, beat);
      if (pitch >= 0 && leavesBassFourth(sounding, voice, pitch, beat, beat + 1)) {
        fourths.insert({voice, beat});
      }
    }
  }
  return fourths;
}

/// @brief Chain two 7-6 suspensions through the drawn stride of each hosting episode.
///
/// In a stride over bars A and B the Spielfigur is cut to four sixteenths walking into a
/// preparation on A beat 4, a step above bar B's root, held over the barline as a seventh
/// over the lowest accompanying voice, which is pinned to bar B's third, and resolved on B
/// beat 2. In a two-voice episode that resolution is held again over beat 3 while the lowest
/// voice steps down to the suspension's pitch class, and resolves by step on beat 4 in place
/// of the half-note close. The chain is pitched from the next stride's head, so it steps into
/// that head, wherever the pinned bar-head tone stays a chord tone; elsewhere it sits on bar
/// B's root and drops the second link when that link would leave for the head by more than a
/// fourth. A link is kept only when the declared-suspension rules hold, the tie lasts at least
/// as long as its resolution, every tone it re-pitches is the episode's own, no voice pair's
/// perfect motion at any onset around it ranks worse, across a rest of up to a bar included, and it
/// writes no unresolved fourth over a held bass; a refused link leaves the stride as it was.
/// The accompanying lines around the chain are re-voiced against it in place, and at a bar head
/// only to a tone the figuration's bar-head rule accepts. The walk into the preparation, the
/// step out of the second link and a tone moved off a perfect fault form no cross relation with
/// what sounds against them; the held tones and their resolutions keep the pitch the link
/// gives them. A stride in a
/// section-close bar never hosts one: that bar's landing takes the cadence trill.
///
/// @param asm_ctx Assembly whose episode material is rewritten in place.
/// @param section_start Strides starting before this tick are left as their builder wrote them.
/// @param replaced Tones already moved after their span was built.
/// @return `replaced` extended by every tone this pass moved.
std::vector<PlacedTone> chainEpisodeSuspensions(FugueAssembly& asm_ctx, Tick section_start,
                                                std::vector<PlacedTone> replaced) {
  HarnessFixture& out = *asm_ctx.out;
  constexpr Tick kBeat = static_cast<Tick>(kTicksPerBeat);
  constexpr Tick kBar = static_cast<Tick>(kTicksPerBar);
  constexpr Tick kSixteenth = kBeat / 4;
  constexpr Tick kEighth = kBeat / 2;
  // The finest stride any voice of this form attacks on (a diminished entry).
  constexpr Tick kAttackGrain = kBeat / 8;
  // A second link leaving for the next head by more than a fourth is not taken.
  constexpr int kMaxChainExit = 5;
  // The stride rhythm the chain rewrites: head, Spielfigur, arrival, approach, close.
  constexpr std::array<Tick, 16> kStrideRhythm = {kEighth,    kEighth,    kEighth,    kEighth,
                                                  kSixteenth, kSixteenth, kSixteenth, kSixteenth,
                                                  kSixteenth, kSixteenth, kSixteenth, kSixteenth,
                                                  kBeat,      kEighth,    kEighth,    2 * kBeat};
  constexpr std::uint16_t kMajorPcs = 0xAB5;         // C D E F G A B
  constexpr std::uint16_t kNaturalMinorPcs = 0x5AD;  // C D Eb F G Ab Bb
  // The home mode's natural scale, which the chain tones come from; set per site.
  std::uint16_t mode_pcs = kMajorPcs;
  const auto pc_of = [](int semis) { return ((semis % 12) + 12) % 12; };
  const auto in_set = [&](std::uint16_t pcs, int pitch) {
    return ((pcs >> pc_of(pitch)) & 1U) != 0;
  };
  const auto consonant = [](int upper, int lower) {
    return upper >= 0 && lower >= 0 &&
           rule_helpers::isConsonantAboveBass(static_cast<std::uint8_t>(std::max(upper, lower)),
                                              static_cast<std::uint8_t>(std::min(upper, lower)));
  };
  const auto step_up = [&](int pitch) {
    for (int delta = 1; delta <= 3; ++delta) {
      if (in_set(mode_pcs, pitch + delta)) {
        return pitch + delta;
      }
    }
    return pitch + 1;
  };
  const auto step_down = [&](int pitch) {
    for (int delta = 1; delta <= 3; ++delta) {
      if (in_set(mode_pcs, pitch - delta)) {
        return pitch - delta;
      }
    }
    return pitch - 1;
  };
  const auto sounding = [&](VoiceId voice, Tick tick) {
    for (auto rep = replaced.rbegin(); rep != replaced.rend(); ++rep) {
      if (rep->voice == voice && tick >= rep->start && tick < rep->start + rep->duration)
        return rep->pitch;
    }
    return asm_ctx.theme_tones.soundingPitchInVoice(voice, tick);
  };
  const auto link_holds = [&](const DeclaredSuspensionReading& reading) {
    return declaredSuspensionHolds(out.harmony, reading, SuspensionType::Sus7_6);
  };
  // The band tone of `pc` below `ceiling` nearest `near`, the lower one on a tie; -1 if none.
  const auto nearest_in_band = [](VoiceId voice, int pc, int near, int ceiling) {
    int best = -1;
    for (int pitch = kBandLo[voice]; pitch <= kBandHi[voice]; ++pitch) {
      if (pitch % 12 == pc && pitch < ceiling &&
          (best < 0 || std::abs(pitch - near) < std::abs(best - near)))
        best = pitch;
    }
    return best;
  };

  for (const EpisodeChainSite& site : asm_ctx.chain_sites) {
    SequenceTemplate& tmpl = out.material.sequence_templates[site.template_index];
    const Tick bar_a = site.bar_a;
    const Tick bar_b = bar_a + kBar;
    mode_pcs = site.mode == Mode::Minor ? kNaturalMinorPcs : kMajorPcs;
    if (bar_a < section_start || tmpl.target_start_tick != bar_a ||
        tmpl.seed_durations.size() != kStrideRhythm.size() ||
        !std::equal(kStrideRhythm.begin(), kStrideRhythm.end(), tmpl.seed_durations.begin()) ||
        std::any_of(out.section_cadence_ticks.begin(), out.section_cadence_ticks.end(),
                    [&](Tick tick) { return tick >= bar_a && tick < bar_b + kBar; })) {
      continue;
    }

    // The three voices from the bar before the stride to two bars after it, where a voice that
    // rests a bar comes back: the stride and the episode figuration verbatim, the rest as each
    // voice sounds.
    const Tick win_lo = bar_a - kBar;
    const Tick win_hi = bar_a + 4 * kBar;
    ChainLines lines;
    Tick cursor = bar_a;
    for (std::size_t slot = 0; slot < tmpl.seed_pitches.size(); ++slot) {
      lines[0].push_back({cursor, tmpl.seed_durations[slot], tmpl.seed_pitches[slot], true});
      cursor += tmpl.seed_durations[slot];
    }
    for (VoiceId voice = 1; voice < kFugueVoices; ++voice) {
      const int section = site.section_index[voice];
      if (section < 0) {
        continue;
      }
      for (const MaterialNote& note :
           out.material.figuration_sections[static_cast<std::size_t>(section)].notes) {
        if (note.start_tick >= win_lo && note.start_tick < win_hi)
          lines[voice].push_back({note.start_tick, note.duration, note.pitch, true});
      }
    }
    for (VoiceId voice = 0; voice < kFugueVoices; ++voice) {
      std::vector<ChainNote> filled;
      for (Tick tick = win_lo; tick < win_hi; tick += kAttackGrain) {
        const int pitch = chainNoteAt(lines[voice], tick) >= 0 ? -1 : sounding(voice, tick);
        if (pitch < 0) {
          continue;
        }
        if (!filled.empty() && filled.back().pitch == pitch &&
            filled.back().start + filled.back().duration == tick) {
          filled.back().duration += kAttackGrain;
        } else {
          filled.push_back({tick, kAttackGrain, pitch, false});
        }
      }
      lines[voice].insert(lines[voice].end(), filled.begin(), filled.end());
      std::sort(lines[voice].begin(), lines[voice].end(),
                [](const ChainNote& lhs, const ChainNote& rhs) { return lhs.start < rhs.start; });
    }
    const auto pitch_at = [&](int voice, Tick tick) {
      return voice < 0 ? -1 : chainPitchAt(lines[static_cast<std::size_t>(voice)], tick);
    };
    const auto lowest_other = [&](Tick tick) {
      int lowest_pitch = -1;
      for (VoiceId voice = 1; voice < kFugueVoices; ++voice) {
        const int pitch = pitch_at(voice, tick);
        if (pitch >= 0 && (lowest_pitch < 0 || pitch < lowest_pitch))
          lowest_pitch = pitch;
      }
      return lowest_pitch;
    };

    // Plan level: the scale tone a step above bar B's root at the V0 octave nearest the
    // model's tone, resolving to the root over the chord third.
    const int root_b = site.chord_b.root_pc % 12;
    const int third_offset = site.chord_b.minor ? 3 : 4;
    int third_pc = (root_b + third_offset) % 12;
    const int step_pc = in_set(mode_pcs, root_b + 2) ? (root_b + 2) % 12 : (root_b + 1) % 12;
    // The preparation keeps a step of room above the band floor for the chain's descent.
    int sus = -1;
    for (int pitch = kBandLo[0] + 2; pitch <= kBandHi[0]; ++pitch) {
      const int model = tmpl.seed_pitches[14];
      if (pitch % 12 == step_pc && (sus < 0 || std::abs(pitch - model) < std::abs(sus - model)))
        sus = pitch;
    }
    if (sus < 0) {
      continue;
    }
    int res = pc_of(sus - 1) == root_b ? sus - 1 : sus - 2;
    // Head level: resolve a step above (or below) the next head, each tone a step above the
    // next, wherever the tone pinned a seventh under the suspension is a chord tone of bar B.
    const Tick next_head_tick = bar_a + 2 * kBar;
    const int head_idx = chainNoteAt(lines[0], next_head_tick);
    const int next_head =
        head_idx >= 0 && lines[0][static_cast<std::size_t>(head_idx)].start == next_head_tick
            ? lines[0][static_cast<std::size_t>(head_idx)].pitch
            : -1;
    if (next_head >= 0) {
      std::array<int, 3> level = {-1, -1, -1};
      for (const int last : {step_up(next_head), step_down(next_head)}) {
        const int held = step_up(last);
        const int first = step_up(held);
        if (first <= kBandHi[0] && last >= kBandLo[0] && first - held <= 2 && held - last <= 2) {
          level = {first, held, last};
          break;
        }
      }
      if (level[0] < 0) {
        continue;
      }
      const int pin_pc = step_up(level[0]) % 12;
      const int pin_role = pc_of(pin_pc - root_b);
      // Over a pinned fifth no chord tone is left for a middle voice.
      const bool middle_sounds = pitch_at(1, bar_b) >= 0 && pitch_at(2, bar_b) >= 0;
      if (pin_role == 0 || pin_role == third_offset || (pin_role == 7 && !middle_sounds)) {
        sus = level[0];
        res = level[1];
        third_pc = pin_pc;
      }
    }
    const int second_step = in_set(mode_pcs, res - 1) ? 1 : (in_set(mode_pcs, res - 2) ? 2 : 0);
    const int chain_exit =
        next_head >= 0 ? std::abs(next_head - (res - std::max(1, second_step))) : 0;
    if (!suspensionIntervalClassesHold(SuspensionType::Sus7_6, pc_of(sus - third_pc),
                                       pc_of(res - third_pc))) {
      continue;
    }

    std::vector<VoiceId> accompaniment;
    for (VoiceId voice = 1; voice < kFugueVoices; ++voice) {
      if (pitch_at(voice, bar_b) >= 0)
        accompaniment.push_back(voice);
    }
    bool supported = !accompaniment.empty();
    for (const VoiceId voice : accompaniment) {
      supported = supported && pitch_at(voice, bar_b + kBeat) >= 0 &&
                  pitch_at(voice, bar_a + 3 * kBeat) >= 0;
    }
    if (!supported) {
      continue;
    }
    const VoiceId lowest = accompaniment.back();
    const int partner = accompaniment.size() > 1 ? static_cast<int>(accompaniment.front()) : -1;

    // Bridge: four sixteenths from the head's last tone to a step or third off the
    // preparation, fewest cross relations, then fewest thirds, turns, unanswered leading tones
    // and augmented steps, then nearest, then from above.
    std::uint16_t scale_pcs = mode_pcs;
    for (std::size_t slot = 0; slot < 4; ++slot) {
      scale_pcs |= static_cast<std::uint16_t>(1U << (tmpl.seed_pitches[slot] % 12));
    }
    std::vector<int> ladder;
    for (int pitch = 40; pitch < 100; ++pitch) {
      if (in_set(scale_pcs, pitch))
        ladder.push_back(pitch);
    }
    const auto rung_of = [&](int pitch) {
      return static_cast<int>(std::lower_bound(ladder.begin(), ladder.end(), pitch) -
                              ladder.begin());
    };
    const int head_rung = rung_of(tmpl.seed_pitches[3]);
    const int sus_rung = rung_of(sus);
    constexpr std::array<int, 4> kMoves = {1, -1, 2, -2};
    std::array<int, 4> bridge = {-1, -1, -1, -1};
    std::array<int, 10> best_key{};
    const Tick bridge_tick = bar_a + 2 * kBeat;
    const auto bridge_onset = [&](std::size_t idx) {
      return bridge_tick + static_cast<Tick>(idx) * kSixteenth;
    };
    ChainLines walked = lines;
    std::vector<ChainNote> walk;
    for (std::size_t idx = 0; idx < bridge.size(); ++idx) {
      walk.push_back({bridge_onset(idx), kSixteenth, sus, true});
    }
    chainOverwrite(walked[0], bridge_tick, bridge_tick + kBeat, walk);
    const ThemeToneRegistry walked_against = chainRegistry(walked);
    std::array<std::vector<HeardTone>, 4> bridge_heard;
    for (std::size_t idx = 0; idx < bridge.size(); ++idx) {
      walked_against.tonesHeardAgainst(bridge_onset(idx), kSixteenth, /*voice=*/0, kFugueVoices,
                                       bridge_heard[idx]);
    }
    for (int code = 0; code < 256; ++code) {
      std::array<int, 4> moves{};
      std::array<int, 4> path{};
      int rung = head_rung;
      bool inside = true;
      for (int idx = 0; idx < 4; ++idx) {
        moves[static_cast<std::size_t>(idx)] =
            kMoves[static_cast<std::size_t>((code >> (6 - 2 * idx)) & 3)];
        rung += moves[static_cast<std::size_t>(idx)];
        inside = inside && rung >= 0 && rung < static_cast<int>(ladder.size());
        path[static_cast<std::size_t>(idx)] = rung;
      }
      const int gap = std::abs(path[3] - sus_rung);
      if (!inside || gap < 1 || gap > 2 ||
          std::find(path.begin(), path.end(), sus_rung) != path.end()) {
        continue;
      }
      const auto [low_rung, high_rung] = std::minmax_element(path.begin(), path.end());
      if (ladder[static_cast<std::size_t>(*high_rung)] > kBandHi[0] ||
          ladder[static_cast<std::size_t>(*low_rung)] < kBandLo[0]) {
        continue;
      }
      int thirds = 0;
      int turns = 0;
      for (int idx = 0; idx < 4; ++idx) {
        thirds += std::abs(moves[static_cast<std::size_t>(idx)]) == 2 ? 1 : 0;
        turns += idx > 0 && (moves[static_cast<std::size_t>(idx - 1)] > 0) !=
                                (moves[static_cast<std::size_t>(idx)] > 0)
                     ? 1
                     : 0;
      }
      int clashes = 0;
      int loose = 0;
      std::uint8_t from = tmpl.seed_pitches[3];
      Tick from_tick = bridge_tick - kEighth;
      for (std::size_t idx = 0; idx <= bridge.size(); ++idx) {
        const int tone = idx < bridge.size() ? ladder[static_cast<std::size_t>(path[idx])] : sus;
        const Tick onset = bridge_onset(idx);
        if (idx < bridge.size() && formsCrossRelation(tone, bridge_heard[idx], out.harmony))
          ++clashes;
        if (rule_helpers::isContextualLeadingTone(from, out.harmony, from_tick) &&
            !rule_helpers::isContextualLeadingToneResolution(from, tone, out.harmony, from_tick))
          ++loose;
        if (rule_helpers::isContextualAugmentedMelodicInterval(
                from, static_cast<std::uint8_t>(tone), out.harmony, from_tick, onset))
          ++loose;
        from = static_cast<std::uint8_t>(tone);
        from_tick = onset;
      }
      const std::array<int, 10> key = {
          clashes,   thirds,    turns,     loose,    gap, path[3] > sus_rung ? 0 : 1,
          -moves[0], -moves[1], -moves[2], -moves[3]};
      if (bridge[0] < 0 || key < best_key) {
        best_key = key;
        for (std::size_t idx = 0; idx < 4; ++idx) {
          bridge[idx] = ladder[static_cast<std::size_t>(path[idx])];
        }
      }
    }
    if (bridge[0] < 0) {
      continue;
    }
    const int pin_one = nearest_in_band(lowest, third_pc, pitch_at(lowest, bar_b), sus);
    const int pin_two = nearest_in_band(lowest, third_pc, pitch_at(lowest, bar_b + kBeat), sus);
    if (pin_one < 0 || pin_two < 0) {
      continue;
    }

    const auto opens_bar_off_chord = [&](Tick tick, int pitch) {
      return tick % kBar == 0 && !rule_helpers::isFigurationAnchorTone(out.harmony, tick, pitch);
    };
    const ChainLines unchained = lines;

    // Link 1: bridge, the preparation held over the barline, the resolution on B beat 2.
    const ChainFaults before = chainFaultsBySite(lines);
    const std::set<std::pair<VoiceId, Tick>> fourths_before = chainFourths(lines);
    const auto adds_fourth = [&]() {
      const std::set<std::pair<VoiceId, Tick>> fourths = chainFourths(lines);
      return !std::includes(fourths_before.begin(), fourths_before.end(), fourths.begin(),
                            fourths.end());
    };
    const Tick prep_tick = bar_a + 3 * kBeat;
    std::vector<ChainNote> link_one;
    for (std::size_t idx = 0; idx < 4; ++idx) {
      link_one.push_back(
          {bar_a + 2 * kBeat + static_cast<Tick>(idx) * kSixteenth, kSixteenth, bridge[idx], true});
    }
    link_one.push_back({prep_tick, 2 * kBeat, sus, true});
    link_one.push_back({bar_b + kBeat, kBeat, res, true});
    chainOverwrite(lines[0], bar_a + 2 * kBeat, bar_b + 2 * kBeat, link_one);
    // A link judged over a tone the write-back leaves alone would not sound as declared.
    bool rewritable = chainRepitch(lines[lowest], bar_b, pin_one);
    rewritable = chainRepitch(lines[lowest], bar_b + kBeat, pin_two) && rewritable;

    // An unprepared preparation re-anchors the lowest voice under it to the consonance that
    // adds the least perfect-interval fault, then the nearest.
    const int prep_bass = pitch_at(lowest, prep_tick);
    if (!consonant(sus, prep_bass) || sus < prep_bass) {
      int best = -1;
      std::pair<int, int> best_cost;
      for (int pitch = kBandLo[lowest]; pitch <= kBandHi[lowest]; ++pitch) {
        if (!in_set(scale_pcs, pitch) || pitch > sus || !consonant(sus, pitch)) {
          continue;
        }
        int faults = 0;
        for (const int upper : {0, partner}) {
          faults += perfectMotionRank(pitch_at(upper, prep_tick - 1), pitch_at(upper, prep_tick),
                                      pitch_at(lowest, prep_tick - 1), pitch);
        }
        const std::pair<int, int> cost = {faults, std::abs(pitch - prep_bass)};
        if (best < 0 || cost < best_cost) {
          best = pitch;
          best_cost = cost;
        }
      }
      if (best >= 0) {
        rewritable = chainRepitch(lines[lowest], prep_tick, best) && rewritable;
      }
    }
    // A middle voice sounds between the bass and the held tone, consonant with both.
    if (partner >= 0) {
      const std::array<std::pair<Tick, int>, 3> held_tones = {
          std::pair<Tick, int>{prep_tick, sus}, {bar_b, sus}, {bar_b + kBeat, res}};
      for (const auto& [tick, tone] : held_tones) {
        const int upper = pitch_at(partner, tick);
        const int bass = pitch_at(lowest, tick);
        if (upper < 0 ||
            (upper >= bass && upper <= tone &&
             (consonant(tone, upper) || (tone - upper) % 12 == 5) && consonant(upper, bass))) {
          continue;
        }
        int best = -1;
        std::pair<int, int> best_cost;
        for (int pitch = std::max(kBandLo[partner], bass);
             pitch <= std::min(kBandHi[partner], tone); ++pitch) {
          if (!in_set(scale_pcs, pitch) || !consonant(tone, pitch) || !consonant(pitch, bass) ||
              opens_bar_off_chord(tick, pitch)) {
            continue;
          }
          const int faults = perfectMotionRank(pitch_at(0, tick - 1), pitch_at(0, tick),
                                               pitch_at(partner, tick - 1), pitch) +
                             perfectMotionRank(pitch_at(partner, tick - 1), pitch,
                                               pitch_at(lowest, tick - 1), bass);
          const std::pair<int, int> cost = {faults, std::abs(pitch - upper)};
          if (best < 0 || cost < best_cost) {
            best = pitch;
            best_cost = cost;
          }
        }
        rewritable = best >= 0 &&
                     chainRepitch(lines[static_cast<std::size_t>(partner)], tick, best) &&
                     rewritable;
      }
    }
    // Every other accompaniment onset from A beat 3 to the next stride moves off a perfect
    // fault it now makes, to a consonant tone within a fifth.
    for (Tick tick = bar_a + 2 * kBeat; tick <= bar_b + kBar; tick += kSixteenth) {
      for (const VoiceId voice : accompaniment) {
        const int idx = chainNoteAt(lines[voice], tick);
        if ((voice == lowest && (tick == bar_b || tick == bar_b + kBeat)) || idx < 0 ||
            lines[voice][static_cast<std::size_t>(idx)].start != tick ||
            !lines[voice][static_cast<std::size_t>(idx)].authored) {
          continue;
        }
        const int current = lines[voice][static_cast<std::size_t>(idx)].pitch;
        const int previous = pitch_at(voice, tick - 1);
        std::vector<VoiceId> others;
        for (VoiceId other = 0; other < kFugueVoices; ++other) {
          if (other != voice && pitch_at(other, tick) >= 0)
            others.push_back(other);
        }
        const auto relief_cost = [&](int pitch) {
          int faults = 0;
          for (const VoiceId other : others) {
            faults += other < voice ? perfectMotionRank(pitch_at(other, tick - 1),
                                                        pitch_at(other, tick), previous, pitch)
                                    : perfectMotionRank(previous, pitch, pitch_at(other, tick - 1),
                                                        pitch_at(other, tick));
          }
          return faults;
        };
        const int current_cost = relief_cost(current);
        if (current_cost == 0) {
          continue;
        }
        int band_floor = kBandLo[voice];
        int band_ceiling = kBandHi[voice];
        int low_now = 128;
        for (const VoiceId other : others) {
          const int other_pitch = pitch_at(other, tick);
          band_floor = other > voice ? std::max(band_floor, other_pitch) : band_floor;
          band_ceiling = other < voice ? std::min(band_ceiling, other_pitch) : band_ceiling;
          low_now = std::min(low_now, other_pitch);
        }
        std::vector<HeardTone> heard;
        chainRegistry(lines).tonesHeardAgainst(
            tick, lines[voice][static_cast<std::size_t>(idx)].duration, voice, kFugueVoices, heard);
        // At a bar head no second voice joins the chord's seventh.
        const ChordEvent* chord =
            tick % kBar == 0 ? rule_helpers::chordAt(out.harmony, tick) : nullptr;
        const int seventh_pc = chord != nullptr && hasSeventh(chord->quality)
                                   ? (chord->root_pc + seventhOffset(chord->quality)) % 12
                                   : -1;
        const bool seventh_taken = std::any_of(others.begin(), others.end(), [&](VoiceId other) {
          return pitch_at(other, tick) % 12 == seventh_pc;
        });
        int best = -1;
        std::pair<int, int> best_cost;
        for (int pitch = band_floor; pitch <= band_ceiling; ++pitch) {
          if (!in_set(scale_pcs, pitch) || std::abs(pitch - current) > 7 ||
              (seventh_taken && pitch % 12 == seventh_pc) || opens_bar_off_chord(tick, pitch)) {
            continue;
          }
          bool agrees = !formsCrossRelation(pitch, heard, out.harmony);
          for (const VoiceId other : others) {
            const int other_pitch = pitch_at(other, tick);
            // A fourth stands only between tones above the lowest sounding one.
            const bool fourth_stands = std::min(pitch, other_pitch) > std::min(pitch, low_now);
            agrees = agrees && (consonant(pitch, other_pitch) ||
                                (fourth_stands && std::abs(pitch - other_pitch) % 12 == 5));
          }
          const std::pair<int, int> cost = {relief_cost(pitch), std::abs(pitch - current)};
          if (agrees && (best < 0 || cost < best_cost)) {
            best = pitch;
            best_cost = cost;
          }
        }
        if (best >= 0 && best_cost.first < current_cost) {
          lines[voice][static_cast<std::size_t>(idx)].pitch = best;
        }
      }
    }
    for (const VoiceId voice : accompaniment) {
      for (const ChainNote& note : lines[voice]) {
        const int unchained_idx = chainNoteAt(unchained[voice], note.start);
        const bool as_built =
            unchained_idx >= 0 &&
            unchained[voice][static_cast<std::size_t>(unchained_idx)].start == note.start &&
            unchained[voice][static_cast<std::size_t>(unchained_idx)].pitch == note.pitch;
        rewritable = rewritable && (as_built || !opens_bar_off_chord(note.start, note.pitch));
      }
    }
    const DeclaredSuspensionReading first_link{prep_tick,
                                               bar_b,
                                               bar_b + kBeat,
                                               sus,
                                               res,
                                               lowest_other(prep_tick),
                                               lowest_other(bar_b),
                                               lowest_other(bar_b + kBeat)};
    const ChainFaults linked = chainFaultsBySite(lines);
    if (!rewritable || !link_holds(first_link) || worsensAnyChainSite(before, linked) ||
        adds_fourth()) {
      continue;
    }

    // Link 2, two voices only: the resolution held over beat 3 above the bass stepping down to
    // the suspension's pitch class, resolving by step on beat 4 in place of the close.
    bool second_link = false;
    int second_res = res - second_step;
    if (partner < 0 && chain_exit <= kMaxChainExit && second_step > 0 &&
        pitch_at(lowest, bar_b + 2 * kBeat) >= 0 && pitch_at(lowest, bar_b + 3 * kBeat) >= 0 &&
        chainAuthored(lines[lowest], bar_b + 2 * kBeat, bar_b + kBar)) {
      const int bass_three =
          nearest_in_band(lowest, sus % 12, pitch_at(lowest, bar_b + kBeat), res);
      if (bass_three >= 0) {
        const ChainLines single = lines;
        const Tick last_tick = bar_b + 3 * kBeat;
        chainOverwrite(lines[0], bar_b + kBeat, last_tick, {{bar_b + kBeat, 2 * kBeat, res, true}});
        chainOverwrite(lines[lowest], bar_b + 2 * kBeat, bar_b + kBar,
                       {{bar_b + 2 * kBeat, 2 * kBeat, bass_three, true}});
        const auto resolves_to = [&](int last) {
          chainOverwrite(lines[0], last_tick, bar_b + kBar, {{last_tick, kBeat, last, true}});
          const DeclaredSuspensionReading next_link{bar_b + kBeat,
                                                    bar_b + 2 * kBeat,
                                                    last_tick,
                                                    res,
                                                    last,
                                                    lowest_other(bar_b + kBeat),
                                                    lowest_other(bar_b + 2 * kBeat),
                                                    lowest_other(last_tick)};
          return link_holds(next_link) && !worsensAnyChainSite(linked, chainFaultsBySite(lines)) &&
                 !adds_fourth();
        };
        // The step's other inflection where that one alone agrees with what sounds against it,
        // unless it would leave for the next head by an augmented step.
        const int inflected = res - (3 - second_step);
        std::vector<HeardTone> heard;
        chainRegistry(lines).tonesHeardAgainst(last_tick, kBeat, /*voice=*/0, kFugueVoices, heard);
        if (formsCrossRelation(second_res, heard, out.harmony) &&
            !formsCrossRelation(inflected, heard, out.harmony) &&
            (next_head < 0 ||
             !isAugmentedStep(inflected, next_head, out.harmony, next_head_tick)) &&
            resolves_to(inflected)) {
          second_link = true;
          second_res = inflected;
        } else {
          second_link = resolves_to(second_res);
        }
        if (!second_link) {
          lines = single;
        }
      }
    }

    // Write the stride, the re-voiced figuration and the declarations back.
    tmpl.seed_pitches.clear();
    tmpl.seed_durations.clear();
    for (const ChainNote& note : lines[0]) {
      if (note.start >= bar_a && note.start < bar_a + 2 * kBar) {
        tmpl.seed_pitches.push_back(static_cast<std::uint8_t>(note.pitch));
        tmpl.seed_durations.push_back(note.duration);
        if (note.start >= bar_a + 2 * kBeat)
          replaced.push_back({note.start, note.duration, 0, note.pitch});
      }
    }
    for (const VoiceId voice : accompaniment) {
      const int section = site.section_index[voice];
      if (section < 0) {
        continue;
      }
      std::vector<MaterialNote>& notes =
          out.material.figuration_sections[static_cast<std::size_t>(section)].notes;
      std::vector<MaterialNote> rebuilt;
      for (const MaterialNote& note : notes) {
        if (note.start_tick < win_lo || note.start_tick >= win_hi)
          rebuilt.push_back(note);
      }
      for (const ChainNote& note : lines[voice]) {
        if (!note.authored) {
          continue;
        }
        addNote(rebuilt, note.start, note.duration, note.pitch);
        if (note.start >= bar_a + 2 * kBeat && note.start <= bar_b + kBar)
          replaced.push_back({note.start, note.duration, voice, note.pitch});
      }
      std::sort(rebuilt.begin(), rebuilt.end(),
                [](const MaterialNote& lhs, const MaterialNote& rhs) {
                  return lhs.start_tick < rhs.start_tick;
                });
      notes = std::move(rebuilt);
    }
    const auto declare = [&](Tick preparation, Tick suspension, int held, int resolved) {
      SuspensionPattern pattern;
      pattern.type = SuspensionType::Sus7_6;
      pattern.preparation_tick = preparation;
      pattern.suspension_tick = suspension;
      pattern.resolution_tick = suspension + kBeat;
      pattern.preparation_pitch = static_cast<std::uint8_t>(held);
      pattern.suspension_pitch = static_cast<std::uint8_t>(held);
      pattern.resolution_pitch = static_cast<std::uint8_t>(resolved);
      pattern.voice = 0;
      out.material.suspension_patterns.push_back(pattern);
    };
    declare(prep_tick, bar_b, sus, res);
    if (second_link) {
      declare(bar_b + kBeat, bar_b + 2 * kBeat, res, second_res);
    }
  }
  return replaced;
}

/// @brief Hold a figuration line's step down over beat 1 or 3 as a declared suspension.
///
/// Every site admitDelayedResolution accepts is taken, in section order. Only figuration is
/// held: statements, episode sequences, pedal preparations and cadenzas keep their rhythm.
/// The lower tone must rest a beat or more and the held one belong to the beat's key or
/// chord. Cadence bars, the bar before each, and any time an earlier declared suspension
/// covers offer no site, so no declared reading changes afterwards.
///
/// @param asm_ctx Assembly whose figuration rhythm is edited in place.
/// @param section_start Figures starting before this tick are left as their builder wrote them.
/// @param replaced Tones already moved after their span was built.
/// @return `replaced` extended by every tone now held over a beat.
std::vector<PlacedTone> holdFigurationSteps(FugueAssembly& asm_ctx, Tick section_start,
                                            std::vector<PlacedTone> replaced) {
  HarnessFixture& out = *asm_ctx.out;
  const HarmonicPlan& plan = out.harmony;
  std::vector<SuspensionPattern>& declared = out.material.suspension_patterns;
  constexpr Tick kBarTicks = static_cast<Tick>(kTicksPerBar);
  constexpr Tick kBeat = static_cast<Tick>(kTicksPerBeat);
  // The finest stride any voice of this form attacks on (a diminished entry).
  constexpr Tick kAttackGrain = kBeat / 8;

  const auto sounding = [&](VoiceId voice, Tick tick) {
    for (auto rep = replaced.rbegin(); rep != replaced.rend(); ++rep) {
      if (rep->voice == voice && tick >= rep->start && tick < rep->start + rep->duration)
        return rep->pitch;
    }
    return asm_ctx.theme_tones.soundingPitchInVoice(voice, tick);
  };
  // What `voice` sounds over [start, end), a repeated pitch read as one note.
  const auto sampled = [&](VoiceId voice, Tick start, Tick end) {
    std::vector<MaterialNote> notes;
    for (Tick tick = start; tick < end; tick += kAttackGrain) {
      const int pitch = sounding(voice, tick);
      if (pitch < 0)
        continue;
      if (!notes.empty() && static_cast<int>(notes.back().pitch) == pitch &&
          notes.back().start_tick + notes.back().duration == tick) {
        notes.back().duration += kAttackGrain;
      } else {
        addNote(notes, tick, kAttackGrain, pitch);
      }
    }
    return notes;
  };

  std::vector<Tick> closed_bars;
  // A cadence closes its own bar and the one approaching it.
  const auto close_cadence = [&](Tick tick) {
    closed_bars.push_back(tick / kBarTicks);
    if (tick >= kBarTicks)
      closed_bars.push_back(tick / kBarTicks - 1);
  };
  for (const Tick tick : out.section_cadence_ticks)
    close_cadence(tick);
  for (const CadenceEvent& cadence : plan.cadences)
    close_cadence(cadence.tick);
  for (const CadentialSixFour& six_four : plan.cadential_six_fours)
    closed_bars.push_back(six_four.tick / kBarTicks);
  const auto in_closed_bar = [&](Tick tick) {
    return std::find(closed_bars.begin(), closed_bars.end(), tick / kBarTicks) != closed_bars.end();
  };

  for (FigurationSection& section : out.material.figuration_sections) {
    if (section.is_pedal_prep || section.is_cadenza)
      continue;
    for (std::size_t idx = 0; idx + 1 < section.notes.size(); ++idx) {
      const MaterialNote& held = section.notes[idx];
      const MaterialNote& lower = section.notes[idx + 1];
      const Tick beat = lower.start_tick;
      const int step = static_cast<int>(held.pitch) - static_cast<int>(lower.pitch);
      if (held.start_tick < section_start || held.start_tick + held.duration != beat ||
          beat % (2 * kBeat) != 0 || step < 1 || step > 2 || lower.duration < kBeat ||
          in_closed_bar(held.start_tick) || in_closed_bar(beat))
        continue;
      const KeyContext key = localKeyAt(plan, beat);
      if (!inKey(held.pitch, key) &&
          (rule_helpers::chordPcsAt(plan, beat) & detail::pcBit(held.pitch % 12)) == 0)
        continue;

      const Tick window_end = beat + lower.duration + kAttackGrain;
      std::array<std::vector<MaterialNote>, kFugueVoices> sounds;
      std::vector<TextureVoice> texture(kFugueVoices);
      for (VoiceId voice = 0; voice < kFugueVoices; ++voice) {
        // The held line sounds from its own section, and past the section's end as placed.
        const bool own = voice == section.voice;
        sounds[voice] = sampled(voice, own ? section.end_tick : held.start_tick, window_end);
        texture[voice].voice = voice;
        if (own)
          texture[voice].parts.push_back(&section.notes);
        texture[voice].parts.push_back(&sounds[voice]);
      }
      DelayedResolutionSite site;
      if (!admitDelayedResolution(out.voice_plan, plan, texture, section.voice, beat, &site))
        continue;
      const SuspensionPattern& pattern = site.pattern;
      if (overlapsDeclaredSuspension(declared, pattern))
        continue;
      holdOverStrongBeat(site);
      declared.push_back(pattern);
      // Later sites read this voice as it now sounds over the beat.
      replaced.push_back({beat, pattern.resolution_tick - beat, section.voice,
                          static_cast<int>(pattern.suspension_pitch)});
    }
  }
  return replaced;
}

/// @brief One tone of a voice as it sounds once every line has been settled.
struct FinishedTone {
  Tick start = 0;
  Tick end = 0;
  int pitch = 0;
  MaterialNote* figure = nullptr;  ///< The figuration note sounding it, null for any other tone.
  bool movable = false;            ///< A figuration tone no declaration or cure holds in place.
};

/// @brief The tones of each voice in onset order.
using FinishedLines = std::array<std::vector<FinishedTone>, kFugueVoices>;

/// @brief One tone of a line given a new pitch.
struct Repitch {
  std::size_t index = 0;
  int pitch = 0;
};

/// @brief Read every voice as it sounds: the figuration note by note, the rest from the registry
///        and `replaced`, where a repeated pitch reads as one tone.
FinishedLines finishedLines(FugueAssembly& asm_ctx, const std::vector<PlacedTone>& replaced) {
  // The finest stride any voice of this form attacks on (a diminished entry).
  constexpr Tick kAttackGrain = static_cast<Tick>(kTicksPerBeat) / 8;
  HarnessFixture& out = *asm_ctx.out;
  Tick piece_end = 0;
  for (const Span& span : out.voice_plan.spans)
    piece_end = std::max(piece_end, span.end_tick);
  FinishedLines lines;
  for (FigurationSection& section : out.material.figuration_sections) {
    for (MaterialNote& note : section.notes) {
      lines[section.voice].push_back(
          {note.start_tick, note.start_tick + note.duration, static_cast<int>(note.pitch), &note});
    }
  }
  const auto by_start = [](const FinishedTone& lhs, const FinishedTone& rhs) {
    return lhs.start < rhs.start;
  };
  for (VoiceId voice = 0; voice < kFugueVoices; ++voice) {
    std::vector<FinishedTone>& line = lines[voice];
    std::sort(line.begin(), line.end(), by_start);
    const auto sounding = [&](Tick tick) {
      for (auto rep = replaced.rbegin(); rep != replaced.rend(); ++rep) {
        if (rep->voice == voice && tick >= rep->start && tick < rep->start + rep->duration)
          return rep->pitch;
      }
      return asm_ctx.theme_tones.soundingPitchInVoice(voice, tick);
    };
    std::vector<FinishedTone> rest;
    Tick tick = 0;
    const auto read_until = [&](Tick end) {
      for (; tick < end; tick += kAttackGrain) {
        const int pitch = sounding(tick);
        if (pitch < 0)
          continue;
        if (!rest.empty() && rest.back().pitch == pitch && rest.back().end == tick)
          rest.back().end += kAttackGrain;
        else
          rest.push_back({tick, tick + kAttackGrain, pitch});
      }
    };
    for (const FinishedTone& tone : line) {
      read_until(tone.start);
      tick = std::max(tick, tone.end);
    }
    read_until(piece_end);
    line.insert(line.end(), rest.begin(), rest.end());
    std::sort(line.begin(), line.end(), by_start);
  }
  return lines;
}

/// @brief Index of the tone of `line` sounding at `tick`, or -1 when the voice is silent.
int finishedToneAt(const std::vector<FinishedTone>& line, Tick tick) {
  const auto next =
      std::upper_bound(line.begin(), line.end(), tick,
                       [](Tick at, const FinishedTone& tone) { return at < tone.start; });
  if (next == line.begin() || std::prev(next)->end <= tick)
    return -1;
  return static_cast<int>(std::prev(next) - line.begin());
}

/// @brief Mark the figuration tones of `lines` that a later pass may still re-pitch.
///
/// @param asm_ctx Assembly `lines` was read from.
/// @param replaced Tones already moved after their span was built.
/// @param first_cure Index in `replaced` of the first tone moved to cure a fault.
/// @param lines Voices whose tones are marked in place.
void markMovableTones(const FugueAssembly& asm_ctx, const std::vector<PlacedTone>& replaced,
                      std::size_t first_cure, FinishedLines& lines) {
  const HarnessFixture& out = *asm_ctx.out;
  // A figuration tone may move unless a declared suspension holds it or leads out of it, or an
  // earlier pass moved it to cure a fault. Not every pass records the tones it moves, so one that
  // no longer sounds as it was spelled counts too.
  const auto spelled_at = [&](VoiceId voice, Tick tick) {
    for (std::size_t rep = first_cure; rep > 0; --rep) {
      const PlacedTone& placed = replaced[rep - 1];
      if (placed.voice == voice && tick >= placed.start && tick < placed.start + placed.duration)
        return placed.pitch;
    }
    return asm_ctx.theme_tones.soundingPitchInVoice(voice, tick);
  };
  for (VoiceId voice = 0; voice < kFugueVoices; ++voice) {
    std::vector<FinishedTone>& line = lines[voice];
    for (std::size_t idx = 0; idx < line.size(); ++idx) {
      FinishedTone& tone = line[idx];
      if (tone.figure == nullptr || tone.pitch != spelled_at(voice, tone.start))
        continue;
      const Tick following = idx + 1 < line.size() ? line[idx + 1].start : tone.start;
      const bool suspended = std::any_of(
          out.material.suspension_patterns.begin(), out.material.suspension_patterns.end(),
          [&](const SuspensionPattern& pattern) {
            return pattern.voice == voice && tone.start <= pattern.resolution_tick &&
                   following >= pattern.preparation_tick;
          });
      const bool cured = std::any_of(replaced.begin() + static_cast<std::ptrdiff_t>(first_cure),
                                     replaced.end(), [&](const PlacedTone& placed) {
                                       return placed.voice == voice && placed.start < tone.end &&
                                              tone.start < placed.start + placed.duration;
                                     });
      tone.movable = !suspended && !cured;
    }
  }
}

/// @brief Give the lowest line's declared sevenths at bar heads a preparation and a step down.
///
/// A site is a bar head whose chord declares a seventh that a figuration tone of the lowest of
/// two or more voices sounds there. A seventh held or struck again over the bar line keeps its
/// place and goes on to the step below; one that cannot is replaced by another chord tone unless
/// it is tied. A fresh one is, in this order, prepared by the tone before it, replaced by another
/// chord tone, or followed by the step below. Only the bar-head tone and its two neighbours move,
/// and none that belongs to a declared suspension or was already moved to cure a fault.
///
/// A changed tone keeps to its band and to the voice order, adds no dissonance or fourth on a
/// beat, forms no perfect-motion fault, a rest in either voice read across, no leap wider than the
/// line has there, no augmented step and no cross relation, and neither doubles nor strands the
/// chord's leading tone. It leaves no upper tone whose appoggiatura could not resolve over it. A
/// third is no leap. A site no change fits stays as it was.
///
/// @param asm_ctx Assembly whose figuration is re-pitched in place.
/// @param section_start Bar heads before this tick are left as their builder wrote them.
/// @param replaced Tones already moved after their span was built.
/// @param first_cure Index in `replaced` of the first tone moved to cure a fault.
void settleBassSevenths(FugueAssembly& asm_ctx, Tick section_start,
                        const std::vector<PlacedTone>& replaced, std::size_t first_cure) {
  constexpr Tick kBar = static_cast<Tick>(kTicksPerBar);
  constexpr Tick kBeat = static_cast<Tick>(kTicksPerBeat);
  constexpr int kWidestThird = 4;
  constexpr int kLeap = 5;
  HarnessFixture& out = *asm_ctx.out;
  const HarmonicPlan& plan = out.harmony;
  if (std::none_of(plan.chords.begin(), plan.chords.end(), [&](const ChordEvent& chord) {
        return chord.start_tick >= section_start && hasSeventh(chord.quality);
      }))
    return;
  FinishedLines lines = finishedLines(asm_ctx, replaced);
  const auto pitch_class = [](int pitch) { return ((pitch % 12) + 12) % 12; };
  const auto pitch_at = [&](VoiceId voice, Tick tick) {
    const int idx = finishedToneAt(lines[voice], tick);
    return idx < 0 ? -1 : lines[voice][static_cast<std::size_t>(idx)].pitch;
  };
  // A resting voice still moves from its last tone, however long the rest.
  const auto pitch_before = [&](VoiceId voice, Tick tick) {
    const std::vector<FinishedTone>& tones = lines[voice];
    const auto next =
        std::lower_bound(tones.begin(), tones.end(), tick,
                         [](const FinishedTone& tone, Tick onset) { return tone.start < onset; });
    return next == tones.begin() ? -1 : std::prev(next)->pitch;
  };
  // A second, fourth, tritone or seventh, compounds included.
  const auto dissonant = [](int one, int two) {
    const int semis = std::abs(one - two) % 12;
    return semis == 1 || semis == 2 || semis == 5 || semis == 6 || semis == 10 || semis == 11;
  };
  const auto step_below = [&](int pitch) {
    const KeyContext home{static_cast<std::uint8_t>(plan.tonic_pc % 12), plan.is_minor};
    return inKey(pitch - 1, home) ? pitch - 1 : pitch - 2;
  };
  const auto leading_pc_at = [&](Tick tick) {
    const ChordEvent* chord = rule_helpers::chordAt(plan, tick);
    return chord != nullptr && chord->quality == ChordQuality::Dominant7 ? (chord->root_pc + 4) % 12
                                                                         : -1;
  };
  const auto names = [&](const ChordEvent& chord, int pitch) {
    std::size_t tone_count = 0;
    const auto tones = chordPitchClasses(chord, &tone_count);
    return std::any_of(tones.begin(), tones.begin() + static_cast<std::ptrdiff_t>(tone_count),
                       [&](std::uint8_t tone) { return tone == pitch_class(pitch); });
  };
  markMovableTones(asm_ctx, replaced, first_cure, lines);

  const Tick first_head = std::max(kBar, (section_start + kBar - 1) / kBar * kBar);
  Tick piece_end = 0;
  for (const std::vector<FinishedTone>& line : lines) {
    if (!line.empty())
      piece_end = std::max(piece_end, line.back().end);
  }
  for (Tick head = first_head; head < piece_end; head += kBar) {
    const ChordEvent* chord = rule_helpers::chordAt(plan, head);
    if (chord == nullptr || !hasSeventh(chord->quality))
      continue;
    const int seventh_pc = (chord->root_pc + seventhOffset(chord->quality)) % 12;
    int voices_sounding = 0;
    int seventh = -1;
    VoiceId voice = 0;
    for (VoiceId other = 0; other < kFugueVoices; ++other) {
      const int pitch = pitch_at(other, head);
      if (pitch < 0)
        continue;
      ++voices_sounding;
      if (seventh < 0 || pitch < seventh) {
        seventh = pitch;
        voice = other;
      }
    }
    if (voices_sounding < 2 || seventh % 12 != seventh_pc)
      continue;
    std::vector<FinishedTone>& line = lines[voice];
    const std::size_t at = static_cast<std::size_t>(finishedToneAt(line, head));
    if (!line[at].movable)
      continue;

    // The tones touching the bar head on either side; null across a rest.
    const auto before = [&](std::size_t idx) -> const FinishedTone* {
      return idx > 0 && line[idx - 1].end == line[idx].start ? &line[idx - 1] : nullptr;
    };
    const auto after = [&](std::size_t idx) -> const FinishedTone* {
      return idx + 1 < line.size() && line[idx].end == line[idx + 1].start ? &line[idx + 1]
                                                                           : nullptr;
    };
    const FinishedTone& tone = line[at];
    const FinishedTone* prev = before(at);
    const FinishedTone* next = after(at);
    const FinishedTone* prev2 = prev != nullptr ? before(at - 1) : nullptr;
    const FinishedTone* next2 = next != nullptr ? after(at + 1) : nullptr;
    int widest = kWidestThird;
    for (const auto& [from, to] : {std::pair{prev2, prev}, std::pair{prev, &tone},
                                   std::pair{&tone, next}, std::pair{next, next2}}) {
      if (from != nullptr && to != nullptr)
        widest = std::max(widest, std::abs(to->pitch - from->pitch));
    }

    // No perfect-motion fault as the line goes from `from` to `to`, arriving at `tick`.
    const auto clean = [&](int from, int to, Tick tick) {
      for (VoiceId other = 0; other < kFugueVoices; ++other) {
        if (other != voice && perfectMotionRank(from, to, pitch_before(other, tick),
                                                pitch_at(other, tick)) != kMotionRankClean)
          return false;
      }
      return true;
    };
    // The line may go from `from` to `to`, arriving at `tick`.
    const auto goes = [&](int from, int to, Tick tick) {
      const int width = std::abs(to - from);
      return width <= widest && width <= 12 && width != 10 && width != 11 &&
             !isAugmentedStep(from, to, plan, tick) && clean(from, to, tick);
    };
    // `cand` in place of tone `idx` may go on to the next tone. Across a rest of this line only
    // the perfect motion counts.
    const auto leaves = [&](std::size_t idx, int cand) {
      if (idx + 1 == line.size())
        return true;
      const FinishedTone& onward = line[idx + 1];
      return after(idx) != nullptr ? goes(cand, onward.pitch, onward.start)
                                   : clean(cand, onward.pitch, onward.start);
    };
    // `cand` may sound in place of `old`.
    const auto fits = [&](const FinishedTone& old, int cand, int leading_pc) {
      if (cand < kBandLo[voice] || cand > kBandHi[voice])
        return false;
      std::vector<HeardTone> heard;
      for (VoiceId other = 0; other < kFugueVoices; ++other) {
        if (other == voice)
          continue;
        for (const FinishedTone& against : lines[other]) {
          if (against.start > old.end)
            break;
          if (against.end + kBeat > old.start)
            heard.push_back({against.pitch, std::max(against.start, old.start)});
        }
      }
      if (formsCrossRelation(cand, heard, plan))
        return false;
      // Every onset of another voice under the tone, its own, and every beat it sounds on.
      std::vector<Tick> struck = {old.start};
      for (VoiceId other = 0; other < kFugueVoices; ++other) {
        for (const FinishedTone& against : lines[other]) {
          if (other != voice && against.start > old.start && against.start < old.end)
            struck.push_back(against.start);
        }
      }
      std::vector<Tick> ticks = struck;
      for (Tick beat = (old.start / kBeat + 1) * kBeat; beat < old.end; beat += kBeat)
        ticks.push_back(beat);
      for (const Tick tick : ticks) {
        const bool onset = std::find(struck.begin(), struck.end(), tick) != struck.end();
        for (VoiceId other = 0; other < kFugueVoices; ++other) {
          const int pitch = other == voice ? -1 : pitch_at(other, tick);
          if (pitch < 0)
            continue;
          if (other < voice ? pitch < cand : pitch > cand)
            return false;
          if (tick == old.start && cand % 12 == leading_pc && pitch % 12 == leading_pc)
            return false;
          const int semis = std::abs(pitch - cand) % 12;
          if (tick % kBeat != 0) {
            if (semis == 1 || semis == 6 || semis == 11)
              return false;
          } else if (dissonant(pitch, cand) && (onset || !dissonant(pitch, old.pitch))) {
            return false;
          }
        }
      }
      return true;
    };
    // An appoggiatura on a tone struck with `cand` would clash with it and give way only once the
    // line has gone on by more than a step.
    const auto strands_lean = [&](std::size_t idx, int cand) {
      const FinishedTone& old = line[idx];
      if (old.start % kBeat != 0)
        return false;
      const FinishedTone* onward = after(idx);
      if (onward != nullptr && std::abs(onward->pitch - cand) <= 2)
        return false;
      const KeyContext key = rule_helpers::keyAt(plan, old.start);
      for (VoiceId other = 0; other < voice; ++other) {
        const int found = finishedToneAt(lines[other], old.start);
        if (found < 0)
          continue;
        const FinishedTone& main = lines[other][static_cast<std::size_t>(found)];
        const Tick length = main.end - main.start;
        const Tick lean = length % (kBeat * 3 / 4) == 0 ? length * 2 / 3 : length / 2;
        if (main.start != old.start || length < kBeat || old.end > main.start + lean)
          continue;
        const int neighbour = detail::spelledScaleStep(
            main.pitch, 1, key.tonic_pc, key.is_minor ? detail::Mode::Minor : detail::Mode::Major,
            rule_helpers::chordPcsAt(plan, old.start));
        const int over = (neighbour - cand) % 12;
        if (neighbour - main.pitch <= 2 && over != 5 && dissonant(neighbour, cand))
          return true;
      }
      return false;
    };
    // No two leaps one way where there were none, and no fourth over the bass on the beat before
    // that now stays because the bass does.
    const auto keeps_line = [&](const std::vector<Repitch>& change) {
      const auto pitch_of = [&](std::size_t idx, bool changed) {
        for (const Repitch& entry : change) {
          if (changed && entry.index == idx)
            return entry.pitch;
        }
        return line[idx].pitch;
      };
      const auto leaps_on = [&](std::size_t idx, bool changed) {
        const int into = pitch_of(idx + 1, changed) - pitch_of(idx, changed);
        const int out_of = pitch_of(idx + 2, changed) - pitch_of(idx + 1, changed);
        return std::min(std::abs(into), std::abs(out_of)) >= kLeap && (into > 0) == (out_of > 0);
      };
      const std::size_t low = change.front().index;
      for (std::size_t idx = low > 2 ? low - 2 : 0;
           idx <= change.back().index && idx + 2 < line.size(); ++idx) {
        if (line[idx].end == line[idx + 1].start && line[idx + 1].end == line[idx + 2].start &&
            leaps_on(idx, true) && !leaps_on(idx, false))
          return false;
      }
      for (const Repitch& entry : change) {
        const FinishedTone& old = line[entry.index];
        const Tick earlier = old.start == 0 ? 0 : (old.start - 1) / kBeat * kBeat;
        const Tick beat = earlier + kBeat;
        if (old.start == 0 || beat >= old.end)
          continue;
        int bass_before = -1;
        int others = -1;  // the lowest other voice on `beat`.
        for (VoiceId other = 0; other < kFugueVoices; ++other) {
          const int then = pitch_at(other, earlier);
          if (then >= 0 && (bass_before < 0 || then < bass_before))
            bass_before = then;
          const int now = other == voice ? -1 : pitch_at(other, beat);
          if (now >= 0 && (others < 0 || now < others))
            others = now;
        }
        bool fourth = false;
        for (VoiceId other = 0; other < kFugueVoices; ++other) {
          const int then = pitch_at(other, earlier);
          fourth = fourth || (then >= 0 && (then - bass_before) % 12 == 5);
        }
        const auto bass_with = [&](int own) { return others < 0 ? own : std::min(own, others); };
        if (fourth && bass_with(entry.pitch) == bass_before && bass_with(old.pitch) != bass_before)
          return false;
      }
      return true;
    };

    const int below = step_below(seventh);
    const int leading_pc = leading_pc_at(head);
    const bool resolves = next != nullptr && next->pitch == below;
    const bool tied = tone.start < head;
    const bool prepared = tied || (prev != nullptr && prev->pitch == seventh);
    if (prepared && resolves)
      continue;
    std::vector<Repitch> step;
    if (next != nullptr && !resolves)
      step.push_back({at + 1, below});
    const bool can_resolve =
        resolves || (next != nullptr && next->movable && goes(seventh, below, next->start) &&
                     fits(*next, below, leading_pc) && leaves(at + 1, below) &&
                     !strands_lean(at + 1, below) && keeps_line(step));

    const auto prepare = [&]() -> std::vector<Repitch> {
      if (!can_resolve || prev == nullptr || prev2 == nullptr || !prev->movable ||
          prev->start / kBar + 1 != head / kBar || prev2->pitch == seventh)
        return {};
      const ChordEvent* chord_before = rule_helpers::chordAt(plan, head - kBar);
      if (chord_before == nullptr || !names(*chord_before, seventh) ||
          !goes(prev2->pitch, seventh, prev->start) ||
          !fits(*prev, seventh, leading_pc_at(head - kBar)))
        return {};
      std::vector<Repitch> change = {{at - 1, seventh}};
      change.insert(change.end(), step.begin(), step.end());
      return keeps_line(change) ? change : std::vector<Repitch>{};
    };
    // The chord tone on the shortest way between the neighbours; a repeat costs a third.
    const auto replace_head = [&]() -> std::vector<Repitch> {
      std::vector<Repitch> best;
      int best_cost = 0;
      for (int cand = kBandLo[voice]; cand <= kBandHi[voice]; ++cand) {
        if (cand % 12 == seventh_pc || !names(*chord, cand) || !fits(tone, cand, leading_pc))
          continue;
        const int into = prev != nullptr ? cand - prev->pitch : 0;
        const int out_of = next != nullptr ? next->pitch - cand : 0;
        if ((cand % 12 == leading_pc && out_of != 1 && out_of != 2) ||
            (prev != nullptr && !goes(prev->pitch, cand, head)) ||
            (prev == nullptr && at > 0 && !clean(line[at - 1].pitch, cand, head)) ||
            !leaves(at, cand) || strands_lean(at, cand) ||
            (std::min(std::abs(into), std::abs(out_of)) >= kLeap && (into > 0) == (out_of > 0)) ||
            !keeps_line({{at, cand}}))
          continue;
        const int cost =
            std::abs(into) + std::abs(out_of) + (into == 0 || out_of == 0 ? kWidestThird : 0);
        if (best.empty() || cost < best_cost) {
          best = {{at, cand}};
          best_cost = cost;
        }
      }
      return best;
    };

    std::vector<Repitch> change;
    if (prepared) {
      if (can_resolve)
        change = step;
      else if (!tied)
        change = replace_head();
    } else {
      change = prepare();
      if (change.empty())
        change = replace_head();
      if (change.empty() && can_resolve)
        change = step;
    }
    for (const Repitch& entry : change) {
      line[entry.index].pitch = entry.pitch;
      line[entry.index].figure->pitch = static_cast<std::uint8_t>(entry.pitch);
    }
  }
}

/// @brief Move a bass figuration tone that sounds one seventh of a local major key against the
///        other in another voice.
///
/// Runs once every line is settled, so only that tone changes. It goes to the scale tone on the
/// shortest way between its neighbours, the leading tone apart, that is consonant with every voice
/// sounding over it, no fourth among them, is no worse in perfect motion on either side, repeats
/// neither neighbour and lies within a fifth of both. A tone no such pitch can replace stays.
///
/// @param asm_ctx Assembly whose figuration is re-pitched in place.
/// @param section_start Tones before this tick are left as their builder wrote them.
/// @param replaced Tones already moved after their span was built.
/// @param first_cure Index in `replaced` of the first tone moved to cure a fault.
void settleBassInflections(FugueAssembly& asm_ctx, Tick section_start,
                           const std::vector<PlacedTone>& replaced, std::size_t first_cure) {
  constexpr VoiceId kBass = kFugueVoices - 1;
  const HarmonicPlan& plan = asm_ctx.out->harmony;
  FinishedLines lines = finishedLines(asm_ctx, replaced);
  markMovableTones(asm_ctx, replaced, first_cure, lines);
  // The other voices' tones over a bass tone, each with the tick it is first heard there.
  const auto heard_over = [&](const FinishedTone& tone) {
    std::vector<HeardTone> heard;
    for (VoiceId other = 0; other < kBass; ++other) {
      for (const FinishedTone& above : lines[other]) {
        if (above.start < tone.end && above.end > tone.start)
          heard.push_back({above.pitch, std::max(above.start, tone.start)});
      }
    }
    return heard;
  };
  const auto sounds_both_sevenths = [&](int pitch, const std::vector<HeardTone>& heard) {
    return std::any_of(heard.begin(), heard.end(), [&](const HeardTone& above) {
      const KeyContext key = rule_helpers::keyAt(plan, above.judged_at);
      const int lowered = (key.tonic_pc + 10) % 12;
      const int raised = (key.tonic_pc + 11) % 12;
      return !key.is_minor && ((pitch % 12 == lowered && above.pitch % 12 == raised) ||
                               (pitch % 12 == raised && above.pitch % 12 == lowered));
    });
  };
  // Rank of the bass's motion against `other`, arriving at `tick`; a rest hides no tone.
  const auto motion_rank = [&](int from, int into, VoiceId other, Tick tick) {
    const std::vector<FinishedTone>& line = lines[other];
    const auto next =
        std::lower_bound(line.begin(), line.end(), tick,
                         [](const FinishedTone& tone, Tick onset) { return tone.start < onset; });
    const int now = finishedToneAt(line, tick);
    if (next == line.begin() || now < 0)
      return kMotionRankClean;
    return perfectMotionRank(from, into, std::prev(next)->pitch,
                             line[static_cast<std::size_t>(now)].pitch);
  };

  std::vector<FinishedTone>& bass = lines[kBass];
  for (std::size_t idx = 1; idx + 1 < bass.size(); ++idx) {
    FinishedTone& tone = bass[idx];
    if (!tone.movable || tone.start < section_start)
      continue;
    const std::vector<HeardTone> heard = heard_over(tone);
    if (!sounds_both_sevenths(tone.pitch, heard))
      continue;
    const FinishedTone& prev = bass[idx - 1];
    const FinishedTone& next = bass[idx + 1];
    const KeyContext key = rule_helpers::keyAt(plan, tone.start);
    const int raised = (key.tonic_pc + 11) % 12;
    const auto serves = [&](int cand) {
      if (cand == prev.pitch || cand == next.pitch || !inKey(cand, key) || cand % 12 == raised)
        return false;
      const bool clashes = std::any_of(heard.begin(), heard.end(), [&](const HeardTone& above) {
        const int semis = std::abs(above.pitch - cand) % 12;
        return semis == 5 || !rule_helpers::isConsonantInterval(semis);
      });
      if (clashes)
        return false;
      for (VoiceId other = 0; other < kBass; ++other) {
        if (motion_rank(prev.pitch, cand, other, tone.start) >
                motion_rank(prev.pitch, tone.pitch, other, tone.start) ||
            motion_rank(cand, next.pitch, other, next.start) >
                motion_rank(tone.pitch, next.pitch, other, next.start))
          return false;
      }
      return true;
    };
    const int lowest = std::max(
        {kBandLo[kBass], prev.pitch - interval::kPerfect5th, next.pitch - interval::kPerfect5th});
    const int highest = std::min(
        {kBandHi[kBass], prev.pitch + interval::kPerfect5th, next.pitch + interval::kPerfect5th});
    int best = -1;
    std::pair<int, int> best_cost;
    for (int cand = lowest; cand <= highest; ++cand) {
      const std::pair cost{std::abs(cand - prev.pitch) + std::abs(next.pitch - cand),
                           std::abs(cand - tone.pitch)};
      if (serves(cand) && (best < 0 || cost < best_cost)) {
        best = cand;
        best_cost = cost;
      }
    }
    if (best < 0)
      continue;
    tone.pitch = best;
    tone.figure->pitch = static_cast<std::uint8_t>(best);
  }
}

}  // namespace

bool relatedKeyApproachClearsExposition(int entry_bar, int exposition_end_bar) {
  return entry_bar - kRelatedKeyApproachBars >= exposition_end_bar;
}

int episodeChainRate(std::uint32_t seed) {
  // Episode 7-6 suspensions per 1000 episode bars in the 26 reference three-voice fugues.
  constexpr std::array<int, 26> kRates = {0,   0,   0,   0,   0,   0,   0,   0,  0,
                                          0,   0,   23,  34,  45,  59,  61,  97, 107,
                                          114, 177, 204, 234, 239, 252, 261, 440};
  return kRates[rng::seedBlockChoice(seed, rng::SeedDecision::kEpisodeChainHost,
                                     static_cast<std::uint32_t>(kRates.size()))];
}

int episodeChainHosts(std::uint32_t seed, int episodes) {
  // The same rate measured in pieces whose every episode hosts a chain.
  constexpr int kFullyHostedRate = 335;
  const int rate = episodeChainRate(seed);
  if (rate == 0 || episodes < 1)
    return 0;
  return std::clamp((2 * rate * episodes + kFullyHostedRate) / (2 * kFullyHostedRate), 1, episodes);
}

bool episodeHostsChain(std::uint32_t seed, int episode, int episodes) {
  const int hosts = episodeChainHosts(seed, episodes);
  if (hosts == 0 || episode >= episodes)
    return false;
  const int phase = static_cast<int>(rng::seedChoice(seed, rng::SeedDecision::kEpisodeChainHost,
                                                     static_cast<std::uint32_t>(episodes), 1));
  return (episode * hosts + phase) % episodes < hosts;
}

int fugueSectionOrdinal(FormType form) {
  switch (form) {
    case FormType::ToccataAndFugue:
      return 1;
    case FormType::FantasiaAndFugue:
      return 2;
    default:
      return 0;
  }
}

void settleFugueSection(FugueAssembly& asm_ctx, int first_bar) {
  const Tick section_start = barTick(first_bar);
  // Where the reliefs leave a head set off the chord no clean tone, its bar goes back to the chord
  // and they run again over it. Each round returns a bar at least, so the rounds end.
  const bool may_return = !asm_ctx.on_chord_bars.empty();
  HarnessFixture as_built = may_return ? *asm_ctx.out : HarnessFixture{};
  WaveVetoStats stats = waveVetoStats();
  std::vector<PlacedTone> returned;
  std::vector<PlacedTone> replaced;
  std::size_t first_cure = 0;
  for (std::vector<OnChordBar> stranded;; stranded.clear()) {
    replaced = spellFreeLinesInLocalKey(asm_ctx, section_start, returned);
    replaced = agreeWithThemeInflections(asm_ctx, section_start, std::move(replaced));
    // Up to here a tone moved only to be spelled in its key.
    first_cure = replaced.size();
    replaced = relieveFigurationHandoffs(asm_ctx, section_start, std::move(replaced));
    replaced = relieveFigurationSeams(asm_ctx, section_start, std::move(replaced));
    replaced = relieveFigurationParallels(asm_ctx, section_start, std::move(replaced));
    replaced = resettleOffChordHeads(asm_ctx, section_start, std::move(replaced), &stranded);
    if (stranded.empty())
      break;
    for (const OnChordBar& bar : stranded) {
      returnBarToChord(bar.section, &as_built, &returned);
      stats.replace(bar.off_chord_stats, bar.on_chord_stats);
    }
    *asm_ctx.out = as_built;
    waveVetoStats() = stats;
  }
  retractUnsupportedSevenths(asm_ctx, section_start);
  replaced = chainEpisodeSuspensions(asm_ctx, section_start, std::move(replaced));
  replaced = holdFigurationSteps(asm_ctx, section_start, std::move(replaced));
  settleBassSevenths(asm_ctx, section_start, replaced, first_cure);
  settleBassInflections(asm_ctx, section_start, replaced, first_cure);
}

HarnessFixture buildFugueForm(const ResolvedRequest& req) {
  HarnessFixture out;
  out.voice_plan.num_voices = 3;
  SpanId next_id = 0;
  FugueAssembly asm_ctx{&out, &next_id, {}};
  appendFugueSection(asm_ctx, /*first_bar=*/0, static_cast<int>(req.bars), req);
  settleFugueSection(asm_ctx, /*first_bar=*/0);
  return out;
}

HarnessFixture buildPreludeAndFugueForm(const ResolvedRequest& req) {
  HarnessFixture out;
  out.voice_plan.num_voices = 3;
  SpanId next_id = 0;
  FugueAssembly asm_ctx{&out, &next_id, {}};

  const int total = static_cast<int>(req.bars);
  // Prelude length = N/3 rounded to 4, clamped to [4, 32]; the rest is fugue
  // (kept >= kMinFugueSectionBars so the fugue half always carries all three entries + coda).
  int prelude_bars = ((total / 3 + 2) / 4) * 4;
  prelude_bars = std::clamp(prelude_bars, 4, 32);
  if (total - prelude_bars < kMinFugueSectionBars) {
    prelude_bars = total - kMinFugueSectionBars;
    prelude_bars = std::max(4, (prelude_bars / 4) * 4);
  }
  const int fugue_bars = total - prelude_bars;

  const Mode mode = req.mode;
  const int harm_idx = static_cast<int>(req.seed % 4);
  const int fig_offset = static_cast<int>(req.seed % 4);

  // --- PRELUDE (bars 0 .. prelude_bars-1). V0 + V1 per-beat chord-tone-
  //     anchored sawtooth figuration (the proven WTC-pair construction: every
  //     beat restarts on a chord tone so the on-beat verticals stay consonant);
  //     V2 adds quarter-note pedal-register support. Harmony cycles the
  //     diatonic pattern with 4-bar cadences. ---
  std::vector<ChordSpec> prelude_plan = buildRepeatingChordPlan(prelude_bars, mode, harm_idx);
  // No related-key approach interrupts the prelude's repeating pattern, so every
  // fifth-fall in it is a plain dominant and no bar has to be held back to a
  // triad. Nothing here is verbatim thematic material either: all three voices
  // are figuration reading the same chord, which is the texture a chain of
  // seventh chords is written for.
  markDominantSevenths(prelude_plan, /*triad_only_bars=*/{}, mode, /*cyclic=*/false);
  emitHarmony(out, prelude_plan, mode, 0);

  // The prelude uses the same parallel-aware scalar-wave figuration as the
  // fugue body (addFigurationSpan): every beat opens on a consonant chord tone
  // that does not form a parallel fifth/octave against the voices already placed
  // in the same window, and the wave between anchors is likewise parallel-aware.
  // Voices are built top-down (V0 -> V1 -> V2) so each lower voice reads the
  // higher ones already recorded and avoids parallels against them; the disjoint
  // bands keep V0 >= V1 >= V2 so voice_crossing never fires. The plan is indexed
  // by absolute bar (plan_base = 0).
  //
  // V0 prelude figuration (sixteenths) split into 2-bar sections; the final
  // section is is_pedal_prep so PedalPreparation links into the fugue. A 2-bar
  // chunk size keeps every V0 section window distinct from the single
  // whole-prelude V1 / V2 windows below (the FigurationCarrier dispatch matches
  // sections by window only, so two sections sharing a window would collide).
  for (int sec_start = 0; sec_start < prelude_bars; sec_start += 2) {
    const int sec_last = std::min(sec_start + 1, prelude_bars - 1);
    const bool pedal_prep = (sec_last == prelude_bars - 1);
    addFigurationSpan(asm_ctx, 0, sec_start, sec_last, prelude_plan, 0, mode, 4, fig_offset,
                      pedal_prep);
  }
  // V1 prelude bass support (eighths) across the whole prelude (single window).
  addFigurationSpan(asm_ctx, 1, 0, prelude_bars - 1, prelude_plan, 0, mode, 2, fig_offset);
  // V2 prelude pedal-register support (quarter-note chord tones) across the
  // whole prelude, so all three voices sound through the prelude instead of
  // leaving the bass register empty.
  addFigurationSpan(asm_ctx, 2, 0, prelude_bars - 1, prelude_plan, 0, mode, 1, fig_offset);

  // The prelude closes before the fugue enters. Preserve that structural
  // boundary for ornamentation, tempo segmentation, and organ/harpsichord
  // registration terraces.
  out.section_cadence_ticks.push_back(barTick(prelude_bars - 1));
  out.registration_step_ticks.push_back(barTick(prelude_bars));

  // --- FUGUE (bars prelude_bars .. total-1). Reuse the full fugue assembly at
  //     a bar offset; span ids continue from the prelude (shared next_id). ---
  appendFugueSection(asm_ctx, prelude_bars, fugue_bars, req);
  // The prelude is fugue-idiom figuration in the same registry, so it is settled with the fugue.
  settleFugueSection(asm_ctx, /*first_bar=*/0);

  // Keep the concatenated HarmonicPlan chords in tick order.
  std::stable_sort(
      out.harmony.chords.begin(), out.harmony.chords.end(),
      [](const ChordEvent& lhs, const ChordEvent& rhs) { return lhs.start_tick < rhs.start_tick; });

  return out;
}

}  // namespace bach::composer
