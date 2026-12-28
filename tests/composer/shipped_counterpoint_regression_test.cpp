// Shipped-output counterpoint ratchet.
//
// Every shipped form emits carrier spans only, so both operands of a
// counterpoint finding are fixed (Material/Ornament) sources and the
// validator's fixed-source exemption suppresses the finding: the composer
// cannot rewrite an immutable carrier, so the rule is recorded as diagnostic
// information rather than a failure. A test that only asserts
// ValidationStatus::Ok therefore says nothing at all about the contrapuntal
// quality of the notes that actually ship.
//
// This file counts parallel and hidden perfect intervals directly from the
// note array the shipped path emits, bypassing the validator and its exemptions
// entirely, and holds each form to a per-form ceiling. The judge of a single
// motion pair is the shared classifyPerfectMotion; only the sampling and
// bookkeeping around it are written here.
//
// TWO SURFACES, because the piece has two and neither one describes it alone.
//
// Composer::run produces the counterpoint; the ornament pass then rewrites the
// same array, and it is the pass's output that ships. A trill, a turn or a
// slide replaces one held tone with several moving ones, so the pass both adds
// motion of its own and -- because the two structural tones are no longer
// consecutive onsets -- hides motion that was there before it. Decoration
// hiding a parallel is not the same as a form not writing one, and a ratchet
// that reads only the decorated array would let a form close a gate by
// ornamenting over the fault instead of removing it.
//
// So both are counted:
//
//   structural : Composer::run's own output. The strict column only. This is
//                the counterpoint the form builders actually wrote, and no
//                amount of decoration may be what brings it to zero.
//   shipped    : after the ornament pass and output placement in the key the
//                cell's seed rotates to. All four columns. Everything past
//                placement -- velocity curve, renderer, MIDI writer -- leaves
//                pitch and onset alone, so this is the final contrapuntal
//                surface, and it is the surface the product's own gate reads
//                (applyCounterpointBudget over FinalScore validation).
//
// Cells come from the shared shipped-surface enumerator and are judged by the
// product gate first: a cell the product would refuse fails the sweep instead of
// adding notes no user receives.
//
// The ornament configuration is not rebuilt here. resolveFixtureOrnamentContext
// is the product's own derivation, called with the product's own instrument
// default and tempo, because a decoration density chosen locally would put this
// file back to describing a note array of its own.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

#include "composer/chord_voicing.h"
#include "composer/harmonic_plan.h"
#include "composer/material.h"
#include "composer/provenance.h"
#include "composer/rule_helpers.h"
#include "composer/texture_helpers.h"
#include "composer/voice_intent.h"
#include "core/basic_types.h"
#include "core/pitch_utils.h"
#include "product_gate_test_util.h"

namespace bach::composer {
namespace {

// --- Independent perfect-motion counter -------------------------------------

struct PerfectMotionCounts {
  std::size_t parallel_fifth = 0;
  std::size_t parallel_octave = 0;  // includes unisons (interval class 0)
  std::size_t hidden_fifth = 0;
  std::size_t hidden_octave = 0;
  std::size_t battuta = 0;  // contrary-motion arrival, upper voice leaping down
  // Leaving a perfect class and reaching the same class again in contrary
  // motion. Counted because an outside reading that pools it with the true
  // parallel reports an octave column an order of magnitude worse than the
  // counterpoint it describes, and a class nobody counts cannot be shown to be
  // holding steady.
  std::size_t anti_parallel = 0;
  // Consecutive pair successions examined: every place two voices both sound at
  // an onset and both sounded at the onset before it, which is exactly the set
  // of chances any of the columns above had to find something. Without it the
  // columns are numerators with no denominator, and a count that falls cannot be
  // told from a count that falls because there is less music to count in.
  std::size_t successions = 0;

  std::size_t strict() const { return parallel_fifth + parallel_octave; }
  std::size_t hidden() const { return hidden_fifth + hidden_octave; }

  void add(const PerfectMotionCounts& other) {
    parallel_fifth += other.parallel_fifth;
    parallel_octave += other.parallel_octave;
    hidden_fifth += other.hidden_fifth;
    hidden_octave += other.hidden_octave;
    battuta += other.battuta;
    anti_parallel += other.anti_parallel;
    successions += other.successions;
  }
};

// Per-voice note lookup with the same window semantics the validator uses: a
// note sounds over [start_tick, start_tick + duration), and when several notes
// of one voice overlap a tick the latest-starting one wins (ties inside one
// start_tick resolve to the last note in score order). Written out here rather
// than shared so that a change to the validator's sampling cannot silently
// move this gate.
class SoundingPitchIndex {
 public:
  explicit SoundingPitchIndex(const std::vector<NoteEvent>& notes) : notes_(notes), by_voice_(256) {
    boundaries_.reserve(2 * notes.size());
    for (std::size_t index = 0; index < notes.size(); ++index) {
      by_voice_[notes[index].voice].push_back(index);
      boundaries_.push_back(notes[index].start_tick);
      boundaries_.push_back(notes[index].start_tick + notes[index].duration);
    }
    for (auto& indices : by_voice_) {
      std::stable_sort(indices.begin(), indices.end(), [&](std::size_t left, std::size_t right) {
        return notes_[left].start_tick < notes_[right].start_tick;
      });
      if (!indices.empty())
        voices_.push_back(notes_[indices.front()].voice);
    }
    std::sort(boundaries_.begin(), boundaries_.end());
    boundaries_.erase(std::unique(boundaries_.begin(), boundaries_.end()), boundaries_.end());
  }

  // Returns 0 when the voice rests at this tick.
  std::uint8_t pitchAt(VoiceId voice, Tick tick) const {
    const NoteEvent* note = noteAt(voice, tick);
    return note != nullptr ? note->pitch : 0;
  }

  // Position in the note array of the note this voice sounds at `tick`, or
  // kNone when it rests there.
  static constexpr std::size_t kNone = static_cast<std::size_t>(-1);
  std::size_t noteIndexAt(VoiceId voice, Tick tick) const {
    const NoteEvent* note = noteAt(voice, tick);
    return note != nullptr ? static_cast<std::size_t>(note - notes_.data()) : kNone;
  }

  // Tick this voice's sound at `tick` runs out at, or `tick` itself when it is
  // silent there. Sampling pitches at onsets alone cannot see a rest that opens
  // and closes strictly between two onsets -- no note starts inside it, so the
  // walk steps straight over the silence and reads the tones on either side as
  // consecutive motion.
  Tick soundEnd(VoiceId voice, Tick tick) const {
    const NoteEvent* note = noteAt(voice, tick);
    return note != nullptr ? note->start_tick + note->duration : tick;
  }

  // Read the first actual pitch change, including releases so a rest cannot
  // disappear between two sampled onsets. Same-pitch ties and reattacks keep
  // the line continuous; a step through another pitch is not a resolution.
  bool immediateDownwardResolution(VoiceId voice, Tick tick, Tick through,
                                   Tick* resolution_tick) const {
    const std::uint8_t original = pitchAt(voice, tick);
    if (original == 0 || through < tick)
      return false;
    auto boundary = std::upper_bound(boundaries_.begin(), boundaries_.end(), tick);
    for (; boundary != boundaries_.end() && *boundary <= through; ++boundary) {
      const std::uint8_t pitch = pitchAt(voice, *boundary);
      if (pitch == original)
        continue;
      if (pitch != 0 && (pitch + 1 == original || pitch + 2 == original)) {
        *resolution_tick = *boundary;
        return true;
      }
      return false;
    }
    return false;
  }

  bool lowestPitchHolds(Tick tick, Tick through, std::uint8_t bass) const {
    if (bass == 0 || through < tick)
      return false;
    const auto has_bass = [&](Tick sample) {
      std::uint8_t lowest = 0;
      for (VoiceId voice : voices_) {
        const std::uint8_t pitch = pitchAt(voice, sample);
        if (pitch != 0 && (lowest == 0 || pitch < lowest))
          lowest = pitch;
      }
      return lowest == bass;
    };
    if (!has_bass(tick))
      return false;
    auto boundary = std::upper_bound(boundaries_.begin(), boundaries_.end(), tick);
    for (; boundary != boundaries_.end() && *boundary <= through; ++boundary) {
      if (!has_bass(*boundary))
        return false;
    }
    return true;
  }

 private:
  const NoteEvent* noteAt(VoiceId voice, Tick tick) const {
    const auto& indices = by_voice_[voice];
    auto iter = std::upper_bound(
        indices.begin(), indices.end(), tick,
        [&](Tick value, std::size_t index) { return value < notes_[index].start_tick; });
    while (iter != indices.begin()) {
      --iter;
      const NoteEvent& note = notes_[*iter];
      if (note.start_tick <= tick && tick < note.start_tick + note.duration)
        return &note;
    }
    return nullptr;
  }

  const std::vector<NoteEvent>& notes_;
  std::vector<std::vector<std::size_t>> by_voice_;
  std::vector<Tick> boundaries_;
  std::vector<VoiceId> voices_;
};

// Counts perfect-interval motion over every voice pair at the union of note
// onsets. A rest in either voice breaks the succession: the pitches on either
// side of a gap are not consecutive motion, so remembering them across the gap
// would report a parallel that nobody hears.
PerfectMotionCounts countPerfectMotion(const std::vector<NoteEvent>& notes) {
  PerfectMotionCounts counts;
  if (notes.empty())
    return counts;

  std::vector<Tick> ticks;
  ticks.reserve(notes.size());
  std::vector<VoiceId> voices;
  for (const NoteEvent& note : notes) {
    ticks.push_back(note.start_tick);
    if (std::find(voices.begin(), voices.end(), note.voice) == voices.end())
      voices.push_back(note.voice);
  }
  std::sort(ticks.begin(), ticks.end());
  ticks.erase(std::unique(ticks.begin(), ticks.end()), ticks.end());
  std::sort(voices.begin(), voices.end());

  const SoundingPitchIndex index(notes);
  // Voice 0 is the highest part by convention, so the lower voice index is the
  // "upper" operand of classifyPerfectMotion (the leap side of the
  // hidden-perfect rule).
  for (std::size_t upper = 0; upper < voices.size(); ++upper) {
    for (std::size_t lower = upper + 1; lower < voices.size(); ++lower) {
      std::uint8_t prev_upper = 0;
      std::uint8_t prev_lower = 0;
      Tick prev_tick = 0;
      for (Tick tick : ticks) {
        const std::uint8_t upper_pitch = index.pitchAt(voices[upper], tick);
        const std::uint8_t lower_pitch = index.pitchAt(voices[lower], tick);
        if (upper_pitch == 0 || lower_pitch == 0) {
          prev_upper = 0;
          prev_lower = 0;
          prev_tick = tick;
          continue;
        }
        // A rest between the two sampled onsets breaks the succession just as a
        // rest ON one of them does. Sampling only at onsets cannot see it --
        // nothing starts inside a silence -- so the sound reaching from the
        // previous onset has to be asked whether it lasted all the way here.
        if (index.soundEnd(voices[upper], prev_tick) < tick ||
            index.soundEnd(voices[lower], prev_tick) < tick) {
          prev_upper = 0;
          prev_lower = 0;
        }
        if (prev_upper != 0 && prev_lower != 0) {
          ++counts.successions;
          switch (classifyPerfectMotion(prev_upper, upper_pitch, prev_lower, lower_pitch)) {
            case PerfectMotionKind::ParallelFifth:
              ++counts.parallel_fifth;
              break;
            case PerfectMotionKind::ParallelOctave:
              ++counts.parallel_octave;
              break;
            case PerfectMotionKind::HiddenFifth:
              ++counts.hidden_fifth;
              break;
            case PerfectMotionKind::HiddenOctave:
              ++counts.hidden_octave;
              break;
            case PerfectMotionKind::None:
              break;
          }
          // Battuta and the anti-parallel are both contrary motion, so
          // classifyPerfectMotion -- which only ever reports same-direction
          // arrivals -- necessarily returns None for them. Counting them in the
          // same sweep rather than separate ones keeps every way of reaching a
          // perfect interval on one sampling grid.
          if (isBattutaMotion(prev_upper, upper_pitch, prev_lower, lower_pitch)) {
            ++counts.battuta;
          }
          if (isAntiParallelPerfectMotion(prev_upper, upper_pitch, prev_lower, lower_pitch)) {
            ++counts.anti_parallel;
          }
        }
        prev_upper = upper_pitch;
        prev_lower = lower_pitch;
        prev_tick = tick;
      }
    }
  }
  return counts;
}

// --- Unresolved second inversions -------------------------------------------
//
// The perfect fourth is the one interval whose consonance depends on where it
// sits: a consonance between upper voices, a dissonance above the bass. The
// grammar licenses it above the bass in three ways, and all three MOVE -- it
// resolves down by step over a held bass, the bass itself steps away under it,
// or it stands over a pedal (a note the composer stamped PedalCarrier or
// PedalCommitted/PedalPreparation). A fourth counts as resolved only when the
// voice that bears it steps down by one or two semitones itself. What is not licensed is a bass
// that simply parks under one: it holds into the next beat and the fourth above it neither resolves
// nor is left. That is the count below.
//
// Sampled on the beat grid, not at note onsets, because a vertical is heard for
// as long as it sounds: a whole-bar fourth is four beats of it, and an onset
// sweep would read the same thing as one event and rank it with a passing
// sixteenth. The interval classes the perfect-motion counter above reads are
// motions between two onsets, which is why the two use different grids.
struct BassFourthCounts {
  // Every beat sample of a voice sounding above the lowest one: the chances the
  // count below had. Same role as PerfectMotionCounts::successions.
  std::size_t upper_samples = 0;
  std::size_t unresolved = 0;
  // `unresolved` split by the shape of the upper note (rule_helpers::BassFourthKind).
  std::size_t held = 0;
  std::size_t short_step = 0;
  std::size_t short_leap = 0;
  std::size_t short_other = 0;

  // Fourths of a declared cadential six-four whose composed line resolves them,
  // by the same kinds: left out of every column above.
  std::array<std::size_t, 4> six_four_exempt{};

  void add(const BassFourthCounts& other) {
    upper_samples += other.upper_samples;
    unresolved += other.unresolved;
    held += other.held;
    short_step += other.short_step;
    short_leap += other.short_leap;
    short_other += other.short_other;
    for (std::size_t kind = 0; kind < six_four_exempt.size(); ++kind)
      six_four_exempt[kind] += other.six_four_exempt[kind];
  }

  std::size_t sixFourExempted() const {
    std::size_t total = 0;
    for (std::size_t count : six_four_exempt)
      total += count;
    return total;
  }

  void count(rule_helpers::BassFourthKind kind) {
    ++unresolved;
    switch (kind) {
      case rule_helpers::BassFourthKind::Held:
        ++held;
        break;
      case rule_helpers::BassFourthKind::ShortStepwise:
        ++short_step;
        break;
      case rule_helpers::BassFourthKind::ShortLeapOut:
        ++short_leap;
        break;
      case rule_helpers::BassFourthKind::ShortOther:
        ++short_other;
        break;
    }
  }
};

// Per-kind pins for the bass-fourth column.
struct BassFourthPins {
  std::size_t held;
  std::size_t short_step;
  std::size_t short_leap;
  std::size_t short_other;

  std::size_t total() const { return held + short_step + short_leap + short_other; }
};

void expectBassFourthPins(const BassFourthCounts& counts, const BassFourthPins& pins, FormType form,
                          const char* what) {
  EXPECT_EQ(counts.held, pins.held) << formTypeToString(form) << ": " << what << " (held)";
  EXPECT_EQ(counts.short_step, pins.short_step)
      << formTypeToString(form) << ": " << what << " (short, stepwise)";
  EXPECT_EQ(counts.short_leap, pins.short_leap)
      << formTypeToString(form) << ": " << what << " (short, left by leap)";
  EXPECT_EQ(counts.short_other, pins.short_other)
      << formTypeToString(form) << ": " << what << " (short, other)";
  EXPECT_EQ(counts.unresolved, pins.total()) << formTypeToString(form) << ": " << what
                                             << " (upper samples=" << counts.upper_samples << ")";
}

// True for a note the composer stamped as a held pedal. Provenance is
// index-parallel to the note array; without it (hand-built arrays) nothing is
// a pedal.
bool isPedalNote(const std::vector<NoteProvenance>& provenance, std::size_t note_index) {
  if (note_index >= provenance.size())
    return false;
  const NoteProvenance& entry = provenance[note_index];
  const RuleIdMask pedal_bits =
      ruleBitMask(RuleBit::PedalCommitted) | ruleBitMask(RuleBit::PedalPreparation);
  return entry.voice_intent == VoiceIntent::PedalCarrier ||
         (entry.satisfied_rules & pedal_bits) != RuleIdMask{};
}

// A cadential six-four the plan declares is a dissonance by design: its fourth is
// judged by the composed line, which must step it down by the declared
// resolution. The decorated surface may ornament that step without un-licensing
// it, so the read is on the composed array.
struct SixFourJudgement {
  const std::vector<CadentialSixFour>& six_fours;
  const std::vector<NoteEvent>& composed;
};

// The array the fourth column reads. Ornament notes sharing a voice and an
// authored note form a group, read as that authored tone unless an auxiliary
// lasts a beat or more or is the group's last tone. Without index-parallel
// provenance the array is read as given.
struct OrnamentGroupRead {
  std::vector<NoteEvent> notes;
  std::vector<NoteProvenance> provenance;
};

OrnamentGroupRead readOrnamentGroups(const std::vector<NoteEvent>& notes,
                                     const std::vector<NoteProvenance>& provenance) {
  if (provenance.size() != notes.size())
    return {notes, provenance};
  using GroupKey = std::tuple<VoiceId, Tick, Tick, std::uint8_t>;
  struct Group {
    bool sustained_auxiliary = false;
    Tick last_start = 0;
    std::uint8_t last_pitch = 0;
    bool emitted = false;
  };
  const auto isGrouped = [&](std::size_t idx) {
    return provenance[idx].source == NoteSource::Ornament && provenance[idx].has_authored_note;
  };
  const auto keyOf = [&](std::size_t idx) {
    const NoteProvenance& entry = provenance[idx];
    return GroupKey{notes[idx].voice, entry.authored_start_tick, entry.authored_duration,
                    entry.authored_pitch};
  };
  std::map<GroupKey, Group> groups;
  for (std::size_t idx = 0; idx < notes.size(); ++idx) {
    if (!isGrouped(idx))
      continue;
    const NoteEvent& note = notes[idx];
    Group& group = groups[keyOf(idx)];
    if (note.pitch != provenance[idx].authored_pitch && note.duration >= kTicksPerBeat)
      group.sustained_auxiliary = true;
    if (note.start_tick >= group.last_start) {
      group.last_start = note.start_tick;
      group.last_pitch = note.pitch;
    }
  }
  OrnamentGroupRead read;
  read.notes.reserve(notes.size());
  read.provenance.reserve(notes.size());
  for (std::size_t idx = 0; idx < notes.size(); ++idx) {
    if (isGrouped(idx)) {
      const NoteProvenance& entry = provenance[idx];
      Group& group = groups.at(keyOf(idx));
      if (!group.sustained_auxiliary && group.last_pitch == entry.authored_pitch) {
        if (group.emitted)
          continue;
        group.emitted = true;
        NoteEvent tone = notes[idx];
        tone.start_tick = entry.authored_start_tick;
        tone.duration = entry.authored_duration;
        tone.pitch = entry.authored_pitch;
        read.notes.push_back(tone);
        read.provenance.push_back(entry);
        continue;
      }
    }
    read.notes.push_back(notes[idx]);
    read.provenance.push_back(provenance[idx]);
  }
  return read;
}

BassFourthCounts countUnresolvedBassFourths(
    const std::vector<NoteEvent>& surface,
    const std::vector<NoteProvenance>& surface_provenance = {},
    const SixFourJudgement* six_four = nullptr) {
  BassFourthCounts counts;
  if (surface.empty())
    return counts;
  const OrnamentGroupRead read = readOrnamentGroups(surface, surface_provenance);
  const std::vector<NoteEvent>& notes = read.notes;
  const std::vector<NoteProvenance>& provenance = read.provenance;
  std::optional<SoundingPitchIndex> composed_index;
  if (six_four != nullptr)
    composed_index.emplace(six_four->composed);
  // True when `voice` bears the fourth of a declared cadential six-four at `tick`
  // and the composed line steps it down by the resolution.
  const auto resolvesDeclaredSixFour = [&](VoiceId voice, Tick tick) {
    if (six_four == nullptr)
      return false;
    for (const CadentialSixFour& declared : six_four->six_fours) {
      if (declared.type != SixFourType::Cadential || tick < declared.tick ||
          tick >= declared.resolution_tick)
        continue;
      const int fourth = composed_index->pitchAt(voice, tick);
      const int resolution = composed_index->pitchAt(voice, declared.resolution_tick);
      return fourth != 0 && resolution != 0 && fourth - resolution >= 1 && fourth - resolution <= 2;
    }
    return false;
  };

  Tick end = 0;
  std::vector<VoiceId> voices;
  for (const NoteEvent& note : notes) {
    end = std::max(end, note.start_tick + note.duration);
    if (std::find(voices.begin(), voices.end(), note.voice) == voices.end())
      voices.push_back(note.voice);
  }
  const SoundingPitchIndex index(notes);
  // Each voice's notes in (start, pitch) order, and every note's place in it: the
  // neighbours a counted fourth's kind is read from.
  std::vector<std::size_t> line_order(notes.size());
  for (std::size_t idx = 0; idx < notes.size(); ++idx)
    line_order[idx] = idx;
  std::stable_sort(line_order.begin(), line_order.end(), [&](std::size_t lhs, std::size_t rhs) {
    const NoteEvent& left = notes[lhs];
    const NoteEvent& right = notes[rhs];
    if (left.voice != right.voice)
      return left.voice < right.voice;
    if (left.start_tick != right.start_tick)
      return left.start_tick < right.start_tick;
    return left.pitch < right.pitch;
  });
  std::vector<std::size_t> line_position(notes.size());
  for (std::size_t pos = 0; pos < line_order.size(); ++pos)
    line_position[line_order[pos]] = pos;
  const auto kindOf = [&](std::size_t note_index) {
    const NoteEvent& note = notes[note_index];
    const std::size_t pos = line_position[note_index];
    std::optional<int> approach;
    std::optional<int> leave;
    if (pos > 0 && notes[line_order[pos - 1]].voice == note.voice)
      approach = static_cast<int>(note.pitch) - static_cast<int>(notes[line_order[pos - 1]].pitch);
    if (pos + 1 < line_order.size() && notes[line_order[pos + 1]].voice == note.voice)
      leave = static_cast<int>(notes[line_order[pos + 1]].pitch) - static_cast<int>(note.pitch);
    return rule_helpers::classifyBassFourth(note.duration, approach, leave);
  };
  struct Sample {
    VoiceId voice;
    std::uint8_t pitch;
    std::size_t note_index;
  };
  std::vector<Sample> sounding;
  for (Tick tick = 0; tick < end; tick += kTicksPerBeat) {
    sounding.clear();
    std::uint8_t next_bass = 0;
    for (VoiceId voice : voices) {
      const std::uint8_t next_pitch = index.pitchAt(voice, tick + kTicksPerBeat);
      if (next_pitch != 0 && (next_bass == 0 || next_pitch < next_bass))
        next_bass = next_pitch;
      const std::uint8_t pitch = index.pitchAt(voice, tick);
      if (pitch != 0)
        sounding.push_back({voice, pitch, index.noteIndexAt(voice, tick)});
    }
    if (sounding.size() < 2)
      continue;
    const auto bass_iter = std::min_element(
        sounding.begin(), sounding.end(),
        [](const Sample& left, const Sample& right) { return left.pitch < right.pitch; });
    const std::uint8_t bass = bass_iter->pitch;
    const bool over_pedal = isPedalNote(provenance, bass_iter->note_index);
    for (const Sample& sample : sounding) {
      if (sample.pitch == bass)
        continue;
      ++counts.upper_samples;
      // The fourth-bearing voice must resolve directly while the bass holds.
      // A trill can do so before the next beat and return to its upper note
      // there; the repeated auxiliary does not erase the intervening resolution.
      const auto resolves = [&] {
        Tick resolution_tick = 0;
        return index.immediateDownwardResolution(sample.voice, tick, tick + kTicksPerBeat,
                                                 &resolution_tick) &&
               index.lowestPitchHolds(tick, resolution_tick, bass);
      };
      if (!rule_helpers::isUnresolvedBassFourth(sample.pitch, bass, next_bass, over_pedal,
                                                resolves))
        continue;
      const rule_helpers::BassFourthKind kind = kindOf(sample.note_index);
      if (resolvesDeclaredSixFour(sample.voice, tick))
        ++counts.six_four_exempt[static_cast<std::size_t>(kind)];
      else
        counts.count(kind);
    }
  }
  return counts;
}

// --- Counter self-check ------------------------------------------------------
//
// Without these, a bug in countPerfectMotion would make every ceiling below
// trivially satisfiable and the whole ratchet would pass while measuring
// nothing. They construct the motion by hand and assert the counter sees it.

NoteEvent makeNote(VoiceId voice, Tick start, Tick duration, std::uint8_t pitch) {
  NoteEvent note;
  note.voice = voice;
  note.start_tick = start;
  note.duration = duration;
  note.pitch = pitch;
  return note;
}

TEST(PerfectMotionCounter, ReportsARealParallelOctave) {
  // C4/C5 -> D4/D5 -> E4/E5: two octaves in a row, both voices rising.
  const std::vector<NoteEvent> notes = {
      makeNote(0, 0, 480, 72), makeNote(0, 480, 480, 74), makeNote(0, 960, 480, 76),
      makeNote(1, 0, 480, 60), makeNote(1, 480, 480, 62), makeNote(1, 960, 480, 64),
  };
  const PerfectMotionCounts counts = countPerfectMotion(notes);
  EXPECT_EQ(counts.parallel_octave, 2u);
  EXPECT_EQ(counts.parallel_fifth, 0u);
  EXPECT_EQ(counts.hidden(), 0u);
}

TEST(PerfectMotionCounter, ReportsARealParallelFifth) {
  // C4/G4 -> D4/A4: a fifth on both onsets, both voices rising by step.
  const std::vector<NoteEvent> notes = {
      makeNote(0, 0, 480, 67),
      makeNote(0, 480, 480, 69),
      makeNote(1, 0, 480, 60),
      makeNote(1, 480, 480, 62),
  };
  const PerfectMotionCounts counts = countPerfectMotion(notes);
  EXPECT_EQ(counts.parallel_fifth, 1u);
  EXPECT_EQ(counts.strict(), 1u);
}

TEST(PerfectMotionCounter, ContraryMotionIntoAnOctaveIsClean) {
  // The voices converge, so no perfect interval is approached in parallel.
  const std::vector<NoteEvent> notes = {
      makeNote(0, 0, 480, 74),
      makeNote(0, 480, 480, 72),
      makeNote(1, 0, 480, 59),
      makeNote(1, 480, 480, 60),
  };
  const PerfectMotionCounts counts = countPerfectMotion(notes);
  EXPECT_EQ(counts.strict(), 0u);
  EXPECT_EQ(counts.hidden(), 0u);
}

TEST(PerfectMotionCounter, RestBreaksTheSuccession) {
  // Octave, silence in the lower voice, then another octave a step higher.
  // The two sonorities are not consecutive motion, so nothing is reported.
  const std::vector<NoteEvent> notes = {
      makeNote(0, 0, 480, 72), makeNote(0, 480, 480, 74), makeNote(0, 960, 480, 76),
      makeNote(1, 0, 480, 60), makeNote(1, 960, 480, 64),
  };
  const PerfectMotionCounts counts = countPerfectMotion(notes);
  EXPECT_EQ(counts.strict(), 0u);
  EXPECT_EQ(counts.hidden(), 0u);
}

TEST(PerfectMotionCounter, RestBetweenTwoOnsetsBreaksTheSuccession) {
  // Both voices fall silent for a beat and re-enter together a bar later. No
  // note starts inside that silence, so an onset-only walk steps straight over
  // it and reads two octaves a bar apart as consecutive motion. The counter has
  // to ask whether the sound from the previous onset lasted until this one.
  const std::vector<NoteEvent> notes = {
      makeNote(0, 0, 480, 72),
      makeNote(0, 1440, 480, 74),
      makeNote(1, 0, 480, 60),
      makeNote(1, 1440, 480, 62),
  };
  const PerfectMotionCounts counts = countPerfectMotion(notes);
  EXPECT_EQ(counts.strict(), 0u);
  EXPECT_EQ(counts.hidden(), 0u);
}

TEST(PerfectMotionCounter, OneVoiceRestingAloneBreaksTheSuccession) {
  // The upper voice sustains across; the lower one drops out for a beat. The
  // succession is broken by either voice's silence, not only by both.
  const std::vector<NoteEvent> notes = {
      makeNote(0, 0, 1920, 72),
      makeNote(0, 1920, 480, 74),
      makeNote(1, 0, 480, 60),
      makeNote(1, 1920, 480, 62),
  };
  EXPECT_EQ(countPerfectMotion(notes).strict(), 0u);
}

TEST(PerfectMotionCounter, HiddenOctaveIsCountedApartFromStrictParallels) {
  // Both voices rise into an octave and the upper voice leaps a fourth to get
  // there, which is a hidden octave rather than a parallel one.
  const std::vector<NoteEvent> notes = {
      makeNote(0, 0, 480, 67),
      makeNote(0, 480, 480, 72),
      makeNote(1, 0, 480, 59),
      makeNote(1, 480, 480, 60),
  };
  const PerfectMotionCounts counts = countPerfectMotion(notes);
  EXPECT_EQ(counts.hidden_octave, 1u);
  EXPECT_EQ(counts.strict(), 0u);
}

TEST(PerfectMotionCounter, AntiParallelIsCountedApartFromStrictParallels) {
  // The voices leave an octave and reach an octave again by moving apart. An
  // outside reading that asks only whether a perfect class recurred calls this
  // a parallel octave; it is contrary motion, and the two belong in separate
  // columns or the octave count reads far worse than the counterpoint is.
  const std::vector<NoteEvent> notes = {
      makeNote(0, 0, 480, 72),
      makeNote(0, 480, 480, 74),
      makeNote(1, 0, 480, 60),
      makeNote(1, 480, 480, 50),
  };
  const PerfectMotionCounts counts = countPerfectMotion(notes);
  EXPECT_EQ(counts.anti_parallel, 1u);
  EXPECT_EQ(counts.strict(), 0u);
  EXPECT_EQ(counts.hidden(), 0u);
}

TEST(PerfectMotionCounter, SimilarMotionIntoAnOctaveIsNotAnAntiParallel) {
  // The counterpart: both voices rise from an octave to an octave. This is the
  // true parallel, and the anti-parallel column must stay empty for it.
  const std::vector<NoteEvent> notes = {
      makeNote(0, 0, 480, 72),
      makeNote(0, 480, 480, 74),
      makeNote(1, 0, 480, 60),
      makeNote(1, 480, 480, 62),
  };
  const PerfectMotionCounts counts = countPerfectMotion(notes);
  EXPECT_EQ(counts.parallel_octave, 1u);
  EXPECT_EQ(counts.anti_parallel, 0u);
}

TEST(PerfectMotionCounter, ObliqueMotionUnderASustainedVoiceIsClean) {
  // The upper voice holds through both onsets, so there is no similar motion
  // even though the interval is a fifth at each onset.
  const std::vector<NoteEvent> notes = {
      makeNote(0, 0, 960, 67),
      makeNote(1, 0, 480, 60),
      makeNote(1, 480, 480, 48),
  };
  EXPECT_EQ(countPerfectMotion(notes).strict(), 0u);
}

TEST(PerfectMotionCounter, DegenerateVoicingsCountNothing) {
  EXPECT_EQ(countPerfectMotion({}).strict(), 0u);
  const std::vector<NoteEvent> single_note = {makeNote(0, 0, 480, 60)};
  EXPECT_EQ(countPerfectMotion(single_note).strict(), 0u);
  // A single voice has no pair to compare, however long its line.
  const std::vector<NoteEvent> monophonic = {
      makeNote(0, 0, 480, 60),
      makeNote(0, 480, 480, 62),
      makeNote(0, 960, 480, 64),
  };
  EXPECT_EQ(countPerfectMotion(monophonic).strict(), 0u);
  EXPECT_EQ(countPerfectMotion(monophonic).hidden(), 0u);
}

TEST(BassFourthCounter, ReportsAFourthTheBassParksUnder) {
  // C3 held three beats with F4 above it, and the F stays where it is. The last
  // beat has no successor to hold into, so two of the three sound the fault.
  const std::vector<NoteEvent> notes = {
      makeNote(1, 0, 1440, 48),
      makeNote(0, 0, 1440, 65),
  };
  const BassFourthCounts counts = countUnresolvedBassFourths(notes);
  EXPECT_EQ(counts.unresolved, 2u);
  EXPECT_EQ(counts.upper_samples, 3u);
  EXPECT_EQ(counts.held, 2u);
}

TEST(BassFourthCounter, ADeclaredSixFourIsJudgedByItsComposedResolution) {
  // C3 held under F4; the shipped line turns up to G before it reaches E, the
  // composed line steps F to E on beat two.
  const std::vector<NoteEvent> composed = {
      makeNote(1, 0, 1440, 48),
      makeNote(0, 0, 480, 65),
      makeNote(0, 480, 960, 64),
  };
  const std::vector<NoteEvent> shipped = {
      makeNote(1, 0, 1440, 48),
      makeNote(0, 0, 240, 65),
      makeNote(0, 240, 240, 67),
      makeNote(0, 480, 960, 64),
  };
  EXPECT_EQ(countUnresolvedBassFourths(shipped).unresolved, 1u);

  std::vector<CadentialSixFour> declared(1);
  declared[0].tick = 0;
  declared[0].resolution_tick = 480;
  const SixFourJudgement judged{declared, composed};
  const BassFourthCounts counts = countUnresolvedBassFourths(shipped, {}, &judged);
  EXPECT_EQ(counts.unresolved, 0u);
  EXPECT_EQ(counts.sixFourExempted(), 1u);

  // A composed line that holds the fourth through the resolution is still counted.
  const std::vector<NoteEvent> held_composed = {
      makeNote(1, 0, 1440, 48),
      makeNote(0, 0, 1440, 65),
  };
  const SixFourJudgement unresolved{declared, held_composed};
  EXPECT_EQ(countUnresolvedBassFourths(shipped, {}, &unresolved).unresolved, 1u);

  // Only a Cadential six-four is judged this way.
  declared[0].type = SixFourType::Passing;
  EXPECT_EQ(countUnresolvedBassFourths(shipped, {}, &judged).unresolved, 1u);
}

TEST(BassFourthCounter, ShortFourthsAreSortedByHowTheirLineMoves) {
  // C3 held under an eighth-note F4 on beat two; only the F's neighbours change.
  const auto countsFor = [](std::uint8_t before, std::uint8_t after) {
    const std::vector<NoteEvent> notes = {
        makeNote(1, 0, 1920, 48),
        makeNote(0, 240, 240, before),
        makeNote(0, 480, 240, 65),
        makeNote(0, 720, 240, after),
    };
    return countUnresolvedBassFourths(notes);
  };
  const BassFourthCounts stepwise = countsFor(67, 67);
  EXPECT_EQ(stepwise.unresolved, 1u);
  EXPECT_EQ(stepwise.short_step, 1u);
  const BassFourthCounts leap_out = countsFor(67, 72);
  EXPECT_EQ(leap_out.unresolved, 1u);
  EXPECT_EQ(leap_out.short_leap, 1u);
  const BassFourthCounts repeated_in = countsFor(65, 67);
  EXPECT_EQ(repeated_in.unresolved, 1u);
  EXPECT_EQ(repeated_in.short_other, 1u);
  EXPECT_EQ(repeated_in.held + repeated_in.short_step + repeated_in.short_leap, 0u);
}

NoteProvenance ornamentOf(Tick start, Tick duration, std::uint8_t pitch) {
  NoteProvenance entry;
  entry.source = NoteSource::Ornament;
  entry.has_authored_note = true;
  entry.authored_start_tick = start;
  entry.authored_duration = duration;
  entry.authored_pitch = pitch;
  return entry;
}

TEST(BassFourthCounter, AnOrnamentGroupIsReadAsItsAuthoredTone) {
  // Trill from below on D4 over a held G2: the C on the beat is a fourth over
  // the bass that only the ornament sounds.
  std::vector<NoteEvent> notes = {makeNote(1, 0, 1920, 43)};
  std::vector<NoteProvenance> provenance(1);
  Tick onset = 0;
  for (const std::uint8_t pitch : std::array<std::uint8_t, 8>{72, 74, 76, 74, 76, 74, 72, 74}) {
    notes.push_back(makeNote(0, onset, 120, pitch));
    provenance.push_back(ornamentOf(0, 960, 74));
    onset += 120;
  }
  EXPECT_EQ(countUnresolvedBassFourths(notes).unresolved, 1u);
  EXPECT_EQ(countUnresolvedBassFourths(notes, provenance).unresolved, 0u);
}

TEST(BassFourthCounter, ASustainedAuxiliaryIsReadAsSounded) {
  // F4 appoggiatura held a half note over C3 before its authored E4.
  const std::vector<NoteEvent> notes = {
      makeNote(1, 0, 1920, 48),
      makeNote(0, 0, 960, 65),
      makeNote(0, 960, 960, 64),
  };
  std::vector<NoteProvenance> provenance(1);
  provenance.push_back(ornamentOf(0, 1920, 64));
  provenance.push_back(ornamentOf(0, 1920, 64));
  const BassFourthCounts counts = countUnresolvedBassFourths(notes, provenance);
  EXPECT_EQ(counts.unresolved, 1u);
  EXPECT_EQ(counts.held, 1u);
}

TEST(BassFourthCounter, ALowerNeighbourDoesNotResolveAnAuthoredFourth) {
  // Authored F4 over C3, decorated F-E-F; the E returns to the fourth.
  const std::vector<NoteEvent> notes = {
      makeNote(1, 0, 1920, 48),  makeNote(0, 0, 120, 65),   makeNote(0, 120, 120, 64),
      makeNote(0, 240, 720, 65), makeNote(0, 960, 960, 64),
  };
  std::vector<NoteProvenance> provenance(5);
  for (std::size_t idx = 1; idx <= 3; ++idx)
    provenance[idx] = ornamentOf(0, 960, 65);
  EXPECT_EQ(countUnresolvedBassFourths(notes).unresolved, 0u);
  EXPECT_EQ(countUnresolvedBassFourths(notes, provenance).unresolved, 1u);
}

TEST(BassFourthCounter, AnAppoggiaturaOnTheResolutionDelaysOnlyTheSubNotes) {
  // Cadential C6 over a held G2 resolving to B5; the resolution opens on a
  // restruck C. Read by sub-note the C holds past beat two and the declared
  // six-four exempts it; read as authored tones the C resolves on beat two.
  const std::vector<NoteEvent> composed = {
      makeNote(1, 0, 1920, 43),
      makeNote(0, 0, 480, 84),
      makeNote(0, 480, 1440, 83),
  };
  const std::vector<NoteEvent> shipped = {
      makeNote(1, 0, 1920, 43),  makeNote(0, 0, 480, 84),   makeNote(0, 480, 360, 84),
      makeNote(0, 840, 120, 83), makeNote(0, 960, 960, 83),
  };
  std::vector<NoteProvenance> provenance(5);
  for (std::size_t idx = 2; idx <= 4; ++idx)
    provenance[idx] = ornamentOf(480, 1440, 83);
  std::vector<CadentialSixFour> declared(1);
  declared[0].tick = 0;
  declared[0].resolution_tick = 480;
  const SixFourJudgement judged{declared, composed};

  const BassFourthCounts by_sub_note = countUnresolvedBassFourths(shipped, {}, &judged);
  EXPECT_EQ(by_sub_note.unresolved, 0u);
  EXPECT_EQ(by_sub_note.sixFourExempted(), 1u);
  const BassFourthCounts by_group = countUnresolvedBassFourths(shipped, provenance, &judged);
  EXPECT_EQ(by_group.unresolved, 0u);
  EXPECT_EQ(by_group.sixFourExempted(), 0u);
}

TEST(BassFourthCounter, AResolvingFourthIsLicensed) {
  // The same fourth, but the upper voice steps down to the third on beat two.
  const std::vector<NoteEvent> notes = {
      makeNote(1, 0, 960, 48),
      makeNote(0, 0, 480, 65),
      makeNote(0, 480, 480, 64),
  };
  EXPECT_EQ(countUnresolvedBassFourths(notes).unresolved, 0u);
}

TEST(BassFourthCounter, SubBeatSemitoneAndWholeToneTrillsResolveTheirFourths) {
  for (const auto& pitches :
       {std::array<std::uint8_t, 3>{65, 64, 48}, std::array<std::uint8_t, 3>{72, 70, 43}}) {
    std::vector<NoteEvent> notes = {makeNote(1, 0, 1440, pitches[2])};
    for (Tick onset = 0; onset < 960; onset += 120) {
      const std::uint8_t pitch = (onset / 120) % 2 == 0 ? pitches[0] : pitches[1];
      notes.push_back(makeNote(0, onset, 120, pitch));
    }
    notes.push_back(makeNote(0, 960, 480, pitches[1]));
    EXPECT_EQ(countUnresolvedBassFourths(notes).unresolved, 0u);
  }
}

TEST(BassFourthCounter, ResolutionWithinASampledHoldIsLicensed) {
  // Beat two samples the F sixty ticks before it resolves. The next beat is
  // another F, but each upper auxiliary has already stepped down to E.
  const std::vector<NoteEvent> notes = {
      makeNote(1, 0, 1920, 48),  makeNote(0, 0, 240, 64),    makeNote(0, 240, 300, 65),
      makeNote(0, 540, 120, 64), makeNote(0, 660, 120, 65),  makeNote(0, 780, 120, 64),
      makeNote(0, 900, 120, 65), makeNote(0, 1020, 900, 64),
  };
  EXPECT_EQ(countUnresolvedBassFourths(notes).unresolved, 0u);
}

TEST(BassFourthCounter, SamePitchReattacksStayContinuousUntilResolution) {
  const std::vector<NoteEvent> notes = {
      makeNote(1, 0, 1440, 48),  makeNote(0, 0, 120, 65),   makeNote(0, 120, 120, 65),
      makeNote(0, 240, 240, 64), makeNote(0, 480, 120, 65), makeNote(0, 600, 120, 65),
      makeNote(0, 720, 720, 64),
  };
  EXPECT_EQ(countUnresolvedBassFourths(notes).unresolved, 0u);
}

TEST(BassFourthCounter, AnIndirectReturnToTheThirdDoesNotResolveTheFourth) {
  const std::vector<NoteEvent> notes = {
      makeNote(1, 0, 1440, 48),
      makeNote(0, 0, 120, 65),
      makeNote(0, 120, 120, 67),
      makeNote(0, 240, 1200, 64),
  };
  EXPECT_EQ(countUnresolvedBassFourths(notes).unresolved, 1u);
}

TEST(BassFourthCounter, ARestBeforeTheThirdDoesNotResolveTheFourth) {
  const std::vector<NoteEvent> notes = {
      makeNote(1, 0, 1440, 48),
      makeNote(0, 0, 120, 65),
      makeNote(0, 240, 1200, 64),
  };
  EXPECT_EQ(countUnresolvedBassFourths(notes).unresolved, 1u);
}

TEST(BassFourthCounter, BassContinuityChecksEverySoundingBoundary) {
  const std::vector<NoteEvent> continuous = {
      makeNote(1, 0, 60, 48),
      makeNote(1, 60, 180, 48),
      makeNote(0, 0, 120, 65),
      makeNote(0, 120, 120, 64),
  };
  EXPECT_TRUE(SoundingPitchIndex(continuous).lowestPitchHolds(0, 120, 48));

  auto with_gap = continuous;
  with_gap[1].start_tick = 90;
  with_gap[1].duration = 150;
  EXPECT_FALSE(SoundingPitchIndex(with_gap).lowestPitchHolds(0, 120, 48));

  auto with_lower_voice = continuous;
  with_lower_voice.push_back(makeNote(2, 60, 30, 41));
  EXPECT_FALSE(SoundingPitchIndex(with_lower_voice).lowestPitchHolds(0, 120, 48));

  EXPECT_FALSE(SoundingPitchIndex({}).lowestPitchHolds(0, 120, 48));
}

TEST(BassFourthCounter, AFourthTheBassLeavesIsLicensed) {
  // The fourth stands, but the bass steps away under it: a passing vertical.
  const std::vector<NoteEvent> notes = {
      makeNote(1, 0, 480, 48),
      makeNote(1, 480, 480, 50),
      makeNote(0, 0, 960, 65),
  };
  EXPECT_EQ(countUnresolvedBassFourths(notes).unresolved, 0u);
}

TEST(BassFourthCounter, AFourthBetweenUPPERVoicesIsNotCounted) {
  // C2 in the bass, with G3 and C4 above it: the upper pair spans a fourth, and
  // over a chord-tone bass that is a consonance.
  const std::vector<NoteEvent> notes = {
      makeNote(2, 0, 960, 36),
      makeNote(1, 0, 960, 55),
      makeNote(0, 0, 960, 60),
  };
  EXPECT_EQ(countUnresolvedBassFourths(notes).unresolved, 0u);
  EXPECT_EQ(countUnresolvedBassFourths(notes).upper_samples, 4u);
}

TEST(BassFourthCounter, AFourthOverAHeldPedalIsLicensed) {
  // The parked-bass fourth of the first case, with the bass stamped as a pedal.
  const std::vector<NoteEvent> notes = {
      makeNote(1, 0, 1440, 48),
      makeNote(0, 0, 1440, 65),
  };
  std::vector<NoteProvenance> provenance(2);
  provenance[0].voice_intent = VoiceIntent::PedalCarrier;
  EXPECT_EQ(countUnresolvedBassFourths(notes, provenance).unresolved, 0u);
  provenance[0].voice_intent = VoiceIntent::HarmonicSupport;
  provenance[0].satisfied_rules = ruleBitMask(RuleBit::PedalCommitted);
  EXPECT_EQ(countUnresolvedBassFourths(notes, provenance).unresolved, 0u);
  provenance[0].satisfied_rules = RuleIdMask{};
  EXPECT_EQ(countUnresolvedBassFourths(notes, provenance).unresolved, 2u);
}

TEST(BassFourthCounter, AnotherVoiceStepDoesNotResolveTheFourth) {
  // F4 stays over the held C3 while a third voice sounds E4 on beat two: the
  // fourth-bearing voice does not move, so it is still unresolved.
  const std::vector<NoteEvent> notes = {
      makeNote(2, 0, 960, 48),
      makeNote(0, 0, 960, 65),
      makeNote(1, 480, 480, 64),
  };
  EXPECT_EQ(countUnresolvedBassFourths(notes).unresolved, 1u);
}

TEST(BassFourthCounter, DegenerateVoicingsCountNothing) {
  EXPECT_EQ(countUnresolvedBassFourths({}).unresolved, 0u);
  const std::vector<NoteEvent> single_note = {makeNote(0, 0, 480, 60)};
  EXPECT_EQ(countUnresolvedBassFourths(single_note).upper_samples, 0u);
}

// --- Shipped-output sweep ----------------------------------------------------

// Major and minor are different music -- the minor material has its own
// subjects, its own leading tone and its own final chord -- so both are swept
// against every seed rather than interleaved across them. Tying the mode to the
// seed's parity halves the grid and leaves each seed measured in one mode only,
// which is a regression surface no ceiling can describe.
constexpr std::uint32_t kSeedCount = 8;

struct FormCeiling {
  FormType form;
  std::size_t pin_structural_strict;  // parallel fifths + octaves before decoration
  std::size_t pin_strict;             // the same two classes on the array that ships
  std::size_t pin_hidden;             // hidden fifths + hidden octaves, shipped
  std::size_t pin_battuta;            // contrary-motion octave arrivals by downward leap
  std::size_t pin_anti;               // a perfect class left and reached again in contrary motion
  // The worst single configuration of the sweep, per shipped column. A sum
  // cannot separate a fault population that was REMOVED from one that merely
  // MOVED: redistributing findings across cells leaves the total wherever it
  // was, and so does removing some from one cell while another gains the same
  // number. A worst case does not survive removal, so the two statistics
  // together say which happened. One accumulator, not a second instrument.
  std::size_t pin_cell_strict;
  std::size_t pin_cell_hidden;
  std::size_t pin_cell_battuta;
  std::size_t pin_cell_anti;
  // The pair successions the sweep examines.
  // Every column above is a numerator over this. A change that lowers a fault
  // count by writing less music lowers this with it, and a fault count read
  // alone cannot tell that from a repair -- a rate and a count can even move in
  // opposite directions, since one has a denominator and the other does not.
  // Lowering it is a deliberate statement that the form now has less
  // counterpoint in it.
  std::size_t pin_successions;
  // Fourths above the bass the bass then parks under, on the beat grid. The
  // columns above are all motions between two onsets; this one is a vertical,
  // and no amount of clean motion says anything about it. Its own denominator
  // is the beat samples of a voice sounding above the lowest one, which moves
  // with pin_successions closely enough that the floor above guards both. Pinned
  // per kind of upper note, since the kinds sit at different distances from the
  // literature and a single sum lets one trade for another unseen.
  BassFourthPins pin_bass_fourth;
};

// Per-form ceilings on perfect-motion events found across the whole
// character x mode x seed sweep.
//
// The mode axis is half the product and is not optional here: minor draws on its
// own subjects, resolves its own leading tone and closes on its own final chord,
// so a ceiling measured over the major surface alone describes half of what
// ships and leaves the other half free to regress silently. It is swept as a
// full product against the seeds rather than interleaved across them, because
// interleaving measures each seed in one mode only and calls the result both.
//
// The two strict columns are the same two rules read on the two surfaces the
// piece has. Where they differ, decoration is standing between the structural
// tones: the ornamented array has onsets between them, so the pair is no longer
// consecutive and the counter no longer reads it. That is a real difference in
// what the product ships and a real difference in what its gate sees, but it is
// not the form builder writing better counterpoint, which is why the structural
// column is pinned separately and is the one that may never be closed by
// decoration.
//
// Fourth totals require contiguous, direct resolution by the next beat,
// including trill subdivisions. Indirect returns and rests do not qualify.
// Carrier event coverage is checked independently of the motion sample count:
// ornament eligibility can change the number of sounding decorative attacks.
//
// RATCHET: every column is pinned EXACTLY to the count measured from current
// output. The sweep is fully deterministic (fixed seeds, characters, keys and
// bar counts), so there is no run-to-run noise for a margin to absorb. What the
// test enforces is change detection: any move in any column, either way, fails
// until it is re-pinned. The direction is a review rule the test cannot see,
// since it holds only the current value: a fault column is re-pinned higher, or
// the succession count lower, only with the cause recorded on that row -- a
// trade under the exception below, or a change of measurement. A rise with
// neither is a regression, and the fix belongs in the form builder's material
// derivation. A form that reaches 0 stays pinned at 0.
//
// The grid and the two arrays are part of the measurement, not incidental to
// it: a count taken over a different seed range, a different mode axis or a
// different point in the pipeline is a different quantity and cannot be
// compared with these or pinned in their place.
//
// ONE EXCEPTION, and it is narrow. A guard that is band-pinned against an
// immutable voice sometimes has no candidate left that is free of every perfect
// approach, and can then only choose WHICH of the four columns it commits to.
// Such a change may raise one ceiling while lowering another, but only under
// both of these conditions:
//
//   1. The fault being REMOVED is one this generator commits close to or beyond
//      what the reference corpus of Bach's own writing does, and the fault being
//      ACCEPTED is one the corpus commits far more freely than this generator.
//   2. The trade is recorded, per form, in the row comment below, with the
//      measured counts -- a raise with no named trade is a regression.
//
// The counts here are raw, but the authority is the corpus envelope: a rate
// already deep inside it has room the ear does not miss, while a rate at its
// edge does not. That is why a parallel octave -- heard as one voice vanishing,
// and the rarest of the four in the corpus -- is never an acceptable payment,
// in any quantity, for any of the others.
//
// The anti-parallel column exists because it is the class an outside reading
// pools with the true parallel: a predicate that asks only whether a perfect
// class recurred counts both, and the octave figure it prints then reads an
// order of magnitude worse than the counterpoint it describes. Kept in its own
// column, it is measurable on its own terms -- a milder fault than a parallel,
// firmer than a battuta, and one the guards deliberately step onto rather than
// ship a parallel.
//
// cello_prelude is monophonic, so it has no voice pair and is pinned at 0
// permanently.
//
// Row order, since ten bare numbers do not read on their own:
//   form,
//   structural strict, then the sweep totals: strict, hidden, battuta, anti,
//   then the worst single configuration: strict, hidden, battuta, anti,
//   then the succession count -- the only number here re-pinned lower only with a cause,
//   then the unresolved bass fourths.
//
// The succession counts read a closing trill that its line steps down into as opening from above,
// six strokes to a half note.
constexpr std::array<FormCeiling, 10> kFormCeilings = {{
    // The stretto lays two verbatim theme statements against each other, so its
    // canon configuration is the one choice in this form that decides a parallel
    // outright, and it is made while the whole overlap is still readable: a
    // configuration that sounds a true parallel is refused even when it is the
    // only quiet one on offer, because the dissonance is a matter of degree and
    // the parallel is the prohibition. The coda's cadence voicing is written
    // into the tone registry like any other figuration, so the seam handing the
    // wave over to it reads as a hand-over rather than as a rest. And the
    // bar-head escape ranks a sustain-window clash below the parallel instead of
    // vetoing on it, since against a theme walking in seconds the escape
    // vocabulary is regularly clash-free nowhere.
    //
    // Both strict columns are zero and the residue is hidden and contrary
    // motion. That direction is the only payable one: in the reference corpus
    // the similar-motion parallel is the rarest thing measured -- across the
    // three-voice works its octave rate is zero at every percentile including
    // the maximum, and its fifth rate is zero through the ninety-fifth -- while
    // hidden perfects are written freely in exactly this texture. There is no
    // quantity of true parallel that buys anything back.
    // The battuta column is the one the countersubject builder now reads at the
    // grain it ships at. That builder scores one anchor per source note and then
    // realizes a beat as four sixteenths, so the tone preceding an anchor in the
    // output is often one the scoring never saw: an arpeggio returning from its
    // fifth can leap into an octave that the anchor it came from approached by
    // step. Judging the emitted tone instead closes that gap here and in every
    // form that shares the builder, and it moves the worst cell rather than only
    // the total -- which is what says the arrivals removed were the reachable
    // ones and not just the plentiful ones. The repair ranks and never pools:
    // a candidate sounding a true parallel is refused whatever else it is clean
    // of, and when nothing clears both the parallel-free tone stands and keeps
    // its battuta. The hidden column pays a little for it, in the direction
    // already argued above.
    // The contrary column is the shared beat-anchor selector's. That selector
    // ranks its candidates by what each one sounds against the voices already
    // moving, and the one motion it could not see was a perfect interval
    // repeated by contrary motion -- so a tone answering a rising line by
    // leaping down onto the octave it had just left scored as fully clean. The
    // tier that sees the class ranks it at every beat anchor, but what an anchor
    // will PAY to avoid one depends on where it falls: a bar head, held to the
    // chord, will leave the chord for it; a beat inside the bar, where the whole
    // scale is admissible, only reorders among tones it already had. The tier
    // sits BELOW the battuta
    // rather than above it, which is that selector's one inversion of "the
    // harsher-sounding fault is the worse one": measured as overshoot scaled by
    // the spread each class occupies in the reference corpus, the contrary
    // repeat costs several times what the battuta does, because the works
    // themselves write it far more sparingly.
    // It also sits below the selector's parallel-free escape, and that is what
    // makes it reach anything at all here. A bar head offers three chord pitch
    // classes and a sounding theme tone routinely leaves exactly one of them
    // consonant, so above the escape the tier would return the contrary arrival
    // every time it was the consonant one; below it the anchor takes a diatonic
    // tone that brushes the theme instead. Inside the bar the order is reversed:
    // there the escape would be paid for a fault that only arises once the chord
    // is spent, and an anchor is the register the bars after it start from, so
    // the tier ranks but never displaces off the chord. This column is what that
    // buys, and the battuta and hidden columns beside it are what it costs.
    //
    // The seam that hands a figuration span over to whatever follows it is
    // relieved by its own pass, and that pass reads the same ranking. It used to
    // fire on the true parallel alone, so a span could close by answering the
    // voice beside it with the perfect interval they had just left, reached the
    // other way round, and nothing downstream looked at the handover again. The
    // two classes are ranked there rather than pooled, which is what lets a
    // parallel seam still be relieved onto a contrary arrival -- strictly better
    // than what it replaces -- while a contrary seam may only be relieved onto a
    // tone free of both.
    // The succession floor sits below where it once did because the ornament
    // pass no longer decorates a subject statement, and every fault column above
    // it held at the value it had while those notes were still there. The notes
    // that left carried no perfect motion at all: they were surface. Removing
    // notes cannot invent a pitch, so the only way a column can rise afterwards
    // is by making two skeleton tones adjacent that an ornament had been sitting
    // between -- an unmasking, not a new fault, which is why the floor and the
    // columns have to be read together rather than either one alone.
    //
    // The chord this form's accompaniment is anchored on grew a fourth tone. A
    // bar acting as the dominant of the bar after it is spelled with its seventh,
    // and the anchor selector may take that tone and no longer reads the tritone
    // it makes with the third as a clash to be avoided. The contrary column is
    // where that shows: a bar head offering four pitch classes instead of three
    // far less often finds its consonant set collapsed to the one tone the line
    // just left, which is the condition that produced those arrivals. The battuta
    // column is unmoved and one cell of it gains a single arrival; against the
    // reference corpus, which prices a contrary arrival at several times a
    // battuta, that is the cheap end of the trade. The floor drops by a handful
    // of successions where a changed anchor lets a tone be sustained rather than
    // restruck.
    //
    // The ornament pass now suppresses an expansion whose transitions arrive on
    // a perfect interval by contrary motion, not similar motion alone. An
    // expansion that opens on the upper neighbour replaces the arrival tone the
    // builder chose, so the leap into it belongs to the ornament and the two
    // contrary classes are as much its doing as the similar one. Both of those
    // columns fall here, and the worst cell falls with them; the floor drops
    // because a suppressed expansion is notes that are no longer there. Nothing
    // rises, which is the shape a suppression should have: it can only remove
    // tones, and the only way it could add a fault is by making two skeleton
    // tones adjacent that an ornament had been sitting between.
    //
    // The bass now ranks tones that leave a fourth above it below those that do
    // not. Three columns rise for it -- thirteen hidden approaches, three
    // contrary repeats, one battuta and one worst battuta cell -- and this is the
    // first column that says what they buy: the same sweep run through the CLI
    // drops from 1142 unresolved second inversions to 188. The perfect approach
    // classes here are motions the ear follows and forgets; the fourth is a
    // vertical it sits inside for as long as the bass holds, which is why the
    // trade goes this way at seventeen faults gained against nine hundred lost.
    // The free lines inside a stated key area are now spelled in that key rather
    // than always in the home one, so the episode figuration, the Fortspinnung
    // sequences and the countersubject carry the accidentals the area names. A
    // line that changes a tone changes where it meets the other voices, so the
    // approach columns move; the cardinal ones do not, and neither does the
    // reference-corpus reading -- this form's counterpoint profile sits at zero
    // excess before and after. The bend is refused wherever it would worsen the
    // perfect-motion class at either end of the tone, so what remains here is
    // the residue of pairs that guard cannot see: two accompanying lines that
    // were each chosen against the home spelling of the other.
    //
    // The floor falls by a few dozen successions because a re-spelled tone
    // sometimes lands on the pitch its neighbour already sounds, and a repeat
    // is one onset where there were two.
    //
    // Two returns are now stated differently from the material they return to.
    // A returning episode spins the next four-note limb of the subject instead
    // of the opening one, and the final entry states the head in augmentation
    // rather than replaying the exposition's first bars note for note. The
    // floor drops by about a thousand successions, and that fall is the
    // augmentation itself: doubled note values are half as many onsets, so the
    // coda offers fewer pairs to examine. Battuta and the unresolved fourths
    // fall well past what that loss accounts for -- a fresh limb opens each
    // episode on a different chord tone, so the sequences stop arriving at the
    // same approach four times over. Hidden approaches and the worst hidden
    // cell rise: a subject tone held twice as long sits across more of the
    // accompaniment's motion beneath it, and every one of those crossings is a
    // new pair. The cardinal columns stay at zero and the rate stays an order
    // of magnitude under the reference corpus, which is what makes the weightier
    // close worth its approaches.
    //
    // The exposition now accumulates its voices: a voice that has not yet
    // stated the subject does not sound, so the third voice's four bars of free
    // figuration under the answer are gone. The floor falls by those bars. What
    // that filler was doing is visible in the columns it took with it -- the
    // contrary repeat drops by nearly half and battuta by a tenth, because the
    // voice that formed them was one the exposition should never have had.
    //
    // It also uncovered something the filler had been hiding. With nothing
    // under it, the answer becomes the lowest sounding voice, and the fourths
    // the countersubject leaves above it stop being fourths between upper
    // voices and become second inversions. The countersubject derivation is now
    // told when its source is the lowest voice and ranks that fourth below a
    // consonance, which takes the column past where it stood before the
    // exposition rule at the price of six hidden approaches.
    //
    // The development's episodes now thin to the outer pair: the middle voice
    // rests through one and returns with the next entry, and the bass walks in
    // eighths where it does. This is the one change on this row that lowers the
    // succession floor deliberately, and the statement it makes is the intended
    // one -- the form does have less counterpoint sounding at once, because it
    // was sounding more than the music it is modelled on. Among the three-voice
    // fugues in the reference corpus the full complement sounds about half the
    // time and the middle voice is silent for roughly a third of the piece;
    // this generator sounded all three for four fifths of it and never rested a
    // voice after its entry, so a large share of the pairs the floor counted
    // were pairs the form should not have been writing. Every fault column
    // falls by more than the floor does -- hidden approaches by more than a
    // third, battuta by a third, the contrary repeat by half against a floor
    // that gives up under a third -- so each of these rates improves rather
    // than a count merely following its denominator down.
    //
    // The second inversions are the column that had to be worked for. With the
    // middle voice gone the bass chooses against the Fortspinnung alone, and
    // with one fewer line to answer it settled: it held a pitch across the beat
    // under a fourth that then had nowhere to go, which is the parked bass this
    // column counts, and the count rose even though the samples fell. A bass
    // that walks in eighths through a thinned episode does not park, and the
    // column ends a tenth below where the middle voice had been hiding it.
    //
    // The episodes no longer thin the same way every time. Two of them rest the
    // middle voice and the third rests the bass, leaving the upper pair alone
    // over an implied harmony. Measured after every voice has entered, the
    // reference three-voice fugues keep their bass silent for about a tenth of
    // the piece, where this form's bass had not stopped once after its entry;
    // one bass-rest episode to every two middle-rest ones puts it at a ninth.
    // Nothing is removed for it -- the reduction
    // swaps which voice sounds rather than taking one away -- and because the
    // lower line of whichever pair sounds moves at twice the rate it would
    // carry under a three-voice texture, the floor rises instead of falling.
    // The fourths come down by ten with it: the line covering the bass function
    // is running in sixteenths, so it never parks for one to stand over.
    //
    // A beat of the countersubject realized as four sixteenths used to walk
    // toward the next anchor and reflect off it, so wherever that anchor stood
    // a step away -- which for a stepwise counter-line is most beats -- the
    // beat came out as a-b-a-b. Nearly half of every note the countersubject
    // sounded lay inside a two-pitch shake of four notes or longer, against a
    // reference three-voice fugue that keeps a whole voice under a sixth of
    // its notes there and states its own subjects and answers with none at
    // all. A beat with no room to run now takes the neighbour on the far side
    // from the next anchor and steps back into it, and the share falls to a
    // seventh. Every other filling measured worse where it matters most: a
    // beat of leaps, or one that crosses back over its own tone, reaches
    // perfect intervals by contrary motion and multiplies the contrary repeat
    // several times over. This one leaves that column alone, and the hidden,
    // battuta and second-inversion columns all fall beside it.
    //
    // The episode's spun sixteenth figure walks down to its floor, and where
    // the descent left it slack it used to spend that slack on alternate up
    // and down steps -- which returns the line to the tone before last on
    // every other note, so the wider the slack the longer the two-pitch shake
    // ran, once per stride for the length of the episode. The slack is now one
    // contiguous rise before the fall, an arch, and the share of the
    // Fortspinnung's notes lying inside a shake falls from over four tenths to
    // under a sixth. Hidden approaches fall by more than a quarter with the
    // worst hidden cell, battuta falls, and the second inversions rise by ten:
    // an arch reaches a step higher than the zigzag did, so it meets the
    // voices under it in places the flatter figure never went. Counting the
    // fourths over a held bass directly shows the population itself barely
    // moves -- the figure is not manufacturing them, it is standing on more of
    // the ones the form already had.
    //
    // The figuration wave escapes a parallel, and a harsh clash, by reversing
    // its step, and that is how it arrives at a shake of its own: turn round on
    // every other note and the line states two pitches and nothing else. The
    // reversed step now gives up its place to the third-skip whenever it would
    // put a fourth note on a two-pitch alternation -- at the SAME acceptance
    // level, so this reorders two candidates the escape already held equal and
    // never buys the change with a worse approach. Where holding it back leaves
    // the escape empty the reversal is taken anyway: the shake is a preference
    // and the perfect-motion prohibition is not.
    //
    // Hidden approaches are RAISED by four and that is the price. A skip
    // reaches a tone the step did not, and against a voice moving with it that
    // is one more approach to a perfect interval; the same trade at length adds
    // seventeen. What comes back is larger in every other column: the battuta
    // falls by two, the fourths over a held bass by four, the floor RISES by
    // seventy-two, and the figuration line's worst shake share drops from four
    // hundredths above the share the reference corpus writes at that line
    // length to seven hundredths below it.
    //
    // The pedal takes the running figure. It had never taken one: across the
    // reference organ fugues that write a pedal part, thirteen of fifteen let
    // theirs run at the piece's fastest value and the middle one spends better
    // than a third of its notes there, while this bass spent none of its own on
    // it and the two upper voices split every fast note in the piece between
    // them. The bass under a two-voice episode now alternates its subdivision
    // tier across episodes, which is what the middle voice already does under a
    // full texture, so the pedal carries the figure through half of them and its
    // walking support through the other half. Its share of the piece's fastest
    // notes rises from nothing to about an eighth against a tenth in the
    // reference, and the share of its own notes lying on that value to about a
    // third, which is where the reference median sits.
    //
    // Nothing on this row pays for it. Every fault column holds exactly and only
    // the floor moves, rising by fourteen hundred.
    // Minor 6th/7th spelled under the plan's chord (spellScale) puts the leading
    // tone in the countersubject and figuration: hidden 35 -> 15, but battuta
    // 36 -> 40 and fourths over a held bass 146 -> 164.
    // Pedal and climax stretto at the natural length, answer-interval restatement,
    // minor v under the v station: hidden 15 -> 19, battuta 40 -> 61, anti 2 -> 6,
    // fourths 164 -> 352 (the 6/4 over the pedal), floor 56200 -> 52539.
    // Cadential trill on the real landing tone: its upper auxiliary is a fourth over the
    // held dominant on the beat grid, fourths 352 -> 502, anti 6 -> 4. The climax window
    // moved onto the registration peak: battuta 61 -> 62 (one cell).
    // Fourths over a held pedal exempt, resolution read on the fourth's own voice: 502 -> 273
    // (229 pedal-exempt, 48 of them an ornament's upper tone).
    // Pedal line plays fewer notes and the exposition approach no longer overwrites the
    // exposition: successions 55637 -> 56051, battuta 59 -> 58, anti 4 -> 8, fourths 175 -> 172.
    // Placed in the seed's rotated key instead of C, a change of measurement: hidden 18 -> 26.
    // Entries on the corpus 8-10 bar schedule at every length, a closing entry, the inverted
    // entry tied to the alto's station: hidden 26 -> 21, battuta 58 -> 42, anti 8 -> 6,
    // successions 56051 -> 51624, fourths 172 -> 184.
    // The wave's oscillation escape takes no tone with a worse perfect-motion fault than staying:
    // battuta 42 -> 41, anti 6 -> 2, successions 51624 -> 51630.
    // A cadential six-four trill holds the fourth, then steps off it: successions 51630 -> 51390.
    // Figuration lines and seams relieved by the shared perfect-motion rank, never arriving
    // contrary on their perfect class, never leaving a fourth over a held bass: hidden 21 -> 20,
    // battuta 41 -> 26, anti 2 -> 0, worst-cell battuta 3 -> 2, anti 1 -> 0, fourths 184 -> 178,
    // successions 51390 -> 51369.
    // A declared cadential six-four is judged by its composed resolution: held 152 -> 88
    // (64 exempt).
    // Ornament groups read as their authored tone: fourths 114 -> 111.
    // An ornament that brings a perfect-motion fault or a cross relation yields to its written
    // tone: successions 51369 -> 51365.
    // Hosting episodes chain two prepared suspensions through a stride of their sequence:
    // successions 51365 -> 51179.
    // Figuration takes delayed resolutions, one tone held over a strong beat:
    // hidden 20 -> 19, fourths 111 -> 110, successions 51179 -> 51273.
    // A line's last tone before a rest of two bars or less answers for its next onset too:
    // hidden 19 -> 17, successions 51273 -> 51266.
    // A turn keeps its auxiliaries off a tritone with the bass:
    // successions 51266 -> 51142.
    // A seventh in the bass is prepared, steps down or gives way to another tone:
    // fourths held 86 -> 82.
    // A middle entry no octave fits takes the nearer one, and a line that stops moves off a
    // fourth over the bass where it can:
    // hidden 17 -> 16, fourths held 82 -> 68, successions 51142 -> 51157.
    // An ornament is not left on a dissonance a new bass brings:
    // successions 51157 -> 51160.
    // A trill reached by a seventh or a chromatic step opens on its written tone:
    // successions 51160 -> 51148.
    // A figuration's bar head that would strike no chord takes a clean scale tone:
    // short steps 14 -> 12, successions 51148 -> 51112. One count rises, fourths held 68 -> 70:
    // noble and severe A flat major, 44 bars, seed 8, bar 25, where the moved bass steps down
    // under a held tone and is then suspended.
    // A slide opens no fourth over a bass struck with it:
    // successions 51112 -> 51100.
    // A bar outside the compass is placed by the lines beside it, not by the bar alone:
    // hidden 16 -> 13.
    // The answer states its harmony in its own key, and the countersubject is settled against the
    // statement it goes with:
    // fourths held 70 -> 71, successions 51100 -> 51173.
    // In minor the countersubject brings its leading tones to their tonic, and the figuration
    // beside it follows:
    // fourths held 71 -> 67, successions 51173 -> 51149.
    // The rows over every length bind; this grid holds few subjects.
    {FormType::Fugue, 0, 0, 13, 26, 0, 0, 2, 2, 0, 51149, {67, 12, 5, 5}},
    // The fugue half is assembled by the same section builder as the bare fugue,
    // so every closure above holds here unchanged. The prelude half writes its
    // two voices through the same parallel-aware wave: its bass support tone is
    // read against the running voices at the grain they actually move at rather
    // than a bar back and ranks a hidden perfect below a true one, and its
    // figuration leaves the chord for a free diatonic tone at bar heads where no
    // chord tone is playable at all.
    // Its battuta column carries the canonical countersubject's own arrivals:
    // the exposition derives that line twice and keeps the battuta-avoiding
    // derivation whenever the avoiding line still restates over the third
    // entry, so the arrivals that survive are the ones a restatable line cannot
    // trade away. What is left after the realization-time repair described on
    // the fugue row is that residue and little else.
    // Its prelude half is figuration over a moving bass throughout, so nearly
    // every one of its onsets is chosen against two lines that are both moving
    // and the beat anchor's contrary tier reaches most of them -- this is the
    // form where extending that tier past the bar head does the most work, and
    // it is also the form that pays the most for it. The contrary column falls
    // by nearly half and the hidden column rises by most of what it sheds; the
    // trade is worth taking because the reference corpus prices a contrary
    // arrival at several times a hidden one, writing the first far more
    // sparingly than the second in the same texture.
    // Its own contrary column is what the seam pass empties almost entirely: the
    // form's remaining arrivals were one shape repeated across the sweep, the
    // last figuration bar before the closing cadence handing over to it, and the
    // cadence tones themselves cannot move -- each voice's band holds exactly one
    // dominant, so the approach is the only end with a choice. The battuta and
    // hidden columns take what it sheds, and the succession floor drops a little
    // because a relieved tail sometimes lands where the next tone can be
    // sustained rather than restruck.
    // Its floor drops for the same reason as the fugue row's, and like that row
    // every fault column is unmoved: the exposition's subject and answer are the
    // densest ornament sites in the form, and none of what they carried was
    // counterpoint.
    //
    // Both halves take the dominant seventh described on the fugue row, and the
    // prelude half takes it on its own repeating pattern, where no related-key
    // approach has to be held back to a triad. Here the trade runs the other way
    // from the fugue's: the hidden column falls by nearly half and the battuta
    // column takes most of what it sheds. That is payable in the same terms --
    // the corpus writes a battuta more freely than a hidden perfect, so a rise
    // in the cheaper class against a fall in the dearer one is a net gain -- and
    // it is the prelude's thin two-voice texture that makes it happen: with only
    // one line to answer, an anchor stepping off a hidden approach has few places
    // to land that are not the octave below.
    //
    // The ornament suppression described on the fugue row reaches both halves.
    // Here it takes only the battuta column and the floor: this form's contrary
    // arrivals are already down to the residue the seam pass leaves, and none of
    // that residue is an ornament's doing.
    //
    // The bass ranking against the fourth costs this row seven hidden approaches
    // and returns thirty of the battuta arrivals plus 284 second inversions
    // across the CLI sweep. Its bass-fourth column ends at the lowest rate of any
    // form here, which is what a fugue whose bass is free to move should look
    // like.
    // Same spelling change as the fugue above, and this form absorbs it almost
    // entirely: every perfect-motion column holds. Only the bass fourth and the
    // floor move, and both for the same reason -- a bass tone re-spelled for the
    // area it sounds in resolves its fourth one step later, or lands on the
    // pitch it already sounded and stops being a second onset.
    //
    // The episode and coda devices from the fugue row reach this form's fugue
    // half too, and here they only give: hidden falls by a fifth, battuta by a
    // quarter, the fourths with them. The one column that rises is the worst
    // hidden cell, which is the augmented final entry concentrated into the one
    // configuration whose coda is longest -- the total fell while its worst cell
    // rose, so the approaches did not multiply, they gathered. The floor drops
    // with the doubled note values, as on the fugue.
    //
    // The exposition rule and the bass-aware countersubject reach this form's
    // fugue half unchanged. Hidden falls by a third and the fourths by nearly a
    // quarter of what they were before the exposition was corrected at all: a
    // form whose fugue half is short spends proportionally more of itself in
    // the exposition, so a rule that only touches the exposition shows up here
    // most. The contrary repeat is the one column that rises, by two, and it is
    // the same trade the fugue row pays -- a countersubject kept off the fourth
    // sometimes reaches its tone from the other side.
    //
    // The countersubject's neighbour-turn beat reaches this form's fugue half
    // too: battuta and the contrary repeat both fall, and the one second
    // inversion it adds is a beat that now closes a step under the anchor it
    // hands to instead of on the tone it started from.
    //
    // The arched Spielfigur reaches this form's fugue half as well, and here
    // it is bought rather than free: battuta rises by five and the second
    // inversions by twelve against an unmoved hidden column. This half is
    // twenty bars against the fugue's forty-four, so its episodes carry a
    // larger share of the piece and the figure's wider reach is felt across
    // more of it.
    // Leading-tone spelling over the minor dominant: hidden 12 -> 8, fourths
    // 66 -> 59; battuta 35 -> 45 (worst cell 2 -> 3), floor 31903 -> 31834.
    // A 20-bar fugue half now states a middle entry and its stretto: hidden
    // 8 -> 11, floor 31834 -> 28670; battuta 45 -> 25, anti 3 -> 0, fourths 59 -> 54.
    // Cadential trill on the real landing tone: its upper auxiliary is a fourth over the
    // held dominant on the beat grid, fourths 54 -> 219.
    // Shared fugue builder changes: successions 31500 -> 32088, battuta 25 -> 22, anti 0 -> 3
    // (worst cell 0 -> 1), fourths 110 -> 96. Placed in the seed's rotated key instead of C,
    // a change of measurement: hidden 11 -> 17 (worst cell 1 -> 3).
    // The wave's oscillation escape takes no tone with a worse perfect-motion fault than staying:
    // anti 3 -> 0 (worst cell 1 -> 0); lines re-drawn after a refused escape hold faults the old
    // walk left: hidden 17 -> 21, battuta 22 -> 27, successions 32088 -> 32112.
    // A cadential six-four trill holds the fourth, then steps off it: successions 32112 -> 31968.
    // Figuration lines and seams relieved by the shared perfect-motion rank, never arriving
    // contrary on their perfect class, never leaving a fourth over a held bass: hidden 21 -> 18,
    // battuta 27 -> 12.
    // A declared cadential six-four is judged by its composed resolution: held 88 -> 24
    // (64 exempt).
    // The final tonic sits on the lower C, so the compass shift no longer drops two body bass
    // bars an octave and a composed battuta sounds: hidden 18 -> 16, battuta 12 -> 13.
    // Ornament groups read as their authored tone: fourths 32 -> 37.
    // An ornament that brings a perfect-motion fault or a cross relation yields to its written
    // tone: successions 31968 -> 31942.
    // Figuration takes delayed resolutions, one tone held over a strong beat:
    // successions 31942 -> 32032.
    // A bar outside the compass is placed by the lines beside it, not by the bar alone:
    // hidden 16 -> 11, at most 1 in a cell where it was 3.
    // The answer states its harmony in its own key, and the countersubject is settled against the
    // statement it goes with:
    // fourths held 29 -> 31, short steps 4 -> 8, by leap 4 -> 9, successions 32032 -> 32141.
    // In minor the countersubject brings its leading tones to their tonic, and the figuration
    // beside it follows:
    // fourths held 31 -> 27.
    // The rows over every length bind; this grid holds few subjects.
    {FormType::PreludeAndFugue, 0, 0, 11, 13, 0, 0, 1, 2, 0, 32141, {27, 8, 9, 0}},
    // Its hidden column is the one with room, and with a denominator in the row
    // that can be said as a rate rather than as a ratio to some other form. Both
    // operands are the columns below rather than figures restated here: a
    // measurement copied into prose beside the table it came from is one nothing
    // re-reads. A trade into hidden is payable; a trade into either true class is
    // not, at any distance, and neither survives here. The pedal is the voice
    // that pays -- written last against two settled manuals, once it ranks a
    // hidden perfect below a true one it steps onto the hidden approach rather
    // than keep the parallel it began with.
    //
    // That pedal ranks the battuta ABOVE the hidden perfect, inverting for this
    // one voice the order the rest of the product uses, and the hidden ceiling
    // here is deliberately loosened for it. Its band spans a thirteenth and a
    // triad puts three tones in it, so the guard is choosing between faults far
    // more often than it is finding a clean tone, which makes the order it
    // chooses by the thing that decides this form's profile. The reference
    // corpus does not settle which way the two should sit: measured across every
    // character, mode and seed, the sign of the comparison changes with which
    // stratum of the same repertoire is read, so the order stands on the ranking
    // argument rather than a measurement. Where the pedal was not making the
    // trade the output is byte-identical, so the loosening buys the arrivals and
    // nothing else.
    //
    // The contrary repeat -- leaving a perfect interval and reaching the same
    // one again the other way round -- is the one class the corpus is not
    // divided about, and the pedal ranks it at the bottom of what it will pay
    // rather than the first thing it reaches for. It is the last thing the ladder
    // spends, so the column reads two across the whole sweep and one in the
    // worst configuration.
    //
    // The other two then fall together, because the pedal stopped being boxed.
    // Its escape had only the bar's three chord tones to offer and the band
    // holds every octave of each, so when they were all faulty the guard was out
    // of chord rather than out of judgement -- and at about one such onset in
    // six a diatonic tone between them would have been clean. It may now take
    // one, held only to a fifth at either end so that a borrowed tone is walked
    // to and walked away from rather than jumped at.
    //
    // It is NOT held to consonance against the manuals. That condition was what
    // bound this row: the onsets where the chord is spent are the same onsets
    // where a manual sounds across the beat, so the tone that would have been
    // clean is usually the one that brushes it, and requiring consonance kept
    // nearly the whole column. Dropping it halves the column and takes the worst
    // configuration down with it. The trade was measured on the axis it moves --
    // the share of beat onsets carrying a sounding second, seventh or tritone --
    // and this voice runs at half the rate of the sparest three-voice organ work
    // in the reference corpus with the condition dropped, well inside the ceiling
    // the form's own vertical test holds it to. The perfect approach is the fault
    // the corpus is strict about; the passing second is one it writes constantly
    // in the same texture.
    //
    // Both manual voices now zigzag through four chord tones instead of three on
    // a bar acting as the dominant of the bar after it, the seventh being offered
    // on the accented beats alone. Every fault column falls, and the floor RISES
    // -- the only row here where it does. Both follow from the same fact: a
    // fourth tone in the set puts the next anchor a smaller interval away, so the
    // guard finds a clean rung more often and the line restrikes where it used to
    // sustain across a wider skip.
    //
    // The pedal now walks the bar instead of marking its chord, and the whole row
    // moves with it. It reaches down to the pedalboard's own low C rather than
    // stopping a fourth above: with the roots sitting near the bottom of a
    // thirteenth almost every tone the guard could offer approached them from
    // ABOVE, so the arrival was similar motion whenever the manuals descended,
    // which is where this voice spent its hidden perfects. An octave of room
    // underneath is what lets it arrive from below. Two conditions follow from
    // the walk itself: the connecting eighth is optional, so it is held to the
    // plain quarter it replaces and judged over both of its motions rather than
    // only the one into it; and a repair that would reach past an octave has
    // stopped repairing the line and started replacing it, so the band's new
    // width is not spendable as a leap. Where the walk still ends up boxed the
    // onset is handed to the middle manual, which is the voice still free to move
    // there -- and it is handed over for a hidden perfect and not only for a true
    // parallel, because a pedal written last against two settled lines is out of
    // room in both cases alike.
    //
    // The bass fourth column is the largest fall in this table and the plainest:
    // a bass that restates its tone under a changing upper pair leaves the fourth
    // standing, and one that steps walks out from underneath it. Two columns rise
    // in exchange. Contrary octave arrivals by downward leap nearly double,
    // which is what a bass that moves is for -- the reference corpus writes them
    // at a median rate this form stays under in every configuration but one, and
    // that one sits just past the ninety-fifth percentile while its counterpoint
    // profile as a whole reads inside the envelope. The contrary repeat leaves
    // zero for the first time, at a rate the corpus tolerates several times over.
    // The floor falls by a few dozen successions because the eighth that used to
    // be written wherever it fit is now refused wherever it costs more than the
    // quarter, so there are marginally fewer onsets to examine.
    // Leading tone kept over V in both directions: battuta 31 -> 27, fourths
    // 9 -> 5; hidden 119 -> 126 (worst cell 4 -> 5), anti 2 -> 4, floor -31.
    // V0 kept inside the manual compass: hidden 126 -> 116, battuta 27 -> 18,
    // paid with fourths 5 -> 7 where a neighbour figure turns down from the top.
    // Leading tone in the pre-landing thread and suspension preparation: lowered
    // 7ths over V 8 -> 0, augmented seconds 5 -> 0; battuta 18 -> 20.
    // Chains of prepared suspensions in the sparse manual: hidden 116 -> 114,
    // successions 35177 -> 35768.
    // Block order, shape phase and bass route drawn per piece; the grid seeds
    // reach other plans: battuta 20 -> 26, anti 4 -> 1, hidden 114 -> 115,
    // successions 35768 -> 36078.
    // A voice goes on after a delayed resolution instead of resting out its figure:
    // successions 36078 -> 36638.
    // The last tone of a manual's beat is chosen with the next one: hidden 115 -> 103.
    {FormType::TrioSonata, 0, 0, 103, 26, 1, 0, 4, 2, 1, 36638, {2, 4, 3, 0}},
    // The tone before an arrival is re-aimed over a bass pinned to a single
    // octave, and where the consonant window for that re-aim comes back empty it
    // widens to admit a passing dissonance rather than let the parallel ship;
    // the cadential figure that pins the bass under its own resolution is chosen
    // against the three-line surface it produces instead of installed over one
    // settled without it. What that re-aim accepts is a weaker approach in place
    // of a worse one, which is why the residue sits in hidden and battuta.
    //
    // This is the one row where the ornament suppression raises a column: the
    // contrary column empties and the hidden column takes one arrival. That is
    // the unmasking the fugue row describes -- the suppressed expansion had been
    // sitting between two skeleton tones that read as a hidden perfect once they
    // became adjacent, so the fault was already in the line and the ornament was
    // covering it. The trade is still the right way round by a wide margin: the
    // reference corpus prices a contrary arrival at several times a hidden one,
    // so paying one of the cheap class to be rid of one of the dear class lowers
    // the weighted cost even as the raw count moves the other way.
    //
    // Nothing rises here: the bass ranking against the fourth takes four hidden
    // approaches, one battuta, one worst hidden cell and half the second
    // inversions with it. The cantus bass moves with the harmony rather than
    // being sustained under running voices, so the ranking has somewhere to go on
    // almost every onset.
    //
    // Its bass now leaves the chord on the weak beats. Every anchor of the
    // walking bass is a tone of its bar chord, so the line used to move anchor
    // to anchor by the intervals a triad offers and almost never by a step;
    // beats two and four are metrically weak and carry a passing or neighbour
    // tone between them instead, which is how a continuo bass fills the thirds
    // of its own harmony. A bass that steps where it used to leap arrives at
    // the same pitches as the voices above it more often, and the hidden
    // column is where that lands -- ten more approaches, no true parallel of
    // either class, and the contrary column still empty. The unresolved
    // fourths fall by six with it: a fourth above the bass resolves by step,
    // and a bass that is already stepping supplies the resolution.
    //
    // The floor drops by nine. Two Noble configurations lose three notes each,
    // and the notes are one ornament apiece: an expansion that had split a
    // quarter into four is no longer eligible over the changed bass, so six
    // fewer onsets are examined. No voice fell silent and no pair stopped
    // sounding together.
    //
    // Two columns rise, and they are the price of reading the bass against the
    // bass. The walking line judged its own candidates with the consonance
    // table the upper voices share, which admits the perfect fourth; below the
    // lowest sounding line that interval is a dissonance, so the line was free
    // to sit under one all along. Reading it with the bass-relative table
    // instead takes the second inversions with it -- the fourths above a parked
    // bass nearly halve, and three hidden approaches, the whole contrary column
    // and, off this ratchet's grid, most of this form's vertical dissonance go
    // with them. What it costs is that the classes a bass may sit at narrow to
    // the unison, the thirds, the fifth and the sixths, so the line converges on
    // an octave with a voice above it more often than it did: one configuration
    // now holds three of them. That is structural rather than a mis-ranking --
    // tightening the guard to accept only a subset of the fault classes it
    // already forms raises the column further, not less -- and the shipped
    // battuta total does not move at all.
    //
    // The floor drops by twenty-nine more, and the form gained music rather
    // than losing it. The cadential suspension is designed over the bass
    // beneath it, so a bass that moves reaches a bar the old one could not
    // answer: one more configuration now closes with the figure instead of
    // running figuration through its cadence. The carrier is three notes and
    // overwrites the stretch it covers, so installing one lowers the onset
    // count -- ninety-four configurations carry a suspension where ninety-three
    // did, and the sampled pairs fall with the onsets. No voice fell silent.
    // Walkers keep the leading tone over V: battuta 21 -> 19; hidden 28 -> 33,
    // fourths over a held bass 26 -> 28.
    // V0 lift compressed under the manual compass: battuta 19 -> 17 (worst 3 -> 2),
    // paid with fourths 28 -> 29 and a floor 9 lower.
    // Cadential trill on the real landing tone: its upper auxiliary is a fourth over the
    // held dominant on the beat grid, fourths 29 -> 31.
    // Relief keeps V1 out of the bass band (V1 tones under C3 124 -> 6) and its
    // passing eighths under a seventh (34 -> 8); the suspension's preparation is
    // spelled under V and searched two bars further back: hidden 33 -> 38 (worst
    // cell 2 -> 3), fourths 31 -> 28.
    // Walking-bass bar-head repair: hidden 38 -> 39, battuta 17 -> 19, fourths 18 -> 16.
    // A bar-head bass repair keeping a parallel class only takes a parallel-free tone:
    // hidden 39 -> 41, battuta 19 -> 15, fourths 16 -> 14.
    // Severe quarter line walks by step and the cadential suspension avoids parallel or
    // contrary perfect arrivals: hidden 41 -> 37, battuta 15 -> 12, fourths 14 -> 12,
    // successions 17845 -> 17807.
    // The last quarter of a plain bar takes a step tone in and out: hidden 37 -> 34,
    // successions 17807 -> 17844.
    // Ornament groups read as their authored tone: fourths 12 -> 10.
    // A voice goes on after a delayed resolution instead of resting out its figure: hidden
    // 34 -> 33, successions 17844 -> 17928.
    // Drawn phrase ends are approached through a suspension, and the closing bars are re-aimed
    // where the last end has none: hidden 33 -> 23, battuta 12 -> 8, fourths 10 -> 8,
    // successions 17928 -> 18183.
    // A turn keeps its auxiliaries off a tritone with the bass:
    // successions 18183 -> 17946.
    {FormType::ChoralePrelude, 0, 0, 23, 8, 0, 0, 3, 2, 0, 17946, {6, 0, 2, 0}},
    // Most of this form's parallel octaves are deliberate: the opening octave
    // cascade states its gesture high, an octave lower, then doubled in V0 and
    // V1 across a descending scale, which is a parallel octave on every one of
    // its sixteenths by design. The ceiling therefore cannot approach zero, and
    // a drop here means the surrounding figuration improved, not the cascade.
    // Escaping a same-direction perfect by reversing the wave turns similar
    // motion into contrary motion, so what leaves the strict column here tends
    // to arrive in the battuta one.
    // It shares its section builder with the fantasia, so every closure listed
    // for that form reaches this one too and the fifth column is empty. The
    // octave column stays open: all of it comes from the toccata half, which
    // this builder writes through a different path, and it is the largest
    // similar-motion population left anywhere in the product. Its worst-cell
    // strict figure below is the entire content of that one bar, which is what
    // says the octave column is one gesture repeated across the configurations
    // that reach it rather than a fault distributed over the form.
    // Its countersubject is scored against the ottava battuta as well as the
    // similar-motion approach, which this tail can afford and the fugue family
    // cannot: no later entry restates that line at a degree shift, so the wider
    // ambit the avoidance costs has nothing downstream that must still
    // octave-fit it. The battuta column buys the hidden and contrary ones, and
    // those are the two the reference corpus prices lowest of the three -- it
    // puts several of this form's configurations outside its battuta envelope,
    // measures a hidden rate this form writes well under, and measures no
    // contrary-arrival class at all. With the realization-time repair on the
    // fugue row applied on top, the configurations that sat outside that
    // envelope are inside it, and the hidden and contrary columns paid nothing
    // further for the second step.
    // What was left after that was almost entirely one gesture -- the same two
    // wave lines, the same bar, the same pair of pitches, in every major-mode
    // configuration of this form and the fantasia. Its cause was an inversion
    // rather than an exhausted vocabulary: the wave's harshness escape, which
    // moves a passing tone off a minor 2nd / tritone / major 7th, would accept
    // any replacement short of a hidden perfect, so it could take a tone the
    // perfect-motion ranking had just settled as clean and hand back a battuta
    // in exchange for a passing second. Holding that escape to a replacement no
    // worse than what it replaces empties this column without moving any other
    // one: the two faults were never in competition, one was simply outranking
    // the other by omission.
    // Its contrary column falls furthest in proportion of any form's when the
    // shared beat anchor is given the tier described on the fugue row, and
    // nothing else in the row moves at all -- this form's bar heads were
    // producing that class and only that class.
    // Its battuta column tightens by one and its floor drops when the ornament
    // pass stops decorating subject statements: the arrival that leaves was an
    // ornament's own tone answering a manual, not a skeleton motion, so it is the
    // one class here that the surface was contributing rather than exposing.
    // Its contrary column tightens by one for the same reason and with the same
    // floor: the ornament suppression on the fugue row now reads that class too,
    // and one expansion was leaving a perfect interval only to reach it again the
    // other way round.
    //
    // The bass-fourth column nearly halves. This form's lowest voice is struck
    // once or twice a bar and holds while the manuals run, so almost every
    // interval it forms arrives after its own onset -- and it used to be ranked
    // against the one beat it was struck on. Read against the whole span it
    // holds, it stops taking the chord's fifth where a running voice will state
    // the root over it, which is the second inversion that column counts.
    //
    // The hidden column pays three for it, and the succession floor drops by
    // twenty-one. Both are the same tone: a bass that declines the fifth arrives
    // at the root more often, which is one more way to reach a perfect interval
    // by similar motion, and it sustains a little longer where it used to
    // re-articulate. The trade is priced against the reference corpus, where a
    // hidden perfect costs a small fraction of what an unresolved second
    // inversion does, and taken at a ratio of eighty-five to three.
    //
    // The size of the octave column is checked against the gesture's own model
    // rather than against the form. The archetype is picked by the seed, so
    // twelve of this sweep's forty-eight composed configurations reach the
    // cascade and each contributes exactly the seven sixteenths of its one
    // doubled bar; no other configuration contributes a single one. Read as a
    // rate over pair motions, a reaching configuration sounds seventy-six
    // parallel octaves per thousand where the organ corpus's upper envelope is
    // fifteen -- and where BWV 565, the work whose cascade this is, sounds a
    // hundred and three, the most extreme reading that corpus holds on this
    // rule. A gesture cannot be held to an envelope its own model sits outside
    // of, so this column is pinned against the model and the envelope is what
    // the rest of the row answers to. What that settles is the rate inside a
    // configuration that states the cascade, and only that: how often a form
    // should reach for the gesture at all is a question about the archetype's
    // share of the seeds, which no column here measures.
    // This form travels furthest of the four, and the row moves most. The chord
    // plan itself is now restated bar by bar in the key sounding at it, so the
    // local spelling reaches every tone derived from harmony -- the anchors, the
    // pedal, the punctuation, the chord blocks -- without any of those selectors
    // knowing a key area exists. The scalar fills between them are bent
    // afterwards. Almost the whole note mass of the piece therefore changes
    // pitch somewhere, and the columns that count how one line approaches
    // another change with it.
    //
    // The doubled line is untouched: the structural and strict columns stand at
    // the same 84, which is the octave doubling this form writes deliberately
    // and not counterpoint at all. Read against the reference corpus the profile
    // is where it was -- excess distance unmoved, the contrary octave arrival at
    // zero in every configuration sampled, and the hidden rate an order below
    // the corpus ninety-fifth percentile. What rose is a raw count over the
    // sweep, not a rate the style objects to.
    //
    // The floor falls because a re-spelled tone sometimes lands on the pitch its
    // neighbour already sounds, which merges two onsets into one.
    //
    // Two returns are now stated on a different surface. The free section's
    // pedal alternates its two densities so a returning pedal tone is not the
    // same bar twice, and the stretto leader treads a dotted derivation of the
    // subject rhythm rather than the exposition's own values. The floor rises,
    // because a struck pedal is two onsets where a held one was one, and the
    // hidden column falls with the pedal that stops answering the same tone the
    // same way. The unresolved fourths rise: dotting the leader holds its longer
    // value across the bass's next move, so a fourth that used to resolve within
    // the pair now waits for the following one. The doubled line and both
    // cardinal columns are untouched at 84.
    //
    // The exposition rule reaches the fugue half here too, and this form had the
    // most to gain from it: its third voice was sounding from the second bar of
    // the opening statement, six bars before its own entry, and its coverage was
    // ragged besides. Hidden falls to a third of what it was, the contrary
    // repeat by half, the worst contrary cell to one, and the fourths by a
    // third. The floor falls by the filler bars. Both cardinal columns stand at
    // the same 84, which remains the deliberate octave doubling.
    //
    // The countersubject's neighbour-turn beat costs this form one hidden
    // approach and three second inversions against a floor that rises. The
    // cardinal columns are unmoved: the doubled toccata line above is what
    // holds this row's octaves, and the counter-line below it does not reach
    // them.
    //
    // The fugue tail's countersubject now knows its source is the only bass, so
    // it stops parking a fourth over it: the fourths fall by a third, at the cost
    // of two hidden approaches and eight successions. Every worst cell holds.
    // Bends and the countersubject spelled under the local dominant: fourths
    // 148 -> 140; hidden 16 -> 18, battuta 12 -> 14, anti 6 -> 12.
    // V0 band topped at the manual compass: hidden 18 -> 12, battuta 14 -> 3,
    // anti 12 -> 0, paid with fourths 140 -> 146.
    // Cadential trill on the real landing tone: hidden 12 -> 11.
    // V1 punctuation judged a sixteenth back, not a bar: its true parallels against
    // V0 leave (12 in the sectional test sweep), fourths 146 -> 153.
    // Same counter: fourths 153 -> 13 (140 pedal-exempt, 14 an ornament's upper tone).
    // Every archetype draws on the shared free-bar devices: solo bars carry no pairs,
    // successions 29316 -> 25758.
    // The wave's oscillation escape takes no tone with a worse perfect-motion fault than staying:
    // battuta 3 -> 1, successions 25758 -> 25752.
    // Ornament groups read as their authored tone: fourths 14 -> 12.
    // The free-section punctuation ranks each band tone by the line into it and by the
    // departure it leaves the next strike: successions 25752 -> 25770.
    // The ornament ceiling is the instrument's top read in the composed frame of the placed key:
    // successions 25770 -> 25773.
    // The free section's top voice stays under the ceiling its arc cycle has opened:
    // successions 25773 -> 25740.
    // Free-section bar heads take no cross relation with a sounding voice: successions
    // 25740 -> 25719.
    // An ornament that brings a perfect-motion fault or a cross relation yields to its written
    // tone: successions 25719 -> 25695.
    // A turn keeps its auxiliaries off a tritone with the bass:
    // successions 25695 -> 25683.
    // A slide opens no fourth over a bass struck with it:
    // successions 25683 -> 25647.
    // The answer states its harmony in its own key, and the countersubject is settled against the
    // statement it goes with:
    // hidden 11 -> 9, fourths by short step 3 -> 5, other short 0 -> 2,
    // successions 25647 -> 25689.
    // In minor the countersubject brings its leading tones to their tonic, and the figuration
    // beside it follows:
    // fourths held 9 -> 10.
    // The rows over every length bind; this grid holds few subjects.
    {FormType::ToccataAndFugue, 84, 84, 9, 1, 0, 7, 1, 1, 0, 25464, {10, 5, 0, 2}},
    // The counter figuration is one continuous voice across the ground cycles
    // and is read as one at every seam; its oscillation tones rank a hidden
    // perfect below a true one; the cadential suspension is chosen against the
    // figuration it will sound with; and the closing trill takes its
    // termination, so the tonic is reached contrary to the ground rather than
    // beside it. The ground is immutable, so the variation is the only side of
    // the pair that can move, and every onset it owns is read against the ground
    // at the grain the ground actually moves at: a cycle that states it in
    // quarters moves three times inside a bar, so the cadential suspension that
    // rewrites one of those tones after the scrub has passed it re-reads the
    // beat-grain reference rather than the bar head it would otherwise inherit.
    // Its counter figuration's beat anchor ranks all four approach classes on
    // one ladder and takes the mildest its band can reach, rather than demanding
    // full freedom and keeping whatever it started with. Holding the tone that
    // just sounded is a rung of that ladder: oblique motion forms no approach
    // fault at all, so it is available exactly where the band is not, and it
    // sits directly below a genuinely clean tone -- a repeated quarter is duller
    // than a fresh one and that is a smaller matter than any way of arriving on
    // a perfect interval.
    //
    // The ladder is only sound because the same candidate filter reads the
    // lowest sounding voice with the bass table. Consonance between upper parts
    // admits the perfect fourth; over a ground that holds one tone for a whole
    // bar it does not, and the fourth taken there is neither left nor resolved.
    // Ranked without that reading the anchor steps off its approach faults onto
    // fourths instead, which is a trade between two columns of this table in one
    // direction and a much larger one against the vertical rules outside it.
    // The cadential suspension is now stated at the close of every ground cycle
    // rather than only the last, so the floor drops -- the figure ends in a rest
    // that replaces onsets the variation would otherwise have struck. The
    // contrary column falls again with it, because the suspension's own three
    // motions against the immutable ground are vetted where the variation tone
    // they replace was not. Its battuta column holds only because those motions
    // are read for that class too: a rewrite that decides a bar head against a
    // bass which cannot answer reaches a contrary unison as readily as it
    // reaches a perfect interval in similar motion, and the interior cycles have
    // no closing-gesture claim that would justify paying for one.
    //
    // This form takes no dominant seventh, and the exclusion is a decision rather
    // than an omission. Its grounds have exactly one bar per cycle whose root
    // falls a fifth, and that bar is the one the cadential suspension is
    // installed on -- the suspension being an authored dissonance with its own
    // preparation and resolution, chosen against the figuration it will sound
    // with. Spelling that bar with a seventh moves the figuration the suspension
    // search reads and can leave a cycle close with no admissible suspension at
    // all, which trades a prepared accented dissonance for an unprepared one. The
    // two columns that fall here and the floor with them are the ornament
    // suppression described on the fugue row, and nothing else.
    //
    // Byte-identical under the bass ranking: this form's lowest voice is the
    // ground, and the ground is immutable. Its bass-fourth column is pinned at
    // what the ground table itself produces.
    // A ground statement may take a diatonic neighbour on the last beat of a bar,
    // but the plain statement is this form's norm and a decorated one is an event
    // against it. The opening statements are plain, one statement in three after
    // them is decorated, and the closing statement is plain: the variations are
    // heard as variations because the bass under them keeps coming back the same,
    // and a ground that never returns to its own surface leaves them nothing to
    // be measured against. The bass repair pass that vets the voices above reads
    // the ground at beat grain rather than one tone per bar, so it sees a
    // decorated tone at all -- at bar grain it was vetting against a tone the
    // bass had already left.
    //
    // Every one of this form's hidden approaches is written by the counter
    // figuration's beat anchor, and none of them is a misjudgement: at a hundred
    // and twelve of the hundred and fourteen anchors that keep one, the whole
    // band holds no candidate of any milder class. The anchor ranks the four
    // approach classes rather than vetoing on a subset of them, which is what
    // took the hidden column from forty-eight to twenty.
    //
    // The contrary columns are empty because the variation's own bass repair
    // reads them. That repair judges every candidate against the ground and
    // nothing else, so it was held to same-direction faults alone while the
    // ground was decorated at every statement -- a candidate cleared against a
    // tone the bass was about to leave is not cleared at all. A ground stated
    // plainly holds its tone across the beat the relocation lands on, and the
    // wider remit becomes sound: the arrival by downward leap onto an octave
    // with the ground is this form's largest bar-head fault and is invisible to
    // the scan without it. The battuta column falls from seventeen to nine and
    // the contrary-repeat column from two to zero, both strict columns stay
    // empty, and the succession floor rises by seventy-six.
    //
    // A relocation may take its chord tone in another octave, which is what
    // lets this repair reach a clean tone at a bar head at all, but it may not
    // leave two leaps in a row: a tone a fifth or more from its neighbour on
    // both sides buys a contrapuntal blemish with a hole in the melody. That is
    // a preference and not a veto -- held as a veto it refuses every candidate
    // at some onsets, and where the fault it then keeps is one a later gate
    // reads, the piece stops composing at all. It takes this form's consecutive
    // leaps down by a fifth of their number and its unprepared dissonance by
    // more than fifteen hundred.
    //
    // The vertical column is RAISED by ten, from a hundred and fifty-six, and
    // that is the price. It is the named trade the exception above allows and it
    // is favourable in both directions the clause asks about: what goes is the
    // contrary arrival by downward leap onto an octave with the ground -- eight
    // of them, at a bar head where the corpus writes a step, plus both
    // contrary-repeat arrivals -- and what comes back is ten fourths above a
    // bass that parks under them.
    //
    // The middle voice this form shares with the chaconne used to be written as
    // a beat anchor and one companion tone struck alternately. Because the
    // anchor selector prefers the tone nearest the last one, the pair outlived
    // the beat: whole bars settled onto a single interval, and in the worst
    // statement nine of every ten of the line's notes lay inside a two-pitch
    // shake. It now walks a ladder -- the scale tones inside its band that the
    // held ground admits -- one rung per off-beat tone, and a repeated anchor is
    // displaced at every subdivision instead of only where the line moves in
    // quarters. The middle voice of a three-voice work in the reference corpus
    // writes that figure over about seven notes in a hundred and never past
    // thirty-five; this line falls from ninety-three in a hundred to twenty-eight,
    // and from sixty-two to ten across the sweep as a whole.
    //
    // The ladder reads the ground with the bass table rather than the
    // upper-voice one, the ground being the bass under every tone this line can
    // take, so the vertical column falls by sixteen and the battuta column by
    // one. Two columns are RAISED and that is the price. Hidden approaches rise
    // by four: the walk visits more of the band than the pair did, and a line
    // that moves reaches perfect intervals a line that circles never approached.
    // The contrary repeat leaves zero for four, all of them one geometry -- the
    // variation leaping up a fifth into a bar head while the middle voice's
    // anchor falls onto a fifth against it -- and at four across the whole sweep
    // that is a rate the corpus tolerates many times over. The strict columns
    // stay empty. The floor falls by twelve because the displaced anchors
    // occasionally land on a pitch the line already sounds, and a repeat is one
    // onset where there were two.
    // Variation and counter-line keep the leading tone over V: battuta 8 -> 9,
    // anti 4 -> 5, fourths 150 -> 154, floor 27374 -> 27294.
    // Variations kept inside the manual compass: hidden 24 -> 20, battuta 9 -> 0,
    // paid with fourths 154 -> 155.
    // Cadential trill moved off the downbeat onto the landing tone: it no longer masks
    // the composed anti-fifth into that downbeat, anti 5 -> 10; hidden 20 -> 14, fourths
    // 155 -> 180 (the trill's upper auxiliary over the held dominant).
    // Same counter: fourths 180 -> 200, a step by another voice no longer resolves the fourth.
    // Ground and counterline repairs: hidden 14 -> 18, anti 4 -> 3, successions 28038 -> 28042,
    // fourths 126 -> 128.
    // Counter-line over the ground moves by step: hidden 18 -> 14 (an upper-voice leap is gone),
    // fourths 128 -> 107, successions 28042 -> 28027 (fewer ornament notes on that line).
    // One anchor ladder ordered by how often the organ stratum writes each fault class: hidden
    // 14 -> 29, anti 3 -> 0 (worst cell 1 -> 0), worst-cell hidden 1 -> 2, successions
    // 28027 -> 28066. Delayed resolutions in the upper voices: successions 28066 -> 28165.
    // Ornament groups read as their authored tone: fourths 107 -> 98.
    // The upper lines go on from their cadence figures where they rested: hidden 29 -> 25,
    // successions 28165 -> 28905.
    // A slide opens no fourth over a bass struck with it.
    {FormType::Passacaglia, 0, 0, 25, 0, 0, 0, 2, 0, 0, 28887, {14, 54, 7, 23}},
    // Its stretto reads four canon configurations and refuses one that sounds a
    // true parallel, where the follower would otherwise be the leader's exact
    // imitation an octave away at a fixed one-bar delay -- the subject's own
    // contour repeating a bar later is a parallel by construction. The fill
    // running up to that block is written before it rather than after, so the
    // block's lines have a preceding bar to be judged against instead of
    // reporting no motion at all. The half-cadence bass and the coda's inner
    // voice rank the register of a tone whose pitch class is the design value,
    // since walking each voice up from its own band floor puts them a fixed
    // perfect interval apart by construction. And the sustained support leaves
    // the chord for a free diatonic tone once no triad tone in the band would
    // do. Both strict columns are empty; the anti-parallel column is where the
    // register ranking steps when clean is unreachable, and this form keeps the
    // largest one in the table even after the shared beat anchor is taught to
    // see the class -- the register ranking is a separate site from that anchor
    // and still trades into it. It shares the fugue tail's battuta-scored
    // countersubject with the toccata and pays for it in the same two columns,
    // for the reason given there, and takes the realization-time repair with it.
    // Its succession floor rises rather than falling: the avoiding line's wider
    // intervals split sustains that had read as one motion.
    // It then falls again, further than it rose, when subject statements stop
    // being ornamented, and every fault column holds -- including the contrary
    // one, which is a register decision made before the surface exists and so is
    // untouched by what the surface stops adding.
    //
    // Its bass is the same sustained pedal the toccata uses and it answers the
    // same way once that pedal is ranked against the whole span it holds rather
    // than the beat it is struck on: the bass-fourth column falls by more than
    // four hundred, and the hidden column pays three for it while the succession
    // floor drops by nine. The reasoning and the price are the toccata's,
    // recorded there.
    // The same per-bar restatement of the chord plan, and here it TIGHTENS more
    // than it loosens. The contrary repeat falls by a third and the contrary
    // octave arrival by a downward leap leaves entirely: a bass that changes its
    // spelling for the area it sounds in stops arriving at the same octave from
    // the same side, which is the figure both columns are made of. Measured per
    // thousand against the reference corpus the contrary repeat also concentrates
    // -- it now appears in a handful of configurations instead of most of them,
    // and the summed rate across the sample is roughly half what it was.
    //
    // The bass fourth rises for the plainest reason: the tone that resolves a
    // fourth is sometimes the one the local key re-spells, so the resolution
    // arrives a step later than the sample window looks. The hidden column moves
    // with the same three tones.
    //
    // The free-section pedal and the stretto leader now vary their surface on a
    // return, the same two devices the toccata row describes. This form takes
    // only gains from them: hidden falls by a sixth, the contrary repeat by one,
    // and the floor rises with the struck pedal's extra onsets. The fourths hold
    // exactly where they were, so the dotted leader costs this form nothing --
    // its bass moves under the leader more often than the toccata's does, and a
    // fourth that has somewhere to go resolves inside the pair.
    //
    // Same exposition rule, and this row moves furthest of the four. Hidden
    // falls to a quarter, the contrary repeat by a third, both worst cells to
    // one, and the fourths by two fifths -- this form kept the largest contrary
    // column in the table, and a good part of it turns out to have been the
    // third voice answering an entry it had no business accompanying.
    //
    // The same beat costs this form two hidden approaches and three second
    // inversions. Its battuta column stays at zero, which is where the
    // fantasia's own writing keeps it.
    //
    // The figuration wave's escape reordering described on the bare fugue's row
    // reaches here, and this form is the only one of the four it costs
    // anything: every perfect column holds and the floor falls by four, because
    // a skip taken instead of a reversal occasionally lands the pitch the voice
    // beside it already sounds, and a repeat is one onset where there were two.
    //
    // The fugue tail's lowest-voice countersubject reaches here as on the
    // toccata's row: the fourths fall by 87, hidden rises by two and the floor
    // falls by 27 successions. Every worst cell holds.
    // Countersubject and bends spelled under the local dominant: hidden 11 -> 16
    // (worst 1 -> 2), battuta 0 -> 2 (worst 0 -> 1), anti 14 -> 16, fourths
    // 206 -> 213, floor -8.
    // Fugue-tail V0 band topped at the manual compass: fourths 213 -> 208, paid
    // with one battuta (2 -> 3) where the figuration turns down from the top.
    // Cadential trill on the real landing tone: its upper auxiliary is a fourth over the
    // held dominant on the beat grid, fourths 208 -> 209; hidden 16 -> 14.
    // V1 punctuation judged a sixteenth back: fourths 209 -> 214.
    // Same counter: fourths 214 -> 17 (197 pedal-exempt, 18 an ornament's upper tone).
    // Shared section builder: successions 30627 -> 30879. Placed in the seed's rotated key
    // instead of C, a change of measurement: hidden 14 -> 15.
    // The wave's oscillation escape takes no tone with a worse perfect-motion fault than staying:
    // battuta 3 -> 1, successions 30879 -> 30873.
    // Ornament groups read as their authored tone: fourths 20 -> 18.
    // The ornament ceiling is the instrument's top read in the composed frame of the placed key:
    // successions 30873 -> 30885.
    // The free section's top voice stays under the ceiling its arc cycle has opened:
    // successions 30861 -> 30823.
    // An ornament that brings a perfect-motion fault or a cross relation yields to its written
    // tone: successions 30823 -> 30666.
    // A turn keeps its auxiliaries off a tritone with the bass:
    // successions 30666 -> 30660.
    // A slide opens no fourth over a bass struck with it:
    // successions 30660 -> 30636.
    // A bar outside the compass is placed by the lines beside it, not by the bar alone:
    // hidden 15 -> 14.
    // The answer states its harmony in its own key, and the countersubject is settled against the
    // statement it goes with:
    // hidden 14 -> 9, fourths held 12 -> 13, short steps 6 -> 9, other short 0 -> 2,
    // successions 30636 -> 30687.
    // In minor the countersubject brings its leading tones to their tonic, and the figuration
    // beside it follows:
    // fourths held 13 -> 15.
    // The rows over every length bind; this grid holds few subjects.
    {FormType::FantasiaAndFugue, 0, 0, 9, 1, 16, 0, 1, 1, 1, 30387, {15, 9, 0, 2}},
    {FormType::CelloPrelude, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, {0, 0, 0, 0}},
    // Two voices only, so an arrival on a perfect interval meets a fixed bass
    // with no third part to hide behind. No true parallel of either class
    // survives; the remaining ways in are upward leaps, which is ordinary
    // cadential writing, so hidden carries the whole residue by design.
    //
    // Its cycle now spells the bar whose root falls a fifth into the next
    // statement's tonic as a dominant seventh, and the variation states that
    // seventh on the bar's last beat. Nothing forces the pairing: read as a
    // straight line the plan has no dominant at all, because a ground's dominant
    // is always the bar the cycle wraps from. The hidden column falls because the
    // seventh is the one chord tone that cannot itself arrive as a perfect
    // interval over a bass tracking the chord root, so every beat it occupies is
    // a beat the hidden approach had no way to reach. The floor rises by two
    // where a changed anchor restrikes.
    // The same decorated returns as the passacaglia row, and this form takes
    // them for nothing: every fault column holds and the floor rises by the
    // onsets the decorations add. Its ground is short enough that a statement
    // returns four times in a piece, so the rotation of figures is heard as a
    // rotation rather than as four unrelated bars.
    //
    // The form ships three voices now: a middle line between the variation and
    // the ground, realising the harmony the ground implies. It withdraws from
    // any statement whose register leaves it no clean room, so it sounds around
    // two thirds of the time rather than always. The floor rises by half again,
    // which is the new line's own successions.
    //
    // Every perfect-motion column holds exactly where it was, and the fourths
    // are the one that moves. A line sitting between a running variation and the
    // ground sounds fourths over that ground, and the tone selector it shares
    // with the passacaglia reads a consonance table that admits the fourth --
    // correct between upper voices, wrong against a bass. Excluding the fourth
    // there was tried and rejected on measurement: as a filter rather than a
    // ranking it pushed the line onto tones that were worse, taking this column
    // to 55 and the passacaglia's contrary repeats from 5 to 14. The column is
    // pinned at what a three-voice chaconne actually costs until that selector
    // ranks rather than filters.
    //
    // The hidden column falls where the coda ranks perfect motion at all. Every
    // one this form shipped stood in its last two bars, at the cadence that
    // states the dominant and the tonic under a fixed bass, and that chooser
    // ranked only the true parallel. Ranking the hidden approach and the contrary
    // arrival there as well -- at both ends of the cadence, since ranking the
    // approach alone moves the fault to the landing rather than removing it --
    // takes the column down and leaves the contrary column exactly where it was.
    //
    // The contrary column then follows, from the one onset left between the
    // approach and the landing. It had a re-aim of its own already, but as a
    // filter admitting anything that was not a true parallel; ranking it the same
    // way empties most of that column and takes the fifths down with it. What it
    // costs is unprepared dissonance, which is the tone it now lands on meeting
    // the harmony rather than the bass.
    //
    // What was left after that was not a shortage of tones, and the whole of it
    // came off three bounds that were each borrowed from the wrong place. The
    // re-aim of the tone the cadence is approached FROM -- the one free tone in
    // reach, since every compass tone over the coda's dominant is a perfect
    // interval with it and only the interval it is reached BY is still open --
    // was offered solely where a true parallel stood, took the first tone under
    // that threshold rather than the best in the window, and measured its window
    // against the arrival's octave rather than the variation's own compass, which
    // refused every candidate outright wherever the line ran lower. Offering it
    // for any fault, keeping the lowest key across the window, and reading the
    // window off the line empties this form's perfect motion entirely: not one
    // approach in the sweep now forms a fault of any class, and the fourths, the
    // contrary repeats, the leaps and the melodic columns all fall with it.
    // Nothing here is paid for. Every column is pinned at zero and stays there.
    //
    // Its middle voice is written by the counter figuration this form shares
    // with the passacaglia, and its ground and bass repair are the shared ones
    // described on that row, so the approach ladder, the bass-table candidate
    // filter, the plain-by-default ground and the leap preference all reach
    // here. Every perfect column was already empty and stays empty, the vertical
    // one holds, and the form sheds a fifth of its consecutive leaps and nearly
    // two thousand unprepared dissonances.
    //
    // Its floor is LOWERED, by two hundred and fifty-one, and the reason is not
    // that the form writes less counterpoint. A relocation moves a pitch and
    // never an onset, so this repair cannot change what the counter reads
    // directly. What changes is the ornament pass downstream of it: fewer leaps
    // in the line means fewer positions it will decorate, so the array it hands
    // on carries forty fewer notes across a thirty-two cell sample and five more
    // rests. The counterpoint under the decoration is the same counterpoint.
    //
    // The walking middle voice described on the passacaglia row reaches here
    // too, and here it costs nothing at all: every perfect column stays at zero,
    // the vertical column falls by three, and the floor RISES by a hundred and
    // seventy-seven -- a line that walks states a pitch where the alternation
    // restated one, so there are more pairs to examine. Its shake falls from
    // eighty-one notes in a hundred to forty-six, and from forty-six to
    // twenty-seven across the sweep.
    // Leading tone over V in variation and counter-line: every perfect column
    // stays 0; fourths over the ground 40 -> 50, floor 18978 -> 18628.
    // The middle voice refuses augmented seconds first: minor aug2 11 -> 6, at a
    // floor 148 lower where it now withdraws or holds.
    // Ornament sites follow the cadence landing and the density floor: fourths 49 -> 46.
    // Same counter: fourths 46 -> 48, own-voice resolution only.
    // Counter-line over the ground moves by step: fourths 12 -> 11, successions 18603 -> 18612.
    // A bar-closing tone that would leap into the next head is vetted with it: successions
    // 18612 -> 19166.
    // One anchor ladder ordered by how often the organ stratum writes each fault class:
    // successions 19166 -> 19227.
    {FormType::Chaconne, 0, 0, 0, 0, 0, 0, 0, 0, 0, 19227, {4, 7, 0, 0}},
    // Nothing here is repaired after the fact: the aria bass is immutable by
    // contract and a canon's two lines cannot be re-aimed one end at a time. The
    // strict columns are zero because the imitative blocks are instead assembled
    // and read while their one free choice is still open -- a canon's leader
    // tones, the quodlibet tune's rotation -- and the free figuration between
    // them is relieved arrival by arrival. Hidden approaches are what that
    // choice pays with: the leader window of a wide canon is about a fifth deep,
    // so an arrival it can reach cleanly is often still approached by leap.
    //
    // The aria bass now walks. Its bar used to be built from the root, third
    // and fifth alone, which moves by a third or a fifth at every one of its
    // eight positions and made a chain of same-direction thirds the bass's
    // whole vocabulary; the two weak positions of the first half now carry the
    // scale degree between root and third, read under the bar's own harmony so
    // a minor-key dominant takes the raised sixth rather than an augmented
    // second. The strict columns stay at zero. What the step costs is the
    // approaches: four more hidden and the contrary column opening at eight,
    // one of them in a single cell. A stepping bass under a figuration that is
    // itself predominantly stepwise reaches a perfect interval from a step on
    // both sides, which is the contrary class by definition, and the relief
    // pass answers for it at the eighth the bass actually moves in rather than
    // at the beat. The floor RISES by twelve, because a bass that changes tone
    // where it used to restate one gives the pair something to be examined on.
    //
    // Where the ground leaves no canon interval writable against the walking
    // bass the plain triad statement ships instead, for the whole piece: the
    // answer follows from the ground alone, so it is settled once and every
    // reader of the bass agrees, and a canon whose two voices can clear neither
    // a crossing nor a true parallel is the harder constraint.
    //
    // The bass now states its four-bar cycle on a different surface each time it
    // returns -- plainly in the aria, then dotted, then with its beat heads
    // re-articulated, then gathering into the canon block -- while the cycle's
    // pitches and bar heads stay exactly what the aria laid down. The floor
    // rises by a sixth because re-articulating a tone is two onsets where there
    // was one, and hidden falls by a third: the returns no longer arrive at the
    // same approach from the same rhythmic place four times over. Both contrary
    // columns hold, and every cardinal column stays at zero.
    //
    // The middle voice now sounds through the figuration blocks as well as the
    // canons, so the set is heard in three voices rather than as a two-voice
    // loop. It states one chord tone of the bar per bar and never moves faster
    // than the half note, and it withdraws for the aria, the da capo and the
    // block before every imitative one. The floor rises by two thirds, which is
    // that line's own successions.
    //
    // The fourths stay at zero, which is worth reading: the line takes chord
    // tones of a bar whose root the bass is already stating, so the third and
    // the fifth are what it has to choose from and neither is a fourth over
    // that root. Battuta triples and its worst cell doubles -- a held tone
    // approached from above arrives contrary by definition, and this line is
    // held tones almost throughout. Hidden moves by one.
    // The closing cadence holds its tonic triad instead of re-striking the inner
    // line through the final bar: successions 29129 -> 28937, three per cell.
    // Cadential trill on the real landing tone: its upper auxiliary is a fourth over the
    // held dominant on the beat grid, fourths 0 -> 16.
    // Output placement now honours the harpsichord compass, so the B-minor cell
    // that used to sound above it is placed down an octave: hidden 8 -> 10.
    // Seeded aria-bass contours and V0 contour figures: battuta 15 -> 9, anti 8 -> 9,
    // successions 30669 -> 30687.
    // The closing block read against the coda and the close that sound there: anti 9 -> 8,
    // hidden 10 -> 11, fourths 16 -> 11, successions 30687 -> 30693.
    // Ornament groups read as their authored tone: fourths 11 -> 0.
    // The first variation's layout, figure phase and offset are drawn per seed, so the grid
    // samples other pieces: hidden 11 -> 18, battuta 9 -> 12, anti 8 -> 4, worst-cell hidden
    // 1 -> 2, successions 30693 -> 30595.
    // The row is composed in the key it ships in, not in C: hidden 18 -> 12,
    // successions 30595 -> 30592.
    // The tone before a canon answers for the canon's own head: anti 4 -> 0, worst-cell anti
    // 1 -> 0.
    // A turn keeps its auxiliaries off a tritone with the bass:
    // successions 30592 -> 30580.
    // The middle line holds over bar heads and resolves between the other voices' strokes:
    // successions 30580 -> 30589.
    {FormType::GoldbergVariations, 0, 0, 12, 12, 0, 0, 2, 1, 0, 30589, {0, 0, 0, 0}},
}};

TEST(ShippedCounterpointRatchet, PerfectMotionMatchesPinnedCountsPerForm) {
  std::size_t composed_cells = 0;

  for (const FormCeiling& entry : kFormCeilings) {
    PerfectMotionCounts structural_total;
    PerfectMotionCounts total;
    // Composite maxima, not per-sub-column ones: the largest fifth count and the
    // largest octave count can belong to different configurations, so adding
    // their maxima would name a cell that does not exist and loosen the ceiling.
    std::size_t worst_strict = 0;
    std::size_t worst_hidden = 0;
    std::size_t worst_battuta = 0;
    std::size_t worst_anti = 0;
    BassFourthCounts bass_fourths;
    test::ShippedSurface slice;
    slice.forms = {entry.form};
    slice.lengths = test::LengthAxis::Natural;
    slice.seed_count = kSeedCount;
    composed_cells += test::sweepShippedCells(
        slice, [&](const test::ShippedCell& shipped_cell, const test::ProductGateResult& gate) {
          ASSERT_FALSE(gate.shipped.notes.empty()) << test::cellName(shipped_cell);
          structural_total.add(countPerfectMotion(gate.composed.notes));
          const PerfectMotionCounts cell = countPerfectMotion(gate.shipped.notes);
          total.add(cell);
          worst_strict = std::max(worst_strict, cell.strict());
          worst_hidden = std::max(worst_hidden, cell.hidden());
          worst_battuta = std::max(worst_battuta, cell.battuta);
          worst_anti = std::max(worst_anti, cell.anti_parallel);
          const SixFourJudgement six_four{gate.fixture.harmony.cadential_six_fours,
                                          gate.composed.notes};
          bass_fourths.add(
              countUnresolvedBassFourths(gate.shipped.notes, gate.shipped.provenance, &six_four));
        });

    // Emitted on every run so the current measurement is visible when the
    // ratchet is tightened after a counterpoint fix.
    std::printf(
        "[counterpoint] %-20s structural=%zu par5=%zu par8=%zu hidden=%zu battuta=%zu "
        "anti=%zu | worst-cell strict=%zu hidden=%zu battuta=%zu anti=%zu | successions=%zu\n",
        formTypeToString(entry.form), structural_total.strict(), total.parallel_fifth,
        total.parallel_octave, total.hidden(), total.battuta, total.anti_parallel, worst_strict,
        worst_hidden, worst_battuta, worst_anti, total.successions);
    std::printf(
        "[bass-fourth] %-20s unresolved=%zu (held=%zu step=%zu leap=%zu other=%zu) / "
        "upper-samples=%zu | six-four exempt=%zu (%zu/%zu/%zu/%zu)\n",
        formTypeToString(entry.form), bass_fourths.unresolved, bass_fourths.held,
        bass_fourths.short_step, bass_fourths.short_leap, bass_fourths.short_other,
        bass_fourths.upper_samples, bass_fourths.sixFourExempted(), bass_fourths.six_four_exempt[0],
        bass_fourths.six_four_exempt[1], bass_fourths.six_four_exempt[2],
        bass_fourths.six_four_exempt[3]);
    EXPECT_EQ(structural_total.strict(), entry.pin_structural_strict)
        << formTypeToString(entry.form)
        << ": parallel perfect intervals in the composed counterpoint changed "
        << "the pinned count (par5=" << structural_total.parallel_fifth
        << " par8=" << structural_total.parallel_octave << ")";
    EXPECT_EQ(total.strict(), entry.pin_strict)
        << formTypeToString(entry.form)
        << ": parallel perfect intervals in shipped output differ from the "
        << "pinned count (par5=" << total.parallel_fifth << " par8=" << total.parallel_octave
        << ")";
    EXPECT_EQ(total.battuta, entry.pin_battuta)
        << formTypeToString(entry.form)
        << ": ottava battuta in shipped output differs from the pinned count";
    EXPECT_EQ(total.hidden(), entry.pin_hidden)
        << formTypeToString(entry.form)
        << ": hidden perfect intervals in shipped output differ from the "
        << "pinned count (hidden5=" << total.hidden_fifth << " hidden8=" << total.hidden_octave
        << ")";
    EXPECT_EQ(total.anti_parallel, entry.pin_anti)
        << formTypeToString(entry.form)
        << ": anti-parallel perfect intervals in shipped output differ from the pinned count";
    expectBassFourthPins(bass_fourths, entry.pin_bass_fourth, entry.form,
                         "fourths above a bass that then parks under them differ from the "
                         "pinned count");
    // The worst single configuration, held beside the totals above. A change
    // that leaves a total where it was while moving findings between cells is a
    // redistribution, not a repair, and only this reads it.
    EXPECT_EQ(worst_strict, entry.pin_cell_strict)
        << formTypeToString(entry.form) << ": one configuration's parallel perfect count changed";
    EXPECT_EQ(worst_hidden, entry.pin_cell_hidden)
        << formTypeToString(entry.form) << ": one configuration's hidden perfect count changed";
    EXPECT_EQ(worst_battuta, entry.pin_cell_battuta)
        << formTypeToString(entry.form) << ": one configuration's battuta count changed";
    EXPECT_EQ(worst_anti, entry.pin_cell_anti)
        << formTypeToString(entry.form) << ": one configuration's anti-parallel count changed";
    EXPECT_EQ(total.successions, entry.pin_successions)
        << formTypeToString(entry.form) << ": the sweep examines a different number of pair "
        << "successions, so a column that fell may have fallen because there is less music in the "
           "form";
  }

  // Every compatible form x character pair in both modes over every seed, so a
  // refusal anywhere shows here as well as on its own cell.
  EXPECT_EQ(composed_cells, test::kCompatiblePairCount * 2 * kSeedCount);
}

// Free tones a voice rests after for under two bars, reached from one tone it held, from the beat
// before, dissonant over a bass that stays. `left` counts those that do not step down out of it.
struct HeldDissonances {
  std::size_t total = 0;
  std::size_t left = 0;
  std::string sites;

  void add(const ComposeResult& result, const std::string& cell_name) {
    const std::vector<NoteEvent>& notes = result.notes;
    const auto pitch_at = [&](VoiceId voice, Tick tick) {
      for (const NoteEvent& note : notes) {
        if (note.voice == voice && note.start_tick <= tick &&
            tick < note.start_tick + note.duration)
          return static_cast<int>(note.pitch);
      }
      return -1;
    };
    for (std::size_t idx = 0; idx < notes.size(); ++idx) {
      const NoteEvent& tail = notes[idx];
      const VoiceIntent intent = result.provenance[idx].voice_intent;
      if (tail.start_tick == 0 ||
          (intent != VoiceIntent::FigurationCarrier && intent != VoiceIntent::FortspinnungSpan))
        continue;
      const Tick end = tail.start_tick + tail.duration;
      Tick next = end + 2 * kTicksPerBar;
      for (const NoteEvent& note : notes) {
        if (note.voice == tail.voice && note.start_tick >= end)
          next = std::min(next, note.start_tick);
      }
      if (next == end || next == end + 2 * kTicksPerBar)
        continue;
      const auto lowest_other = [&](Tick tick) {
        int lowest = -1;
        for (VoiceId other = 0; other < 3; ++other) {
          const int pitch = other == tail.voice ? -1 : pitch_at(other, tick);
          if (pitch >= 0 && (lowest < 0 || pitch < lowest))
            lowest = pitch;
        }
        return lowest;
      };
      const Tick beat = (tail.start_tick - 1) / kTicksPerBeat * kTicksPerBeat;
      const int upper = pitch_at(tail.voice, beat);
      const int bass = lowest_other(beat);
      bool held = bass >= 0 && upper > bass && lowest_other(tail.start_tick) == bass &&
                  !rule_helpers::isConsonantAboveBass(static_cast<std::uint8_t>(upper),
                                                      static_cast<std::uint8_t>(bass));
      for (Tick tick = beat; held && tick < tail.start_tick; tick += kTicksPerBeat / 8)
        held = pitch_at(tail.voice, tick) == upper;
      if (!held)
        continue;
      ++total;
      const int step = upper - static_cast<int>(tail.pitch);
      if (step != 1 && step != 2) {
        ++left;
        sites += "\n" + cell_name + " tick " + std::to_string(tail.start_tick);
      }
    }
  }

  void print(FormType form, const char* lengths, std::uint32_t seeds) const {
    std::printf("[tail-resolution] %-20s %s seeds=1-%u held=%zu left=%zu\n", formTypeToString(form),
                lengths, seeds, total, left);
  }
};

// What keeps the last tone before a rest on a fourth over a bass that stays, in the order a
// replacement is asked: each one a condition no replacement may break.
enum class EndKept : std::uint8_t {
  Designed,    ///< The tone is written by the subject or another designed line.
  Line,        ///< Band, local key, the bar head's chord, or a wider leap.
  Dissonance,  ///< A new clash with a voice above or below, a tritone outside its chord included.
  Motion,      ///< A worse perfect motion or a new augmented step into or out of it.
  Accent,      ///< More dissonant pairs on beat 1 or 3.
  NewFault,    ///< A fourth over the bass on a beat, or a bare tritone on a note, that had none.
  StaysOnFourth,  ///< The replacement stands on such a fourth itself.
  Curable,        ///< Nothing: the tone should have been moved.
};
constexpr std::size_t kEndKeptCount = static_cast<std::size_t>(EndKept::Curable) + 1;

struct LineEndTally {
  std::size_t ends = 0;            ///< Tones a line rests a beat or more after.
  std::size_t in_sixth_chord = 0;  ///< Of those, tones that complete a diminished sixth chord.
  std::size_t left = 0;            ///< Of those, tones on a fourth over a bass that stays.
  std::array<std::size_t, kEndKeptCount> kept{};
};

// A line that rests a beat or more stops on a fourth over a bass that stays only where every
// replacement breaks a named condition, and an end that completes a diminished sixth chord makes no
// tritone outside it.
void judgeLineEnds(const ComposeResult& result, const HarmonicPlan& harmony,
                   const std::string& cell_name, LineEndTally* tally) {
  constexpr std::array<int, 3> kLowest = {67, 51, 33};
  constexpr std::array<int, 3> kHighest = {84, 66, 50};
  constexpr VoiceId kVoices = 3;
  std::array<std::vector<std::size_t>, kVoices> lines;
  for (std::size_t idx = 0; idx < result.notes.size(); ++idx)
    lines[result.notes[idx].voice].push_back(idx);
  for (std::vector<std::size_t>& line : lines) {
    std::sort(line.begin(), line.end(), [&](std::size_t before, std::size_t after) {
      return result.notes[before].start_tick < result.notes[after].start_tick;
    });
  }
  const auto pitch_at = [&](VoiceId voice, Tick tick) {
    const std::vector<std::size_t>& line = lines[voice];
    auto found = std::upper_bound(line.begin(), line.end(), tick, [&](Tick at, std::size_t idx) {
      return at < result.notes[idx].start_tick;
    });
    if (found == line.begin())
      return -1;
    const NoteEvent& note = result.notes[*--found];
    return tick < note.start_tick + note.duration ? static_cast<int>(note.pitch) : -1;
  };
  for (VoiceId voice = 0; voice < kVoices; ++voice) {
    for (std::size_t pos = 0; pos + 1 < lines[voice].size(); ++pos) {
      const NoteEvent& last = result.notes[lines[voice][pos]];
      const NoteEvent& next = result.notes[lines[voice][pos + 1]];
      const Tick end = last.start_tick + last.duration;
      if (next.start_tick < end + kTicksPerBeat)
        continue;
      ++tally->ends;
      const int own = last.pitch;
      const std::string where = cell_name + " voice " + std::to_string(voice) + " tick " +
                                std::to_string(last.start_tick);
      const auto with = [&](int cand) {
        return [&, cand](VoiceId line, Tick tick) {
          return line == voice && tick >= last.start_tick && tick < end ? cand
                                                                        : pitch_at(line, tick);
        };
      };
      // The tail's onset and every beat it spans.
      std::vector<Tick> beats = {last.start_tick};
      for (Tick beat = (last.start_tick / kTicksPerBeat + 1) * kTicksPerBeat; beat < end;
           beat += kTicksPerBeat)
        beats.push_back(beat);
      const auto stands = [&](int cand) {
        return std::any_of(beats.begin(), beats.end(), [&](Tick beat) {
          return beat % kTicksPerBeat == 0 && standsOnBassFourth(with(cand), voice, kVoices, beat);
        });
      };
      const auto in_chord = [&](int cand, Tick tick) {
        return standsInDiminishedSixthChord(with(cand), voice, kVoices, tick);
      };
      const auto bare_tritone = [&](int cand, Tick tick) {
        for (VoiceId other = 0; other < kVoices; ++other) {
          const int pitch = other == voice ? -1 : pitch_at(other, tick);
          if (pitch >= 0 && std::abs(cand - pitch) % 12 == interval::kTritone &&
              !in_chord(cand, tick))
            return true;
        }
        return false;
      };
      const auto bare_tritones = [&](int cand) {
        std::vector<Tick> found;
        for (Tick tick = last.start_tick; tick < end; tick += kTicksPerBeat / 8) {
          if (bare_tritone(cand, tick))
            found.push_back(tick);
        }
        return found;
      };
      if (std::any_of(beats.begin(), beats.end(), [&](Tick beat) { return in_chord(own, beat); })) {
        ++tally->in_sixth_chord;
        EXPECT_TRUE(bare_tritones(own).empty()) << where;
      }
      if (!stands(own))
        continue;
      ++tally->left;
      const VoiceIntent intent = result.provenance[lines[voice][pos]].voice_intent;
      if (intent != VoiceIntent::FigurationCarrier && intent != VoiceIntent::FortspinnungSpan) {
        ++tally->kept[static_cast<std::size_t>(EndKept::Designed)];
        continue;
      }
      const int before =
          pos == 0 ? -1 : static_cast<int>(result.notes[lines[voice][pos - 1]].pitch);
      const int after =
          next.start_tick > end + 2 * kTicksPerBar ? -1 : static_cast<int>(next.pitch);
      const KeyContext key = localKeyAt(harmony, last.start_tick);
      const auto in_declared_chord = [&](int pitch, Tick tick) {
        std::size_t count = 0;
        const auto tones = chordPitchClasses(*rule_helpers::chordAt(harmony, tick), &count);
        return std::find(tones.begin(), tones.begin() + count, pitch % 12) != tones.begin() + count;
      };
      const auto in_line = [&](int cand) {
        return inKey(cand, key) &&
               (last.start_tick % kTicksPerBar != 0 || in_declared_chord(cand, last.start_tick)) &&
               (before < 0 || std::abs(cand - before) <= std::max(7, std::abs(own - before))) &&
               (after < 0 || std::abs(after - cand) <= std::max(12, std::abs(after - own)));
      };
      const auto dissonates = [&](int cand) {
        for (Tick beat : beats) {
          for (VoiceId other = 0; other < kVoices; ++other) {
            const int pitch = other == voice ? -1 : pitch_at(other, beat);
            if (pitch >= 0 && !isConsonantPair(cand, pitch) && !in_chord(cand, beat) &&
                (beat == last.start_tick || isConsonantPair(own, pitch)))
              return true;
          }
        }
        return false;
      };
      const auto motion = [&](int from, int into, Tick onset) {
        int worst = kMotionRankClean;
        for (VoiceId other = 0; other < kVoices && from >= 0 && into >= 0; ++other) {
          if (other != voice)
            worst = std::max(worst, perfectMotionRank(from, into, pitch_at(other, onset - 1),
                                                      pitch_at(other, onset)));
        }
        return worst;
      };
      const auto augmented = [&](int cand) {
        return (before >= 0 && isAugmentedStep(before, cand, harmony, last.start_tick) ? 1 : 0) +
               (after >= 0 && isAugmentedStep(cand, after, harmony, next.start_tick) ? 1 : 0);
      };
      const auto accent_pairs = [&](int cand, Tick beat) {
        const bool seventh = hasSeventh(rule_helpers::chordAt(harmony, beat)->quality);
        const int bass = lowestSounding(with(cand), kVoices, beat);
        int pairs = 0;
        for (VoiceId other = 0; other < kVoices; ++other) {
          const int pitch = other == voice ? -1 : pitch_at(other, beat);
          if (pitch >= 0 &&
              !rule_helpers::isBassSensitiveConsonance(static_cast<std::uint8_t>(cand),
                                                       static_cast<std::uint8_t>(pitch),
                                                       static_cast<std::uint8_t>(bass)) &&
              !(seventh && in_declared_chord(cand, beat) && in_declared_chord(pitch, beat)))
            ++pairs;
        }
        return pairs;
      };
      const auto bass_fourth = [&](int cand, Tick beat) {
        const int bass = lowestSounding(with(cand), kVoices, beat);
        for (VoiceId line = 0; line < kVoices; ++line) {
          const int pitch = with(cand)(line, beat);
          if (pitch >= 0 && (pitch - bass) % 12 == interval::kPerfect4th)
            return true;
        }
        return false;
      };
      const auto refused_by = [&](int cand) {
        if (!in_line(cand))
          return EndKept::Line;
        if (dissonates(cand))
          return EndKept::Dissonance;
        if (motion(before, cand, last.start_tick) > motion(before, own, last.start_tick) ||
            motion(cand, after, next.start_tick) > motion(own, after, next.start_tick) ||
            augmented(cand) > augmented(own))
          return EndKept::Motion;
        if (std::any_of(beats.begin(), beats.end(), [&](Tick beat) {
              return rule_helpers::isStructuralAccent(harmony, beat) &&
                     accent_pairs(cand, beat) > accent_pairs(own, beat);
            }))
          return EndKept::Accent;
        const std::vector<Tick> tritones = bare_tritones(cand);
        if (std::any_of(
                beats.begin(), beats.end(),
                [&](Tick beat) { return bass_fourth(cand, beat) && !bass_fourth(own, beat); }) ||
            std::any_of(tritones.begin(), tritones.end(),
                        [&](Tick tick) { return !bare_tritone(own, tick); }))
          return EndKept::NewFault;
        return stands(cand) ? EndKept::StaysOnFourth : EndKept::Curable;
      };
      // The end is kept by the condition its best replacement breaks.
      EndKept reason = EndKept::Line;
      int best = -1;
      for (int cand = kLowest[voice]; cand <= kHighest[voice]; ++cand) {
        const EndKept refusal = cand == own ? EndKept::Line : refused_by(cand);
        if (refusal > reason) {
          reason = refusal;
          best = cand;
        }
      }
      ++tally->kept[static_cast<std::size_t>(reason)];
      EXPECT_NE(reason, EndKept::Curable) << where << " " << own << " could be " << best;
    }
  }
}

void expectEveryLineEndNamed(const LineEndTally& tally, FormType form) {
  const auto kept = [&](EndKept reason) { return tally.kept[static_cast<std::size_t>(reason)]; };
  std::printf(
      "[line-end] %-20s seeds=1-%u ends=%zu sixth-chord=%zu left=%zu (designed=%zu line=%zu "
      "dissonance=%zu "
      "motion=%zu accent=%zu new-fault=%zu on-fourth=%zu curable=%zu)\n",
      formTypeToString(form), kSeedCount, tally.ends, tally.in_sixth_chord, tally.left,
      kept(EndKept::Designed), kept(EndKept::Line), kept(EndKept::Dissonance),
      kept(EndKept::Motion), kept(EndKept::Accent), kept(EndKept::NewFault),
      kept(EndKept::StaysOnFourth), kept(EndKept::Curable));
  std::size_t named = 0;
  for (std::size_t count : tally.kept)
    named += count;
  EXPECT_GT(tally.ends, 0u) << formTypeToString(form);
  EXPECT_GT(tally.in_sixth_chord, 0u) << formTypeToString(form);
  EXPECT_GT(tally.left, 0u) << formTypeToString(form);
  EXPECT_EQ(tally.left, named) << formTypeToString(form);
  EXPECT_EQ(kept(EndKept::Curable), 0u) << formTypeToString(form);
}

// The bars the lowest line opens after a middle entry of its own that reaches the middle voice's
// floor, where their chord declares a seventh.
struct RaisedEntryTally {
  std::size_t examined = 0;
  std::size_t on_seventh = 0;  ///< Of those, bars the line opens on the seventh.
  std::size_t left = 0;        ///< Of those, sevenths that do not go down by step next.
  std::string sites;
};

// An entry set this high ends high as well, and the figuration after it takes its last tone over
// into the next bar. Where that tone is the seventh of the bar's chord it goes down by step.
void judgeRaisedEntries(const ComposeResult& result, const HarmonicPlan& harmony,
                        const std::string& cell_name, RaisedEntryTally* tally) {
  constexpr VoiceId kLowestLine = 2;
  constexpr int kMiddleFloor = 51;
  constexpr Tick kEntrySpan = 4 * kTicksPerBar;
  std::vector<std::size_t> line;
  for (std::size_t idx = 0; idx < result.notes.size(); ++idx) {
    if (result.notes[idx].voice == kLowestLine)
      line.push_back(idx);
  }
  std::sort(line.begin(), line.end(), [&](std::size_t before, std::size_t after) {
    return result.notes[before].start_tick < result.notes[after].start_tick;
  });
  const auto in_entry = [&](std::size_t pos) {
    return result.provenance[line[pos]].voice_intent == VoiceIntent::MiddleEntryCarrier;
  };
  for (std::size_t pos = 1; pos < line.size(); ++pos) {
    const NoteEvent& head = result.notes[line[pos]];
    if (head.start_tick % kTicksPerBar != 0 || !in_entry(pos - 1) ||
        result.provenance[line[pos]].voice_intent != VoiceIntent::FigurationCarrier)
      continue;
    bool raised = false;
    for (std::size_t back = pos;
         back-- > 0 && in_entry(back) &&
         result.notes[line[back]].start_tick + kEntrySpan >= head.start_tick;)
      raised = raised || result.notes[line[back]].pitch == kMiddleFloor;
    const ChordEvent* chord = rule_helpers::chordAt(harmony, head.start_tick);
    if (!raised || chord == nullptr || !hasSeventh(chord->quality))
      continue;
    ++tally->examined;
    if (head.pitch % 12 != (chord->root_pc + seventhOffset(chord->quality)) % 12)
      continue;
    ++tally->on_seventh;
    std::size_t next = pos + 1;
    while (next < line.size() && result.notes[line[next]].pitch == head.pitch)
      ++next;
    const int fall = next < line.size() ? static_cast<int>(head.pitch) -
                                              static_cast<int>(result.notes[line[next]].pitch)
                                        : 0;
    if (fall != 1 && fall != 2) {
      ++tally->left;
      tally->sites += cell_name + " tick " + std::to_string(head.start_tick) + "\n";
    }
  }
}

// --- Length axis -------------------------------------------------------------
//
// The sweep above composes every form at its natural length, and that one
// setting is not the shipped surface: a longer piece runs more episodes, more
// entries and more figuration, and its guards meet motion the natural length
// never produces. A fault that only appears once a form is stretched is
// therefore invisible to the ceilings above no matter how tight they are.
//
// This sweep re-measures the two forms whose figuration runs against theme
// entries -- the pairing that generates the length-dependent faults -- at every
// length the four scales and the longest request resolve to, and holds them to
// their own ceilings. It is a second axis over the same counter, not a second
// counter.

struct LengthCeiling {
  FormType form;
  std::size_t pin_structural_strict;
  std::size_t pin_strict;
  std::size_t pin_hidden;
  std::size_t pin_battuta;
  std::size_t pin_anti;
  // The worst single configuration, for the reason given on FormCeiling.
  std::size_t pin_cell_strict;
  std::size_t pin_cell_hidden;
  std::size_t pin_cell_battuta;
  std::size_t pin_cell_anti;
  // The pair successions examined, for the reason given on FormCeiling.
  std::size_t pin_successions;
  // Second inversions the bass parks on, for the reason given on FormCeiling.
  BassFourthPins pin_bass_fourth;
};

// RATCHET: as above, pinned exactly. Measured across every distinct shipped
// length x 4 characters x 2 modes x 8 seeds.
constexpr std::array<LengthCeiling, 2> kLengthCeilings = {{
    // The stretto choice is worth more on this axis than on the one above,
    // because a longer fugue states more strettos and every one of them is a
    // place where a canon configuration decides a parallel outright. Both
    // strict columns stay empty however far the form is stretched; the battuta
    // and anti-parallel columns grow with the length, which is what a longer
    // piece of the same counterpoint looks like.
    // Both columns fall here for the reason given on the form axis, and the
    // longer the piece the more of the fall is the realization-time repair:
    // subdividing a beat into sixteenths is what a longer span gives the
    // countersubject builder more room to do, so it is also where more of the
    // unjudged arrivals were.
    // The hidden column is one higher than the shorter axis leaves it, and that
    // one is the unmasking the form row describes rather than a fault the piece
    // gained: a stretched fugue holds more long subject tones, so it had more
    // ornaments sitting between skeleton pitches, and one of those pairs is a
    // hidden approach that only becomes adjacent once its ornament is gone. It is
    // the cheapest of the four classes and the form scores clear of the reference
    // envelope with it, which is why the exposure is worth more than the cover.
    // The dominant seventh pays off hardest on this axis, because a stretched
    // fugue passes through more dominants: all three fault columns fall together,
    // and the contrary one -- the dearest of the three by the corpus -- falls by
    // a fifth. Its worst cell comes down with it. What the form row pays as a
    // single extra battuta arrival is not paid here at all.
    // The ornament suppression on the form row is worth most on this axis for
    // the same reason: more length means more ornament sites, so more of them
    // were leaping onto a perfect interval. The battuta and contrary columns fall
    // by a tenth and a fifth of themselves, the worst battuta cell with them, and
    // the floor drops by the notes the suppressed expansions were.
    // The bass ranking against the fourth pays for itself hardest on this axis
    // in both directions: the hidden column rises by a third, and the battuta,
    // contrary and both worst cells all fall -- the contrary column by nearly
    // half. A stretched fugue passes through more bars where the bass is free to
    // choose, so both sides of the trade are larger, and by the corpus weighting
    // the two classes that fall cost several times what the one that rises does.
    // Reading a sustained bass across the span it holds rather than the beat it
    // is struck on reaches this form only through the countersubject's seam
    // arrival, which was the one anchor of a span that nothing judged. Every
    // fault column holds; the second inversions come down and the floor moves by
    // six pairs in three quarters of a million, which is the seam tone landing
    // where the next one can be sustained instead of restruck.
    // Across every length the spelling change costs proportionally less than it
    // does at the natural length: six more hidden approaches in three hundred,
    // and the contrary octave arrival tightens by twenty-five. A longer piece
    // spends more of itself in the home key, because the key areas are anchored
    // to the exposition and the development rather than scaled with the form.
    //
    // The varied returns read differently across the lengths than they do at the
    // natural one. Hidden and the fourths fall here where they changed there,
    // because a stretched fugue holds more episodes than the subject has limbs,
    // so the rotation spreads over material that used to repeat many times over
    // rather than four. What rises is the contrary pair -- battuta, the contrary
    // repeat, and both their worst cells -- which is the augmented final entry:
    // one long tone per length, and the longer the piece the more accompaniment
    // moves beneath it. The floor drops by the onsets that augmentation removes.
    //
    // Across the lengths the exposition rule gives and takes nothing: every
    // column falls, the contrary repeat by nearly a third and both worst cells
    // with it. A stretched fugue has the same one exposition as a short one, so
    // the rule's reach does not scale with the form -- what scales is the
    // development around it, which is why the proportional gain here is smaller
    // than on the form row while the direction is the same.
    //
    // The thinned episode reaches further here than on the form row, because a
    // stretched fugue is mostly development: the floor gives up two fifths of
    // itself and every column comes down with it, battuta by two thirds and
    // both its worst cells besides. The fourths fall by a fifth rather than
    // rising, which is the eighth-note episode bass -- the longer the piece the
    // more episodes it walks through.
    //
    // The rotating episode rest reaches further here for the reason the
    // thinning did: a stretched fugue is mostly development, so it holds more
    // episodes and more of them rest the bass. The floor rises by a
    // twenty-fifth, battuta falls by about as much with its worst cell, and the
    // fourths fall by twenty-one.
    //
    // Hidden approaches are the one column on this row that rises, by two, and
    // this is what they buy. With the bass out, the pair under examination is
    // the episode figuration against the middle voice rather than against the
    // bass, and those two bands sit close enough that their similar motion
    // arrives on a perfect interval more often than the outer pair's did. The
    // floor grows faster than the column does, so the rate falls even as the
    // count rises -- which is the shape this file warns a count read alone
    // cannot show -- and the cardinal columns stay at zero. What the two
    // approaches pay for is a bass that stops: the reference three-voice fugues
    // rest theirs for about a tenth of the piece, and this one rested it for
    // none of it.
    //
    // The countersubject's neighbour-turn beat pays for itself on this axis on
    // the approach columns and charges for it on the vertical one: hidden falls
    // by a tenth of itself and battuta by a twenty-fifth, the contrary repeat
    // does not move, and the second inversions rise by twenty-six. That is the
    // dearer class of the three by the corpus weighting, so the trade is stated
    // rather than assumed -- what it buys is not another column but the line
    // itself, the piece's one recurring counter-identity, which had spent close
    // to half of every note it sounded shaking between two pitches. At the
    // natural length the same change takes the second inversions DOWN by twelve;
    // only a stretched fugue, which restates the countersubject over more
    // entries, ends up paying for it here.
    //
    // The arched Spielfigur pays here the way it does on the form row: hidden
    // falls by a fourteenth, and battuta, the contrary repeat and the second
    // inversions each rise by a fiftieth or less. A stretched fugue is mostly
    // episode, so the figure states itself more often and both sides of the
    // trade grow together rather than one outrunning the other.
    //
    // The wave's escape reordering described on the form row costs this axis
    // seventeen hidden approaches, its largest single charge, and a stretched
    // fugue is where it would be: the wave IS the episode and the episode is
    // most of the piece. Against it the battuta column falls by twenty, the
    // fourths over a held bass by thirty-four, and the floor rises by
    // ninety-three -- the skip states a pitch where the reversal restated one.
    //
    // The pedal's running figure reaches a stretched fugue the way the rotating
    // rest does, and here it is a gain on every column at once: the hidden
    // approaches hold exactly, the battuta falls by seven, the contrary repeat by
    // eight, the fourths over a held bass by a hundred and four, and the floor
    // rises by twenty thousand. A third line that moves is a third line the other
    // two are measured against, so the sweep examines far more pairs and finds no
    // more faults among them.
    //
    // A snap-aligned natural length makes the medium fugue 88 bars, not 84: the
    // longer piece adds eight hidden approaches and removes ten battuta arrivals.
    // Minor 6th/7th spelled under the plan's chord: hidden 183 -> 145; battuta
    // 219 -> 247 (worst 4 -> 5), anti 14 -> 20, worst hidden 3 -> 4, fourths
    // 1667 -> 1834.
    // Pedal and stretto at every length, answer-interval restatement, minor v
    // under the v station: hidden 145 -> 200 (worst 4 -> 5), battuta 247 -> 287,
    // anti 20 -> 36 (worst 1 -> 2), fourths 1834 -> 1949, floor 493269 -> 486007.
    // Cadential trill on the real landing tone: its upper auxiliary is a fourth over the
    // held dominant on the beat grid, fourths 1949 -> 2615;
    // battuta 287 -> 286, anti 36 -> 32.
    // Same counter: fourths 2615 -> 1776.
    // Fugue generation changes: hidden 196 -> 183, battuta 272 -> 266, anti 32 -> 48,
    // successions 501386 -> 496714, fourths 1241 -> 1203. Then a change of measurement --
    // placement in the seed's rotated key, lengths deduplicated (Long and Full were both
    // 128 bars): hidden 183 -> 230, worst-cell hidden 5 -> 7.
    // Corpus entry schedule at every length: hidden 230 -> 203, battuta 266 -> 241,
    // anti 48 -> 46, worst-cell hidden 7 -> 4, successions 496714 -> 491595,
    // fourths 1203 -> 1270.
    // The wave's oscillation escape takes no tone with a worse perfect-motion fault than staying:
    // hidden 203 -> 201, battuta 241 -> 233, anti 46 -> 24, successions 491595 -> 491619.
    // Consecutive same-voice middle entries take the other subdivision for their free line:
    // hidden 201 -> 206, battuta 233 -> 246, anti 24 -> 12, worst-cell hidden 4 -> 6,
    // worst-cell anti 2 -> 1, successions 491619 -> 506777, fourths 1270 -> 1159.
    // A cadential six-four trill holds the fourth, then steps off it: successions 506777 -> 505961.
    // Figuration lines and seams relieved by the shared perfect-motion rank, never arriving
    // contrary on their perfect class, never leaving a fourth over a held bass: hidden 206 -> 138,
    // battuta 246 -> 176, anti 12 -> 0, worst-cell hidden 6 -> 4, battuta 4 -> 3, anti 1 -> 0,
    // successions 505961 -> 505835, fourths 1159 -> 1153.
    // A declared cadential six-four is judged by its composed resolution: held 924 -> 668
    // (256 exempt).
    // A unison is a battuta whichever line falls into it, as the validator reads the pair.
    // Ornament groups read as their authored tone: fourths 897 -> 916.
    // The ornament ceiling is the instrument's top read in the composed frame of the placed key:
    // successions 505829 -> 505847.
    // An ornament that brings a perfect-motion fault or a cross relation yields to its written
    // tone: successions 505847 -> 505612.
    // Hosting episodes chain two prepared suspensions through a stride of their sequence:
    // battuta 168 -> 166, fourths 916 -> 915, successions 505612 -> 502930.
    // Figuration takes delayed resolutions, one tone held over a strong beat:
    // hidden 138 -> 130, fourths held 723 -> 721, by leap 73 -> 75, successions 502930 -> 503299.
    // A line's last tone before a rest of two bars or less answers for its next onset too:
    // hidden 130 -> 103, battuta 166 -> 158, successions 503299 -> 503287.
    // A turn keeps its auxiliaries off a tritone with the bass:
    // successions 503287 -> 502144.
    // A seventh in the bass is prepared, steps down or gives way to another tone:
    // fourths held 721 -> 705, successions 502144 -> 502158.
    // A middle entry no octave fits takes the nearer one, and a line that stops moves off a
    // fourth over the bass where it can:
    // hidden 103 -> 86, fourths held 705 -> 602, successions 502158 -> 502183.
    // An ornament is not left on a dissonance a new bass brings:
    // successions 502183 -> 502295.
    // A trill reached by a seventh or a chromatic step opens on its written tone:
    // successions 502295 -> 502239.
    // A figuration's bar head that would strike no chord takes a clean scale tone:
    // battuta 158 -> 156, fourths held 602 -> 600, short steps 79 -> 75, other short 40 -> 39,
    // successions 502239 -> 501849. One count rises, hidden 86 -> 87: playful C sharp minor,
    // 128 bars, seed 7, bar 16.
    // A slide opens no fourth over a bass struck with it:
    // successions 501849 -> 501730.
    // A bar outside the compass is placed by the lines beside it, not by the bar alone:
    // hidden 87 -> 67, at most 2 in a cell where it was 4. One count rises, battuta 156 -> 158:
    // C# minor, playful and restless, in the 124-bar piece of seed 7, bar 102.
    // The answer states its harmony in its own key, and the countersubject is settled against the
    // statement it goes with:
    // hidden 67 -> 61, battuta 158 -> 162, fourths by short step 75 -> 84, by leap 75 -> 87,
    // other short 39 -> 36, successions 501730 -> 502200.
    // In minor the countersubject brings its leading tones to their tonic, and the figuration
    // beside it follows:
    // battuta 162 -> 151, fourths held 600 -> 590, short steps 84 -> 75, by leap 87 -> 83,
    // other short 36 -> 35, successions 502200 -> 502005. Hidden 61 -> 68, 2 -> 3 in one piece: in
    // one figure the bass takes the fifth under a leading tone, not that tone again.
    {FormType::Fugue, 0, 0, 68, 151, 0, 0, 3, 3, 0, 502005, {590, 75, 83, 35}},
    // The fugue half carries the same choices and the prelude half adds no true
    // parallel of its own at any length. Its hidden column is the one that rises
    // with the beat anchor's contrary tier reaching past the bar head, and the
    // succession floor drops with it: an anchor that moves off a contrary
    // arrival sometimes lands where the next tone can be sustained rather than
    // restruck, which is one fewer pair of consecutive onsets.
    // It drops again with the subject statements left bare, and unlike the fugue
    // row nothing is unmasked: this form's stretched fault columns all hold.
    // With the dominant spelled as a seventh the contrary column falls by nearly
    // two thirds and both worst cells come down, at the price of nine battuta
    // arrivals -- the same trade as the form row, at a far better rate, because
    // length gives the prelude's anchor chain more places to break a hidden
    // approach without answering it in the octave. The floor rises here rather
    // than dropping: fewer sustained repeats means more onset pairs to judge.
    // The ornament suppression then takes the battuta arrivals that trade bought
    // and a third of the contrary column besides, so both columns end below where
    // they stood before the seventh was spelled at all. The floor drops back for
    // the notes the suppressed expansions were.
    // The bass ranking takes every total column down here and the floor up with
    // them, at the price of one stretched configuration's battuta count. That
    // single worst cell is the whole cost on this row.
    // The countersubject's seam arrival then reaches this form the way it
    // reaches the fugue, and with the same shape: no fault column moves, the
    // second inversions fall, and the floor gives up six pairs in half a
    // million.
    // Same across lengths, and smaller still: two more hidden approaches in a
    // hundred and eighty, and the contrary octave arrival tightens by seven. The
    // prelude half carries no key area at all, so half of every piece here is
    // untouched however long it runs.
    //
    // The varied returns take hidden down by a twelfth and battuta by a twentieth
    // across the lengths, and leave the contrary repeat and every worst cell
    // where they stood. The fourths are the one column that rises, and by the
    // same amount the form row's does: the augmented final entry holds its tone
    // across the bass's next move, so a fourth beneath it waits a pair longer to
    // resolve. The floor falls with the onsets augmentation removes.
    //
    // Same again, and every column falls here too. The fourths come down by
    // seven per cent of where they stood, which is the bass-aware
    // countersubject reaching every length rather than only the natural one:
    // the exposition it is derived in is the same exposition however long the
    // piece runs, and the line it produces is restated at every later entry.
    //
    // The thinned episode reaches this form only at the stretched lengths. At
    // the natural one its fugue half holds a single development window, whose
    // episode is the last and keeps all three voices, so the form row above is
    // untouched; stretch it and the development grows episodes to thin. Every
    // column falls and the floor with them, in the same proportion the fugue
    // row shows over the half of each piece that is a fugue at all.
    //
    // The rotating episode rest reaches this form's fugue half only at the
    // stretched lengths, where it holds more than the single development window
    // the natural length gives it -- which is why the form row above is
    // untouched by it. Here every column falls: battuta by a thirteenth with
    // its worst cell, the fourths by twenty-seven, and the hidden approach the
    // fugue row pays does not appear at all, against a floor that rises.
    //
    // The same beat, and this form pays more of it than the fugue does: battuta
    // and the contrary repeat fall, while hidden rises by twelve with its worst
    // cell and the second inversions by fifteen. Its prelude half contributes
    // no counter-line at all, so the change reaches a smaller share of the
    // piece while the entries it does reach are packed into it more tightly.
    //
    // The arched Spielfigur takes this row's hidden column down by a seventh
    // and its worst hidden cell with it, and charges sixty-two second
    // inversions for it -- the largest single rise any of these rows carries.
    // This form spends the greatest share of itself in episode, and the figure
    // is what an episode is made of.
    //
    // The wave's escape reordering charges this row one hidden approach and one
    // contrary repeat, and drops the floor by sixty-one, against a battuta
    // column that falls by twelve and fourths that hold exactly. Its prelude
    // half runs the same wave as its fugue half, so the change reaches the whole
    // piece here rather than half of it, and the columns move in small amounts
    // in both directions instead of one of them carrying the trade.
    //
    // The pedal's running figure is the one place this form pays where the fugue
    // row is paid. Its prelude half never writes the two-voice episode the figure
    // lives in, so the gain arrives over a smaller share of the piece while the
    // approaches it adds land in the fugue half all the same: eight hidden ones,
    // and one more fourth over a held bass. Against that the battuta falls by two
    // and the floor rises by fifty-seven hundred, so measured per pair of onsets
    // the sweep examines, the hidden rate rises by about a sixteenth -- the count
    // grows mostly because there is more counterpoint to count. The trade is
    // stated rather than assumed: what buys it is a bass that runs at all, which
    // all but two of the reference organ fugues let theirs do.
    // Same spelling: hidden 113 -> 89; battuta 199 -> 217, anti 6 -> 13,
    // fourths 1087 -> 1193.
    // Same changes: hidden 89 -> 106, fourths 1193 -> 1262, floor 427684 -> 422035;
    // battuta 217 -> 214, anti 13 -> 10.
    // Cadential trill on the real landing tone: its upper auxiliary is a fourth over the
    // held dominant on the beat grid, fourths 1262 -> 1883;
    // hidden 106 -> 105, anti 10 -> 9.
    // Same counter: fourths 1883 -> 1189.
    // Fugue generation changes: hidden 103 -> 91, battuta 203 -> 205 (worst cell 3 -> 4),
    // anti 9 -> 21, successions 434617 -> 436657, fourths 765 -> 734. Then a change of
    // measurement -- placement in the seed's rotated key and the 128-bar request added:
    // hidden 91 -> 192, battuta 205 -> 286, anti 21 -> 37, worst-cell hidden 3 -> 5 and
    // anti 1 -> 2, successions 436657 -> 656886, fourths 734 -> 1020.
    // Corpus entry schedule at every length: hidden 192 -> 158, battuta 286 -> 219,
    // anti 37 -> 36, worst-cell hidden 5 -> 3, worst-cell battuta 4 -> 5,
    // successions 656886 -> 641318, fourths 1020 -> 1007.
    // The wave's oscillation escape takes no tone with a worse perfect-motion fault than staying:
    // hidden 158 -> 163, battuta 219 -> 201, anti 36 -> 22, successions 641318 -> 641329,
    // fourths 1007 -> 1000.
    // Consecutive same-voice middle entries take the other subdivision for their free line:
    // hidden 163 -> 179, battuta 201 -> 203, anti 22 -> 24, worst-cell hidden 3 -> 4,
    // successions 641329 -> 648541, fourths 1000 -> 945.
    // A cadential six-four trill holds the fourth, then steps off it: successions 648541 -> 647533.
    // Figuration lines and seams relieved by the shared perfect-motion rank, never arriving
    // contrary on their perfect class, never leaving a fourth over a held bass: hidden 179 -> 131,
    // battuta 203 -> 113, anti 24 -> 0, worst-cell battuta 5 -> 3, anti 2 -> 0,
    // fourths 945 -> 939.
    // A declared cadential six-four is judged by its composed resolution: held 752 -> 432
    // (320 exempt).
    // The final tonic sits on the lower C and the compass shift keeps the body bass in place:
    // hidden 131 -> 129, battuta 113 -> 114.
    // Ornament groups read as their authored tone: fourths 619 -> 649.
    // The ornament ceiling is the instrument's top read in the composed frame of the placed key:
    // successions 647533 -> 647575.
    // An ornament that brings a perfect-motion fault or a cross relation yields to its written
    // tone: successions 647575 -> 647348, and two composed battutas it had
    // covered sound: battuta 114 -> 116.
    // Hosting episodes chain two prepared suspensions through a stride of their sequence:
    // fourths 649 -> 647, successions 647348 -> 645748.
    // Figuration takes delayed resolutions, one tone held over a strong beat:
    // hidden 129 -> 124, battuta 116 -> 118, fourths 647 -> 641, successions 645748 -> 646159.
    // A line's last tone before a rest of two bars or less answers for its next onset too:
    // hidden 124 -> 121, battuta 118 -> 111, successions 646159 -> 646166.
    // A turn keeps its auxiliaries off a tritone with the bass:
    // successions 646166 -> 645729.
    // A seventh in the bass is prepared, steps down or gives way to another tone:
    // fourths held 472 -> 464, successions 645729 -> 645732.
    // A middle entry no octave fits takes the nearer one, and a line that stops moves off a
    // fourth over the bass where it can:
    // hidden 121 -> 111, fourths held 464 -> 428, successions 645732 -> 645746. One count rises,
    // battuta 111 -> 112: severe F sharp minor, 128 bars, seed 6, bar 54, a hidden octave before.
    // An ornament is not left on a dissonance a new bass brings:
    // successions 645746 -> 645794.
    // A trill reached by a seventh or a chromatic step opens on its written tone:
    // successions 645794 -> 645753. One count rises, hidden 111 -> 112: playful C sharp
    // major, 48 bars, seed 7, where the compass sets the bass an octave up under the trill.
    // A figuration's bar head that would strike no chord takes a clean scale tone:
    // fourths held 428 -> 421, short steps 56 -> 50, short leaps 87 -> 83,
    // successions 645753 -> 645669.
    // A slide opens no fourth over a bass struck with it:
    // successions 645669 -> 645637.
    // A bar outside the compass is placed by the lines beside it, not by the bar alone:
    // hidden 112 -> 66, at most 2 in a cell where it was 4. One count rises, battuta 112 -> 115:
    // D major, noble, restless and severe, in the 48-bar piece of seed 2, bar 42.
    // The answer states its harmony in its own key, and the countersubject is settled against the
    // statement it goes with:
    // hidden 66 -> 59, battuta 115 -> 111, fourths held 421 -> 416, short steps 50 -> 54,
    // by leap 83 -> 90, successions 645637 -> 646021.
    // In minor the countersubject brings its leading tones to their tonic, and the figuration
    // beside it follows:
    // fourths held 416 -> 397.
    {FormType::PreludeAndFugue, 0, 0, 59, 111, 0, 0, 2, 3, 0, 646021, {397, 54, 90, 26}},
}};

// Sweeps `entry`'s form at every shipped length and compares it against the row's pins.
void expectPinnedCountsAtEveryLength(const LengthCeiling& entry) {
  PerfectMotionCounts structural_total;
  PerfectMotionCounts total;
  std::size_t worst_strict = 0;
  std::size_t worst_hidden = 0;
  std::size_t worst_battuta = 0;
  std::size_t worst_anti = 0;
  BassFourthCounts bass_fourths;
  // The rules for a line's tail before a rest, and for the bar after a raised entry, are stated for
  // these two forms only.
  const bool judges_tails =
      entry.form == FormType::Fugue || entry.form == FormType::PreludeAndFugue;
  HeldDissonances held;
  LineEndTally line_ends;
  RaisedEntryTally raised_entries;
  test::ShippedSurface slice;
  slice.forms = {entry.form};
  slice.lengths = test::LengthAxis::Shipped;
  slice.seed_count = kSeedCount;
  const std::size_t composed_cells = test::sweepShippedCells(
      slice, [&](const test::ShippedCell& shipped_cell, const test::ProductGateResult& gate) {
        ASSERT_FALSE(gate.shipped.notes.empty()) << test::cellName(shipped_cell);
        structural_total.add(countPerfectMotion(gate.composed.notes));
        const PerfectMotionCounts cell = countPerfectMotion(gate.shipped.notes);
        total.add(cell);
        worst_strict = std::max(worst_strict, cell.strict());
        worst_hidden = std::max(worst_hidden, cell.hidden());
        worst_battuta = std::max(worst_battuta, cell.battuta);
        worst_anti = std::max(worst_anti, cell.anti_parallel);
        const SixFourJudgement six_four{gate.fixture.harmony.cadential_six_fours,
                                        gate.composed.notes};
        bass_fourths.add(
            countUnresolvedBassFourths(gate.shipped.notes, gate.shipped.provenance, &six_four));
        if (judges_tails) {
          held.add(gate.composed, test::cellName(shipped_cell));
          judgeLineEnds(gate.composed, gate.fixture.harmony, test::cellName(shipped_cell),
                        &line_ends);
          judgeRaisedEntries(gate.composed, gate.fixture.harmony, test::cellName(shipped_cell),
                             &raised_entries);
        }
      });
  if (judges_tails) {
    held.print(entry.form, "every length", kSeedCount);
    EXPECT_GT(held.total, 0u) << formTypeToString(entry.form);
    EXPECT_EQ(held.left, 0u) << held.sites;
    expectEveryLineEndNamed(line_ends, entry.form);
    std::printf("[raised-entry] %-20s seeds=1-%u examined=%zu on-seventh=%zu left=%zu\n",
                formTypeToString(entry.form), kSeedCount, raised_entries.examined,
                raised_entries.on_seventh, raised_entries.left);
    EXPECT_GT(raised_entries.examined, 0u) << formTypeToString(entry.form);
    EXPECT_EQ(raised_entries.left, 0u) << raised_entries.sites;
  }
  std::printf(
      "[counterpoint/length] %-20s structural=%zu par5=%zu par8=%zu hidden=%zu "
      "battuta=%zu anti=%zu | worst-cell strict=%zu hidden=%zu battuta=%zu anti=%zu | "
      "successions=%zu\n",
      formTypeToString(entry.form), structural_total.strict(), total.parallel_fifth,
      total.parallel_octave, total.hidden(), total.battuta, total.anti_parallel, worst_strict,
      worst_hidden, worst_battuta, worst_anti, total.successions);
  std::printf(
      "[bass-fourth] %-20s unresolved=%zu (held=%zu step=%zu leap=%zu other=%zu) / "
      "upper-samples=%zu | six-four exempt=%zu (%zu/%zu/%zu/%zu)\n",
      formTypeToString(entry.form), bass_fourths.unresolved, bass_fourths.held,
      bass_fourths.short_step, bass_fourths.short_leap, bass_fourths.short_other,
      bass_fourths.upper_samples, bass_fourths.sixFourExempted(), bass_fourths.six_four_exempt[0],
      bass_fourths.six_four_exempt[1], bass_fourths.six_four_exempt[2],
      bass_fourths.six_four_exempt[3]);
  EXPECT_EQ(structural_total.strict(), entry.pin_structural_strict)
      << formTypeToString(entry.form)
      << ": parallel perfect intervals in the composed counterpoint changed "
      << "the pinned count once the form is stretched (par5=" << structural_total.parallel_fifth
      << " par8=" << structural_total.parallel_octave << ")";
  EXPECT_EQ(total.strict(), entry.pin_strict)
      << formTypeToString(entry.form)
      << ": parallel perfect intervals differ from the pinned count once the "
      << "form is stretched (par5=" << total.parallel_fifth << " par8=" << total.parallel_octave
      << ")";
  EXPECT_EQ(total.battuta, entry.pin_battuta)
      << formTypeToString(entry.form) << ": battuta changed";
  EXPECT_EQ(total.hidden(), entry.pin_hidden) << formTypeToString(entry.form) << ": hidden changed";
  EXPECT_EQ(total.anti_parallel, entry.pin_anti)
      << formTypeToString(entry.form) << ": anti-parallel changed";
  expectBassFourthPins(bass_fourths, entry.pin_bass_fourth, entry.form,
                       "fourths above a parked bass changed at some length");
  EXPECT_EQ(worst_strict, entry.pin_cell_strict)
      << formTypeToString(entry.form) << ": one stretched configuration's parallel count changed";
  EXPECT_EQ(worst_hidden, entry.pin_cell_hidden)
      << formTypeToString(entry.form) << ": one stretched configuration's hidden count changed";
  EXPECT_EQ(worst_battuta, entry.pin_cell_battuta)
      << formTypeToString(entry.form) << ": one stretched configuration's battuta count changed";
  EXPECT_EQ(worst_anti, entry.pin_cell_anti)
      << formTypeToString(entry.form) << ": one stretched configuration's anti-parallel changed";
  EXPECT_EQ(total.successions, entry.pin_successions)
      << formTypeToString(entry.form) << ": the stretched sweep examines a different number of "
      << "pair successions";
  EXPECT_EQ(composed_cells, test::shippedRequestCells(slice).size())
      << formTypeToString(entry.form) << ": a stretched configuration did not ship";
}

TEST(ShippedCounterpointRatchet, PerfectMotionMatchesPinnedCountsAtEveryLength) {
  for (const LengthCeiling& entry : kLengthCeilings)
    expectPinnedCountsAtEveryLength(entry);
}

// RATCHET: as above, for the sectional forms, whose free section is laid out per bar of its own
// length, so its pedal, punctuation and register work reach bars the natural length never has.
//
// The succession counts read a closing trill that its line steps down into as opening from above,
// six strokes to a half note.
constexpr std::array<LengthCeiling, 2> kSectionalLengthCeilings = {{
    // An ornament that brings a perfect-motion fault or a cross relation yields to its written
    // tone: successions 295258 -> 295062.
    // A turn keeps its auxiliaries off a tritone with the bass:
    // successions 295062 -> 294864.
    // A trill reached by a seventh or a chromatic step opens on its written tone:
    // successions 294864 -> 294861.
    // A figuration's bar head that would strike no chord takes a clean scale tone:
    // successions 294861 -> 294879.
    // A slide opens no fourth over a bass struck with it:
    // successions 294879 -> 294726.
    // The answer states its harmony in its own key, and the countersubject is settled against the
    // statement it goes with:
    // hidden 41 -> 33, fourths held 56 -> 53, short steps 14 -> 24, other short 0 -> 4,
    // successions 294726 -> 294819.
    // In minor the countersubject brings its leading tones to their tonic, and the figuration
    // beside it follows:
    // fourths held 53 -> 54, short steps 24 -> 22.
    {FormType::ToccataAndFugue, 336, 336, 33, 1, 0, 7, 1, 1, 0, 294013, {54, 22, 0, 4}},
    // An ornament that brings a perfect-motion fault or a cross relation yields to its written
    // tone: successions 331183 -> 330229.
    // A turn keeps its auxiliaries off a tritone with the bass:
    // successions 330229 -> 330049.
    // A trill reached by a seventh or a chromatic step opens on its written tone:
    // successions 330049 -> 330085.
    // A figuration's bar head that would strike no chord takes a clean scale tone:
    // successions 330085 -> 330103.
    // A slide opens no fourth over a bass struck with it:
    // successions 330103 -> 329833.
    // A bar outside the compass is placed by the lines beside it, not by the bar alone:
    // hidden 59 -> 55.
    // The answer states its harmony in its own key, and the countersubject is settled against the
    // statement it goes with:
    // hidden 55 -> 34, fourths held 71 -> 69, short steps 26 -> 33, other short 0 -> 5,
    // successions 329833 -> 329842.
    // In minor the countersubject brings its leading tones to their tonic, and the figuration
    // beside it follows:
    // fourths held 69 -> 71, short steps 33 -> 31.
    {FormType::FantasiaAndFugue, 0, 0, 34, 1, 40, 0, 1, 1, 1, 328735, {71, 31, 0, 5}},
}};

TEST(ShippedCounterpointRatchet, SectionalFormsMatchPinnedCountsAtEveryLength) {
  for (const LengthCeiling& entry : kSectionalLengthCeilings)
    expectPinnedCountsAtEveryLength(entry);
}

// PIN: a line's last tone before a rest of under two bars resolves, by a step down, a dissonance
// that sounds on a beat and is held up to it over a bass that stays. Read over every shipped fugue
// of the natural length, sixteen seeds; `left` counts the tones that do not.
TEST(ShippedCounterpointRatchet, LinesResolveADissonanceOverTheBassBeforeAShortRest) {
  test::ShippedSurface slice;
  slice.forms = {FormType::Fugue};
  slice.lengths = test::LengthAxis::Natural;
  HeldDissonances held;
  test::sweepShippedCells(slice,
                          [&](const test::ShippedCell& cell, const test::ProductGateResult& gate) {
                            held.add(gate.composed, test::cellName(cell));
                          });
  held.print(FormType::Fugue, "natural length", slice.seed_count);
  EXPECT_GT(held.total, 1u);
  EXPECT_EQ(held.left, 1u) << held.sites;
}

// RATCHET: suspensions over seeds 1-4 at every shipped length, composed notes: the pieces that
// declare any and the installed figures. No two voices arrive by a perfect-motion fault at the
// preparation, the suspension or the resolution of one; a phrase end that offers no such figure
// keeps its figuration.
struct InstalledSuspensionPin {
  FormType form;
  std::size_t pin_pieces;
  std::size_t pin_installed;
};

constexpr std::array<InstalledSuspensionPin, 1> kInstalledSuspensionPins = {{
    {FormType::ChoralePrelude, 72, 170},
}};

TEST(ShippedCounterpointRatchet, InstalledSuspensionsArriveCleanAndMatchPinnedCounts) {
  for (const InstalledSuspensionPin& entry : kInstalledSuspensionPins) {
    std::size_t pieces = 0;
    std::size_t installed = 0;
    test::ShippedSurface slice;
    slice.forms = {entry.form};
    slice.seed_count = 4;
    test::sweepShippedCells(slice, [&](const test::ShippedCell& cell,
                                       const test::ProductGateResult& gate) {
      const std::vector<NoteEvent>& notes = gate.composed.notes;
      const std::vector<SuspensionPattern>& patterns = gate.fixture.material.suspension_patterns;
      pieces += patterns.empty() ? 0 : 1;
      for (const SuspensionPattern& pattern : patterns) {
        if (pattern.resume_tick == 0)
          continue;
        ++installed;
        const int approach =
            test::latestPitchBefore(notes, pattern.voice, pattern.preparation_tick);
        EXPECT_FALSE(approach >= 0 &&
                     std::abs(static_cast<int>(pattern.preparation_pitch) - approach) % 12 == 6)
            << test::cellName(cell) << " tick " << pattern.preparation_tick
            << ": the preparation is reached by a tritone";
        const int cantus = test::latestPitchBefore(notes, 1, pattern.preparation_tick + 1);
        const int bass = test::latestPitchBefore(notes, 2, pattern.preparation_tick + 1);
        EXPECT_NE((cantus - bass) % 12, 5)
            << test::cellName(cell) << " tick " << pattern.preparation_tick
            << ": the bass prepares a fourth under the cantus";
        for (const Tick arrival :
             {pattern.preparation_tick, pattern.suspension_tick, pattern.resolution_tick,
              pattern.resolution_tick + kTicksPerBeat}) {
          for (VoiceId upper = 0; upper < 3; ++upper) {
            for (VoiceId lower = upper + 1; lower < 3; ++lower) {
              EXPECT_EQ(perfectMotionRank(test::latestPitchBefore(notes, upper, arrival),
                                          test::latestPitchBefore(notes, upper, arrival + 1),
                                          test::latestPitchBefore(notes, lower, arrival),
                                          test::latestPitchBefore(notes, lower, arrival + 1)),
                        kMotionRankClean)
                  << test::cellName(cell) << " tick " << arrival << " voices "
                  << static_cast<int>(upper) << ", " << static_cast<int>(lower);
            }
          }
        }
      }
    });
    std::printf("[installed-suspension] %-20s pieces=%zu installed=%zu\n",
                formTypeToString(entry.form), pieces, installed);
    EXPECT_GT(installed, 0u) << formTypeToString(entry.form);
    EXPECT_EQ(pieces, entry.pin_pieces) << formTypeToString(entry.form);
    EXPECT_EQ(installed, entry.pin_installed) << formTypeToString(entry.form);
  }
}

// Where the last phrase end carries no figure, the bars leading to it are re-aimed at beats reached
// by a perfect-motion fault, leaving a fourth over a staying bass or striking a dissonance with it.
// What no trial clears is pinned: each of those beats keeps the fault its line was written with,
// none has one that re-aiming added, so the count may only fall. A last end whose figuration would
// still strike a dissonance on the beat before it carries its figure instead.
TEST(ShippedCounterpointRatchet, ClosingBeatsOfTheChoraleMatchPinnedFaults) {
  constexpr std::size_t kPinFaultedBeats = 50;
  constexpr int kClosingBars = 7;
  std::size_t examined = 0;
  std::size_t faulted = 0;
  test::ShippedSurface slice;
  slice.forms = {FormType::ChoralePrelude};
  slice.seed_count = 4;
  test::sweepShippedCells(slice, [&](const test::ShippedCell& cell,
                                     const test::ProductGateResult& gate) {
    const std::vector<NoteEvent>& notes = gate.composed.notes;
    const int bars = static_cast<int>(cell.request.target_bars);
    const Tick close = static_cast<Tick>(bars - 2) * kTicksPerBar;
    const auto strikes = [&](VoiceId voice, Tick tick) {
      return std::any_of(notes.begin(), notes.end(), [&](const NoteEvent& note) {
        return note.voice == voice && note.start_tick == tick;
      });
    };
    // Reached and left by a step.
    const auto passes = [&](VoiceId voice, Tick tick) {
      const int before = test::latestPitchBefore(notes, voice, tick);
      const int tone = test::latestPitchBefore(notes, voice, tick + 1);
      int after = tone;
      Tick next = std::numeric_limits<Tick>::max();
      for (const NoteEvent& note : notes) {
        if (note.voice == voice && note.start_tick > tick && note.start_tick < next) {
          next = note.start_tick;
          after = static_cast<int>(note.pitch);
        }
      }
      const auto step = [](int from, int to) { return from != to && std::abs(to - from) <= 2; };
      return step(before, tone) && step(tone, after);
    };
    const std::vector<SuspensionPattern>& patterns = gate.fixture.material.suspension_patterns;
    if (std::any_of(patterns.begin(), patterns.end(), [&](const SuspensionPattern& pattern) {
          return pattern.suspension_tick == close;
        }))
      return;
    for (Tick beat = static_cast<Tick>(bars - kClosingBars) * kTicksPerBar - 2 * kTicksPerBeat;
         beat < close; beat += kTicksPerBeat) {
      ++examined;
      int worst = kMotionRankClean;
      for (VoiceId upper = 0; upper < 3; ++upper) {
        for (VoiceId lower = upper + 1; lower < 3; ++lower) {
          worst =
              std::max(worst, perfectMotionRank(test::latestPitchBefore(notes, upper, beat),
                                                test::latestPitchBefore(notes, upper, beat + 1),
                                                test::latestPitchBefore(notes, lower, beat),
                                                test::latestPitchBefore(notes, lower, beat + 1)));
        }
      }
      const int bass = test::latestPitchBefore(notes, 2, beat + 1);
      const bool stays = test::latestPitchBefore(notes, 2, beat + kTicksPerBeat + 1) == bass;
      bool fourth = false;
      bool clash = false;
      for (VoiceId upper = 0; upper < 2; ++upper) {
        const int tone = test::latestPitchBefore(notes, upper, beat + 1);
        const int fall = tone - test::latestPitchBefore(notes, upper, beat + kTicksPerBeat + 1);
        fourth = fourth || (stays && (tone - bass) % 12 == 5 && fall != 1 && fall != 2);
        const bool struck = strikes(upper, beat) && strikes(2, beat) && !passes(upper, beat) &&
                            !passes(2, beat) &&
                            !rule_helpers::isConsonantAboveBass(static_cast<std::uint8_t>(tone),
                                                                static_cast<std::uint8_t>(bass));
        if (upper == 0 && beat + kTicksPerBeat == close)
          EXPECT_FALSE(struck) << test::cellName(cell) << " tick " << beat;
        clash = clash || struck;
      }
      faulted += worst != kMotionRankClean || fourth || clash ? 1 : 0;
    }
  });
  std::printf("[closing-beats] examined=%zu faulted=%zu\n", examined, faulted);
  EXPECT_GT(examined, 0u);
  EXPECT_EQ(faulted, kPinFaultedBeats);
}

}  // namespace
}  // namespace bach::composer
