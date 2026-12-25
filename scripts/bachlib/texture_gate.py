#!/usr/bin/env python3
"""Run the fugue texture gate over generated JSON.

The gate sweeps seed x form generation, computes texture metrics, and prints
a compact pass/fail summary.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import subprocess
import sys
import tempfile
from dataclasses import asdict, dataclass
from pathlib import Path
from typing import Any

from bachlib.common import (
    model_probability,
    model_probability_v2,
    model_probability_v2_length_invariant,
    score_generated,
)
from bachlib.phases import normalize_phase  # noqa: F401  (kept import surface aligned)
from bachlib.texture_metrics import compute_texture_metrics


REPO_ROOT = Path(__file__).resolve().parents[2]
DEFAULT_INDEX_JS = REPO_ROOT.parent / "bach-mcp" / "dist" / "index.js"

# The established gate-3 model-score threshold for fugue work. A generated piece
# clears gate-3 when bach-mcp's corpus model probability is at or above this
# value. Recorded on every case; enforced in passes_texture_gate only when the
# whole fugue sweep already clears it (see ENFORCE_MODEL_SCORE).
MODEL_SCORE_THRESHOLD = 0.80

# Whether a case's model scores participate in passes_texture_gate. The fugue
# sweep (seeds 1-20 x {fugue, prelude_and_fugue}) was measured against the corpus
# model: with the scalar-wave figuration / bass-support construction every case
# clears MODEL_SCORE_THRESHOLD (bare fugue >= 0.82, prelude_and_fugue >= 0.85), so
# the model score is enforced as part of passes_texture_gate. A case that was not
# scored (absent scorer) still passes on the model-score axes so an unavailable
# scorer cannot fabricate a failure (see passes_model_score). The flag covers
# both the v1 cross-entropy axis and the v2 KL axis.
ENFORCE_MODEL_SCORE = True

# Shared floor for the KL-divergence model probability (bach-mcp
# model_score_v2). The v2 model measures per-component KL divergence against
# the reference corpus with a probability scale anchored to the reference
# works' own p95 distance envelope (a real solo-cello prelude lands high in
# that envelope, degenerate interval-spam output near zero), so unlike the v1
# cross-entropy score it cannot be gamed by over-concentrating on common
# intervals. 0.70 is a conservative fallback for forms without an explicit
# floor; the per-form floors in FORM_THRESHOLDS are the measured 20-seed
# sweep minima minus a ~0.02 seed-noise margin and act as regression
# ratchets, not aspirational targets.
MODEL_SCORE_V2_THRESHOLD = 0.70

# Shared fallback floor for the length-invariant v2 probability
# (probability_length_invariant: the KL excess over the Bach prefix median at
# the same event count, so the value is comparable across --target-bars
# settings). The per-form floors in FORM_THRESHOLDS are regression ratchets
# calibrated on the 64-bar 20-seed sweep minima minus a ~0.02 seed-noise
# margin -- the weakest measured point of each form -- so they hold at every
# length (the default-length minima sit well above them). Unlike the raw v1 /
# v2 floors, this axis stays enforced under an explicit --target-bars.
MODEL_SCORE_V2_LENGTH_INVARIANT_THRESHOLD = 0.70


# Texture bands are calibrated against a corpus of 21 voice-separated Bach
# fugues (duration-weighted boundary sweep). The corpus p25 for the average
# number of simultaneously sounding voices normalises to ~1.97 for a 3-voice
# texture, and the weakest voice sounds for at least ~0.34 of the piece. The
# gate targets those p25 floors so generated fugues stay inside the corpus
# texture envelope rather than thinning to a two-voice texture.
MIN_AVG_ACTIVE_VOICES = 1.95
MIN_PIECE_VOICE_OCCUPANCY = 0.34

# Parallel perfect-fifth/octave ceiling. Measured against the same 21
# voice-separated reference fugues (form=fugue, track_type=voice) under the
# identical union-onset sampling as compute_parallel_counts: per-piece parallel
# counts span 0..12 (median 2), the residual being octave-doublings and
# union-onset sampling edge cases rather than true voice-leading errors. The
# ceiling is the corpus maximum (BWV549), so a generated fugue stays inside the
# corpus envelope on the cardinal parallel-5th/8th prohibition. Hidden perfects
# are recorded only (corpus hidden spans 4..49 and is not a hard prohibition).
MAX_PARALLEL_PERFECT_COUNT = 12


# Two-pitch shake ceiling. A line that keeps returning to the tone before last
# is oscillating between two pitches instead of moving, and four or more such
# notes in a row read as a shake rather than as a line.
#
# The share is taken per (voice, voice_intent), not per voice. A generated voice
# mixes a subject that never shakes with an accompaniment that may do little
# else, and that mixture sat inside the corpus band while the accompaniment
# alone was at 46% -- the aggregate hides the very case this axis exists to
# catch. Each intent is one sustained line character, which is what a corpus
# voice is.
#
# The ceiling depends on how long the line is, because the share does. A short
# line has room for one figure and little else, so a single ordinary shake fills
# a large fraction of it; over the reference fugues (form=fugue,
# track_type=voice) the ninety-fifth percentile of the share falls from 58% over
# a twenty-four-note window to 31% over a whole voice, monotonically. Judging a
# twenty-four-note accompaniment span against the whole-voice figure reports a
# defect the corpus itself commits at that length several times in a hundred.
# The table is that percentile curve, sampled and interpolated between; the
# percentile is the ninety-fifth and not the maximum because the maximum is
# degenerate at the short end -- one figure can fill a whole short window, so
# the corpus maximum there is 100%.
#
# Lines shorter than MIN_ALTERNATION_LINE_NOTES are not judged at all: a handful
# of notes cannot establish a habit, and one figure would read as the whole
# line.
#
# The generated side is read without its ornaments, which makes the comparison
# strictly conservative: the corpus files realize the ornaments their sources
# notate, so whatever trills they contain are counted against the corpus and
# not against the product.
ALTERNATION_CEILING_CURVE: tuple[tuple[int, float], ...] = (
    (24, 0.583),
    (36, 0.500),
    (48, 0.479),
    (72, 0.431),
    (96, 0.396),
    (144, 0.368),
    (192, 0.354),
    (288, 0.326),
    (384, 0.311),
)
MIN_ALTERNATION_LINE_NOTES = 24


def alternation_ceiling(line_notes: int) -> float:
    """Largest shake share a line of ``line_notes`` notes may take.

    Piecewise-linear over ALTERNATION_CEILING_CURVE, flat outside its ends.
    """
    if line_notes <= ALTERNATION_CEILING_CURVE[0][0]:
        return ALTERNATION_CEILING_CURVE[0][1]
    if line_notes >= ALTERNATION_CEILING_CURVE[-1][0]:
        return ALTERNATION_CEILING_CURVE[-1][1]
    for (low, low_share), (high, high_share) in zip(
        ALTERNATION_CEILING_CURVE, ALTERNATION_CEILING_CURVE[1:]
    ):
        if low <= line_notes <= high:
            span = high - low
            return low_share + (high_share - low_share) * (line_notes - low) / span
    raise AssertionError("alternation ceiling curve is not monotone in line length")


# Fraction of num_voices that the tick-weighted average active-voice count must
# reach when a form has no explicit min_avg_active. Shared with the fugue gate:
# 0.66 x 3 = 1.98, close to the historical MIN_AVG_ACTIVE_VOICES floor.
AVG_ACTIVE_VOICE_FRACTION = 0.66


@dataclass(frozen=True)
class FormThresholds:
    """Per-form texture targets and whether they gate the exit code.

    A form is enforced when a failure on any of its axes flips the exit code.
    The fugue forms and the four texture-uplift forms (toccata_and_fugue,
    fantasia_and_fugue, passacaglia, chorale_prelude) are enforced; an unknown
    or synthetic form can be left informational so its axes are measured and
    reported but never cause a FAIL verdict or a nonzero exit. Common floors
    (avg-active vs voice count, all-voice piece occupancy, repeated-run,
    parallel, model score) are derived per form in GateCase, so only the
    form-specific axes live here.

    @field min_avg_active Form-specific floor on the tick-weighted average of
        simultaneously sounding voices. None falls back to the voice-count
        floor (0.66 x num_voices) shared with the fugue gate.
    @field max_mono_ratio Ceiling on the duration-weighted fraction of the
        piece that is monophonic. None disables the mono axis.
    @field require_v1_v2_occupancy When True, V1 and V2 piece occupancy must
        each be at least 0.5 (toccata's dramatic-but-not-thin requirement).
    @field min_final_quarter_avg_active When set, the final quarter of the
        piece (by tick span) must average at least this many active voices.
    @field model_score_threshold Form-specific gate-3 model-score floor. None
        falls back to the shared MODEL_SCORE_THRESHOLD (0.80); the sectional
        fantasia uses its established 0.78 closure threshold.
    @field model_score_v2_threshold Form-specific floor on the KL-model
        probability (model_score_v2). None falls back to the shared
        MODEL_SCORE_V2_THRESHOLD; the explicit values are 20-seed sweep
        minima minus a seed-noise margin (regression ratchets).
    @field model_score_v2_length_invariant_threshold Form-specific floor on
        the length-invariant v2 probability. None falls back to the shared
        MODEL_SCORE_V2_LENGTH_INVARIANT_THRESHOLD; the explicit values are
        the 64-bar 20-seed sweep minima minus a seed-noise margin, the
        weakest measured point per form, so the ratchet holds at every
        --target-bars setting.
    @field min_piece_voice_occupancy Form-specific floor on the weakest
        voice's piece-relative occupancy. None falls back to the shared
        MIN_PIECE_VOICE_OCCUPANCY (calibrated on continuous fugue textures);
        a form whose inner voice is episodic by design (goldberg's canon
        follower) pins its own design value instead.
    @field max_compass_violations Ceiling on notes outside the organ compass
        (texture_metrics.compass_violation_count). None disables the compass
        axis; it is set for the organ forms only, since the compass is the
        organ's.
    @field enforced When True, failures flip the exit code; otherwise the form
        is informational only.
    """

    min_avg_active: float | None = None
    max_mono_ratio: float | None = None
    require_v1_v2_occupancy: bool = False
    min_final_quarter_avg_active: float | None = None
    model_score_threshold: float | None = None
    model_score_v2_threshold: float | None = None
    model_score_v2_length_invariant_threshold: float | None = None
    min_piece_voice_occupancy: float | None = None
    max_compass_violations: int | None = None
    enforced: bool = True


# Fantasia-and-fugue layout the mono ceiling is derived from: the subject
# statement that opens the fugue tail, and the default-scale piece length.
# test_texture_gate_form_table compares both with the C++ definitions.
FANTASIA_DUX_BARS = 4
FANTASIA_DEFAULT_BARS = 32

# Fewest middle entries an entry plan can be periodic over: two intervals need
# three entries. The fugue builder spaces its entries from the corpus interval
# table at every length, so the axis applies from this count on.
ENTRY_PLAN_MIN_ENTRIES = 3


# Texture targets per form. Fugue forms use the historical enforced gate
# (min_avg_active falls back to the voice-count floor, no mono ceiling). The
# four non-fugue forms carry the texture-uplift targets; their builders now
# clear every axis on seeds 1-20, so they are enforced alongside the fugue
# forms (their threshold values are unchanged from the informational baseline).
FORM_THRESHOLDS: dict[str, FormThresholds] = {
    # Fugue forms keep the historical enforced floor (1.95) exactly; the
    # voice-count floor is not applied to them so their enforcement is
    # byte-identical to the original gate.
    "fugue": FormThresholds(
        max_compass_violations=0,
        min_avg_active=MIN_AVG_ACTIVE_VOICES,
        model_score_v2_threshold=0.78,
        model_score_v2_length_invariant_threshold=0.79,
        enforced=True,
    ),
    "prelude_and_fugue": FormThresholds(
        max_compass_violations=0,
        min_avg_active=MIN_AVG_ACTIVE_VOICES,
        model_score_v2_threshold=0.85,
        model_score_v2_length_invariant_threshold=0.77,
        enforced=True,
    ),
    "toccata_and_fugue": FormThresholds(
        max_compass_violations=0,
        min_avg_active=2.1,
        max_mono_ratio=0.25,
        require_v1_v2_occupancy=True,
        model_score_v2_threshold=0.76,
        model_score_v2_length_invariant_threshold=0.75,
        enforced=True,
    ),
    "fantasia_and_fugue": FormThresholds(
        max_compass_violations=0,
        min_avg_active=2.3,
        # The fugue tail opens with the dux alone for its whole four-bar
        # statement; pin that authored proportion of the default length.
        max_mono_ratio=FANTASIA_DUX_BARS / FANTASIA_DEFAULT_BARS,
        model_score_threshold=0.78,
        model_score_v2_threshold=0.82,
        model_score_v2_length_invariant_threshold=0.76,
        enforced=True,
    ),
    "passacaglia": FormThresholds(
        max_compass_violations=0,
        min_avg_active=2.2,
        # The opening third is the deliberately unaccompanied immutable
        # ground-bass statement.  Pin that authored proportion exactly so a
        # longer collapse still fails without rejecting the intended design.
        max_mono_ratio=1.0 / 3.0,
        min_final_quarter_avg_active=2.5,
        model_score_v2_threshold=0.84,
        model_score_v2_length_invariant_threshold=0.77,
        enforced=True,
    ),
    "chorale_prelude": FormThresholds(
        max_compass_violations=0,
        min_avg_active=2.5,
        max_mono_ratio=0.05,
        # Recalibrated after the cadence/ornament remediation against the
        # recorded seed-1..20 product sweep (minimum 0.7848).
        model_score_threshold=0.78,
        model_score_v2_threshold=0.81,
        model_score_v2_length_invariant_threshold=0.76,
        enforced=True,
    ),
    # The remaining forms previously fell through to the default (enforced,
    # fugue-style) entry; they are listed explicitly to carry their KL-model
    # floors. All other fields keep the default-entry semantics.
    "trio_sonata": FormThresholds(
        max_compass_violations=0,
        model_score_v2_threshold=0.84,
        model_score_v2_length_invariant_threshold=0.81,
        enforced=True,
    ),
    # Cello and goldberg sit far below the shared invariant fallback at 64
    # bars (the known long-form gaps: cello's all-sixteenth duration surface
    # vs the full-corpus reference, goldberg's variation-suite texture); their
    # explicit ratchets pin the measured floor so further regression fails
    # while the gap itself stays an improvement target, not a gate target.
    "cello_prelude": FormThresholds(
        model_score_v2_threshold=0.83,
        model_score_v2_length_invariant_threshold=0.58,
        enforced=True,
    ),
    "chaconne": FormThresholds(
        # Recalibrated after the tonic-coda remediation against the recorded
        # seed-1..20 product sweep (minimum 0.7935).
        model_score_threshold=0.79,
        model_score_v2_threshold=0.89,
        model_score_v2_length_invariant_threshold=0.75,
        enforced=True,
    ),
    # Goldberg's middle voice is the canon follower only (the variation suite
    # is two-voice with one three-voice canon block by design), so the
    # fugue-calibrated occupancy floor does not apply; 0.10 pins the design
    # value (0.15) with margin so the voice vanishing entirely still fails.
    "goldberg_variations": FormThresholds(
        # The real aria/canon/coda product path differs materially from the
        # former two-note placeholder baseline.  These ratchets are the
        # post-remediation seed-1..20 minima (0.5752 / 0.5513) rounded down,
        # while the structural voice/occupancy axes remain independently hard.
        model_score_v2_threshold=0.57,
        model_score_v2_length_invariant_threshold=0.55,
        min_piece_voice_occupancy=0.10,
        enforced=True,
    ),
}

# Planned voice counts, one per shipped form. These are deliberately independent
# of the emitted notes: deriving the target from the voices that happened to
# appear makes a completely missing voice invisible to the gate. The demo's
# per-form table and the C++ FormSpec table are checked against this one by
# scripts/tests/test_texture_gate_form_table.py.
FORM_EXPECTED_VOICES: dict[str, int] = {
    "fugue": 3,
    "prelude_and_fugue": 3,
    "trio_sonata": 3,
    "chorale_prelude": 3,
    "toccata_and_fugue": 3,
    "passacaglia": 3,
    "fantasia_and_fugue": 3,
    "cello_prelude": 1,
    "chaconne": 3,
    "goldberg_variations": 3,
}
SHIPPED_FORMS = tuple(FORM_EXPECTED_VOICES)


def expand_forms(forms: list[str]) -> list[str]:
    """Expand the documented ``all`` selector and remove duplicates."""
    expanded: list[str] = []
    for form in forms:
        candidates = SHIPPED_FORMS if form == "all" else (form,)
        for candidate in candidates:
            if candidate not in expanded:
                expanded.append(candidate)
    return expanded


def thresholds_for(form: str) -> FormThresholds:
    """Return the texture targets for `form`.

    Unknown forms default to the enforced fugue-style gate (voice-count floor,
    no mono ceiling) so a new form is never silently treated as informational.
    """
    return FORM_THRESHOLDS.get(form, FormThresholds(enforced=True))


@dataclass
class GateCase:
    form: str
    seed: int
    generated: bool
    # The --target-bars the case was generated with (None = the form's default
    # snap length). Every per-form floor except the length-invariant model
    # axis was calibrated on the default-length sweep, so under an explicit
    # target_bars those floors are recorded but not enforced; the enforced set
    # is then the length-independent corpus prohibitions (repeated-run,
    # parallel ceiling, all-voices-sound) plus the length-invariant floor.
    target_bars: int | None = None
    max_active_voices: int = 0
    avg_active_voices: float = 0.0
    mono_ratio: float = 0.0
    # Number of distinct voices actually present in the generated output.
    num_voices: int = 0
    # Planned voice count. evaluate_generated_json supplies the shipped-form
    # value explicitly; synthetic GateCases fall back through voice_count_target.
    expected_voices: int | None = None
    max_silence_ratio: float = 0.0
    v2_silence_ratio: float = 1.0
    max_repeated_run: int = 0
    # Worst per-line two-pitch-shake share, the amount by which the worst line
    # overshoots the ceiling for its OWN length, and the full per-line maps of
    # both (keyed "v<voice>/<intent>"). The axis reads the excess, not the
    # share -- see ALTERNATION_CEILING_CURVE. The share is kept because it is
    # what a reader compares against the corpus figures.
    max_alternation_share: float = 0.0
    max_alternation_excess: float = 0.0
    alternation_shares: dict[str, float] | None = None
    alternation_excesses: dict[str, float] | None = None
    compass_violation_count: int = 0
    register_overlap_ratio: float = 0.0
    # Per-voice fraction of the whole piece (sounding_time / piece_total_ticks),
    # keyed by voice id, plus the minimum across voices. This is piece-relative,
    # distinct from the window-relative silence_ratio in texture_metrics.
    piece_voice_occupancy: dict[int, float] | None = None
    min_piece_voice_occupancy: float = 0.0
    # Tick-weighted average active voices over the final quarter of the span.
    final_quarter_avg_active: float = 0.0
    middle_entry_bars: list[int] | None = None
    entry_intervals: list[int] | None = None
    entry_plan_nonperiodic: bool = False
    fortspinnung_span_count: int = 0
    stretto_span_count: int = 0
    # Parallel / hidden perfect fifth+octave counts (union-onset sampling). The
    # parallel count is gated against the corpus ceiling; the hidden count is
    # recorded only (informational).
    parallel_perfect_count: int = 0
    hidden_perfect_count: int = 0
    # bach-mcp corpus model probability ("gate-3"). -1.0 marks "not scored"
    # (the scorer was unavailable, e.g. bach-mcp / node missing); such cases do
    # not gate on the model score so an absent scorer cannot mask a texture fail.
    model_score: float = -1.0
    # KL-divergence model probability (bach-mcp model_score_v2). Gated against
    # the form's model_score_v2_threshold (MODEL_SCORE_V2_THRESHOLD fallback);
    # -1.0 marks "not scored" and does not gate, mirroring model_score.
    model_score_v2: float = -1.0
    # Length-invariant v2 probability (excess over Bach-at-same-event-count).
    # Comparable across --target-bars settings; gated against the form's
    # 64-bar-calibrated ratchet floor at every length (-1.0 = not scored,
    # does not gate, mirroring the other model axes).
    model_score_v2_length_invariant: float = -1.0
    error: str = ""
    # True when the CLI declined the form/character pairing as a documented
    # configuration refusal; such a case is listed, never gated.
    refused: bool = False

    @property
    def thresholds(self) -> FormThresholds:
        return thresholds_for(self.form)

    @property
    def enforced(self) -> bool:
        """Whether this form's verdict participates in the exit code."""
        return self.thresholds.enforced

    @property
    def voice_count_target(self) -> int:
        """Planned voice count used by every completeness-dependent axis."""
        if self.expected_voices is not None:
            return self.expected_voices
        return FORM_EXPECTED_VOICES.get(self.form, self.num_voices)

    @property
    def min_avg_active(self) -> float:
        """Effective average-active floor.

        The voice-count floor (0.66 x num_voices) is a common floor for every
        form. A form-specific target raises it further; the fugue forms pin the
        explicit value at the historical 1.95 and the voice-count floor is not
        applied to them so their enforcement is unchanged.
        """
        explicit = self.thresholds.min_avg_active
        if self.form in ("fugue", "prelude_and_fugue"):
            return explicit if explicit is not None else MIN_AVG_ACTIVE_VOICES
        floor = AVG_ACTIVE_VOICE_FRACTION * self.voice_count_target
        if explicit is None:
            return floor
        return max(explicit, floor)

    @property
    def model_scored(self) -> bool:
        return self.model_score >= 0.0

    @property
    def passes_model_score(self) -> bool:
        """Whether the model score satisfies the gate-3 threshold.

        True when enforcement is off, when the case was not scored (absent
        scorer must not fabricate a failure), or when the recorded probability
        is at or above the form's model threshold (MODEL_SCORE_THRESHOLD
        unless the form declares its own).
        """
        if not ENFORCE_MODEL_SCORE:
            return True
        if not self.model_scored:
            return True
        threshold = self.thresholds.model_score_threshold
        if threshold is None:
            threshold = MODEL_SCORE_THRESHOLD
        return self.model_score >= threshold

    @property
    def model_scored_v2(self) -> bool:
        return self.model_score_v2 >= 0.0

    @property
    def passes_model_score_v2(self) -> bool:
        """Whether the KL-model probability satisfies the form's v2 floor.

        Mirrors passes_model_score: True when enforcement is off or the case
        was not v2-scored (an absent or pre-v2 scorer must not fabricate a
        failure); otherwise the recorded v2 probability must reach the form's
        floor (MODEL_SCORE_V2_THRESHOLD unless the form declares its own).
        """
        if not ENFORCE_MODEL_SCORE:
            return True
        if not self.model_scored_v2:
            return True
        threshold = self.thresholds.model_score_v2_threshold
        if threshold is None:
            threshold = MODEL_SCORE_V2_THRESHOLD
        return self.model_score_v2 >= threshold

    @property
    def model_scored_v2_length_invariant(self) -> bool:
        return self.model_score_v2_length_invariant >= 0.0

    @property
    def passes_model_score_v2_length_invariant(self) -> bool:
        """Whether the length-invariant v2 probability reaches the form's floor.

        Mirrors passes_model_score_v2 (enforcement off or an unscored case
        passes); the floor is the form's 64-bar-calibrated ratchet
        (MODEL_SCORE_V2_LENGTH_INVARIANT_THRESHOLD fallback). Because the
        value is length-comparable by construction, the same floor gates the
        default-length sweep and any explicit --target-bars run.
        """
        if not ENFORCE_MODEL_SCORE:
            return True
        if not self.model_scored_v2_length_invariant:
            return True
        threshold = self.thresholds.model_score_v2_length_invariant_threshold
        if threshold is None:
            threshold = MODEL_SCORE_V2_LENGTH_INVARIANT_THRESHOLD
        return self.model_score_v2_length_invariant >= threshold

    @property
    def passes_parallel(self) -> bool:
        """Whether the parallel perfect-5th/8th count is within the corpus ceiling."""
        return self.parallel_perfect_count <= MAX_PARALLEL_PERFECT_COUNT

    def axis_results(self) -> dict[str, bool]:
        """Per-axis pass/fail map for this case, keyed by axis name.

        Every axis is evaluated for every form regardless of enforcement; the
        report shows the full map for both enforced and informational forms.
        Axes that do not apply to a form (no mono ceiling, no final-quarter
        floor, etc.) are omitted rather than reported as a pass.

        Under an explicit --target-bars the default-length-calibrated floors
        (raw v1/v2 model floors, texture-shape targets) are omitted from the
        map: their values were measured on the default snap lengths and a
        longer piece shifts the form's structural proportions (e.g. the
        toccata's free-section share), which is not a regression. The
        length-independent corpus prohibitions and the length-invariant model
        floor remain, so a --target-bars sweep still gates on real quality.
        """
        thresholds = self.thresholds
        occupancy_floor = (
            thresholds.min_piece_voice_occupancy
            if thresholds.min_piece_voice_occupancy is not None
            else MIN_PIECE_VOICE_OCCUPANCY
        )
        results: dict[str, bool] = {
            "generated": self.generated,
            "max_active_voices": self.max_active_voices == self.voice_count_target,
            "max_repeated_run": self.max_repeated_run <= 4,
            "alternation_share": self.max_alternation_excess <= 0.0,
            "parallel_perfect": self.passes_parallel,
            "model_score_v2_length_invariant": (
                self.passes_model_score_v2_length_invariant
            ),
        }
        if thresholds.max_compass_violations is not None:
            results["compass"] = (
                self.compass_violation_count <= thresholds.max_compass_violations
            )
        # Periodicity is undefined below two entry intervals, so the axis is
        # omitted there rather than reported as a pass.
        if len(self.middle_entry_bars or []) >= ENTRY_PLAN_MIN_ENTRIES:
            results["entry_plan_nonperiodic"] = self.entry_plan_nonperiodic
        if self.target_bars is not None:
            return results
        results["avg_active_voices"] = self.avg_active_voices >= self.min_avg_active
        results["min_piece_voice_occupancy"] = (
            self.min_piece_voice_occupancy >= occupancy_floor
        )
        results["model_score"] = self.passes_model_score
        results["model_score_v2"] = self.passes_model_score_v2
        # The v2 silence axis measures the THIRD voice starving and only
        # applies to 3-voice textures (voice id 2 does not exist in a solo or
        # two-voice form; the occupancy floor guards those voices instead).
        # The mono-ratio ceiling supersedes it for the uplift forms.
        if thresholds.max_mono_ratio is None:
            if self.voice_count_target >= 3:
                results["v2_silence_ratio"] = self.v2_silence_ratio <= 0.25
        else:
            results["mono_ratio"] = self.mono_ratio <= thresholds.max_mono_ratio
        if thresholds.require_v1_v2_occupancy:
            occupancy = self.piece_voice_occupancy or {}
            results["v1_v2_occupancy"] = (
                occupancy.get(1, 0.0) >= 0.5 and occupancy.get(2, 0.0) >= 0.5
            )
        if thresholds.min_final_quarter_avg_active is not None:
            results["final_quarter_avg_active"] = (
                self.final_quarter_avg_active >= thresholds.min_final_quarter_avg_active
            )
        return results

    @property
    def passes_all_axes(self) -> bool:
        """Whether every applicable axis passes (regardless of enforcement)."""
        return self.generated and all(self.axis_results().values())

    @property
    def passes_texture_gate(self) -> bool:
        """Exit-code verdict: True unless an enforced form fails an axis.

        Informational forms always return True here so they cannot flip the
        exit code; their per-axis detail is still recorded via axis_results.
        """
        if self.refused or not self.enforced:
            return True
        return self.passes_all_axes

    def to_dict(self) -> dict[str, Any]:
        data = asdict(self)
        data["num_voices"] = self.num_voices
        data["voice_count_target"] = self.voice_count_target
        data["enforced"] = self.enforced
        data["min_avg_active"] = self.min_avg_active
        data["axis_results"] = self.axis_results()
        data["passes_all_axes"] = self.passes_all_axes
        data["passes_texture_gate"] = self.passes_texture_gate
        data["passes_parallel"] = self.passes_parallel
        data["model_scored"] = self.model_scored
        data["passes_model_score"] = self.passes_model_score
        data["model_scored_v2"] = self.model_scored_v2
        data["passes_model_score_v2"] = self.passes_model_score_v2
        data["model_scored_v2_length_invariant"] = self.model_scored_v2_length_invariant
        data["passes_model_score_v2_length_invariant"] = (
            self.passes_model_score_v2_length_invariant
        )
        data["verdict"] = (
            "enforced" if self.enforced else "informational"
        )
        return data


def _read_notes(generated_json: Path) -> list[dict[str, int]]:
    with generated_json.open(encoding="utf-8") as handle:
        data = json.load(handle)
    notes = data.get("notes", [])
    if not isinstance(notes, list):
        raise ValueError(f"{generated_json} does not contain a notes array")
    return notes


def _read_provenance(generated_json: Path) -> list[dict[str, Any]]:
    provenance_json = generated_json.with_name(
        generated_json.name.replace(".generated.json", ".provenance.json")
    )
    if not provenance_json.exists():
        return []
    with provenance_json.open(encoding="utf-8") as handle:
        data = json.load(handle)
    provenance = data.get("notes", [])
    if not isinstance(provenance, list):
        raise ValueError(f"{provenance_json} does not contain a notes array")
    return provenance


def compute_entry_plan_metrics(
    notes: list[dict[str, int]], provenance: list[dict[str, Any]]
) -> tuple[list[int], list[int], bool]:
    by_span: dict[int, int] = {}
    for note, prov in zip(notes, provenance):
        if prov.get("voice_intent") != "MiddleEntryCarrier":
            continue
        span_id = int(prov["span_id"])
        start_tick = int(note["start_tick"])
        by_span[span_id] = min(by_span.get(span_id, start_tick), start_tick)
    bars = sorted({tick // 1920 for tick in by_span.values()})
    intervals = [right - left for left, right in zip(bars, bars[1:])]
    nonperiodic = len(intervals) >= 2 and any(interval != intervals[0] for interval in intervals[1:])
    return bars, intervals, nonperiodic


def _voice_note_table(notes: list[dict[str, int]]) -> dict[int, list[tuple[int, int, int]]]:
    """Group notes into voice -> onset-sorted (start, end, pitch) intervals.

    Operates on the generated.v1 shape (``start_tick`` / ``duration`` /
    ``voice`` / ``pitch``). Pure and order-independent.
    """
    table: dict[int, list[tuple[int, int, int]]] = {}
    for note in notes:
        voice = int(note["voice"])
        start = int(note["start_tick"])
        end = start + int(note["duration"])
        table.setdefault(voice, []).append((start, end, int(note["pitch"])))
    for voice in table:
        table[voice].sort()
    return table


# Voice intents that state the theme. A voice has not entered a fugue until one
# of them sounds; anything it plays before that is accompaniment.
THEMATIC_INTENTS = frozenset({"SubjectCarrier", "AnswerCarrier", "MiddleEntryCarrier"})


def compute_entry_relative_silence(
    notes: list[dict[str, int]],
    provenance: list[dict[str, Any]],
    voice: int,
    fallback: float,
) -> float:
    """Silence ratio of ``voice`` measured from where it enters, not where it starts.

    The window a voice is judged over runs from its first thematic note rather
    than its first note of any kind. In a form whose fugue follows a prelude the
    voice is already sounding as prelude figuration when the exposition begins,
    so a window opened at its first onset counts the staggered entry -- the
    voice waiting its turn, which is what an exposition is -- as though the
    voice had dropped out mid-piece.

    Returns ``fallback`` when there is no provenance to read, when the voice
    never states the theme, or when the entry leaves no window to measure. In a
    single-section fugue a voice's first note is already its entry, so this
    returns the same figure the whole-span window does.
    """
    if not provenance or len(provenance) != len(notes):
        return fallback
    entry: int | None = None
    for note, prov in zip(notes, provenance):
        if int(note["voice"]) != voice or prov.get("voice_intent") not in THEMATIC_INTENTS:
            continue
        start = int(note["start_tick"])
        entry = start if entry is None else min(entry, start)
    if entry is None:
        return fallback
    spans = [
        (int(note["start_tick"]), int(note["start_tick"]) + int(note["duration"]))
        for note in notes
        if int(note["voice"]) == voice and int(note["start_tick"]) >= entry
    ]
    if not spans:
        return fallback
    last = max(end for _, end in spans)
    window = last - entry
    if window <= 0:
        return fallback
    sounding = sum(end - start for start, end in spans)
    return max(0.0, min(1.0, 1.0 - sounding / window))


def _alternation_lines(
    notes: list[dict[str, int]], provenance: list[dict[str, Any]]
) -> dict[str, list[tuple[int, int]]]:
    """Group notes into lines keyed ``"v<voice>/<intent>"``, ornaments dropped."""
    lines: dict[str, list[tuple[int, int]]] = {}
    have_provenance = bool(provenance) and len(provenance) == len(notes)
    for index, note in enumerate(notes):
        if have_provenance and provenance[index].get("source") == "Ornament":
            continue
        voice = int(note["voice"])
        if have_provenance:
            intent = provenance[index].get("voice_intent") or "unlabelled"
            key = f"v{voice}/{intent}"
        else:
            key = f"v{voice}"
        lines.setdefault(key, []).append((int(note["start_tick"]), int(note["pitch"])))
    return lines


def _alternation_line_notes(
    notes: list[dict[str, int]], provenance: list[dict[str, Any]]
) -> dict[str, int]:
    """Note count per line, on the same grouping the shares are taken over."""
    return {key: len(entries) for key, entries in _alternation_lines(notes, provenance).items()}


def compute_alternation_shares(
    notes: list[dict[str, int]], provenance: list[dict[str, Any]]
) -> dict[str, float]:
    """Share of each line's notes lying inside a two-pitch shake, by line.

    A note belongs to a shake when it restates the pitch two notes back without
    restating the one immediately before it; a maximal run of four or more such
    notes is the figure the ceiling is about. Lines are keyed
    ``"v<voice>/<intent>"`` so a subject and the accompaniment written under it
    are measured apart, falling back to ``"v<voice>"`` when there is no
    provenance to read. Lines under MIN_ALTERNATION_LINE_NOTES notes are
    omitted.

    Ornament notes are left out. A trill is an alternation of two pitches by
    definition, so counting its realization reports the shake wherever the
    composed line carries a long tone worth decorating -- the opposite of what
    the measure is for. The composed note the ornament stands on is the one the
    form builder chose and the only one a fix can change.
    """
    lines = _alternation_lines(notes, provenance)

    shares: dict[str, float] = {}
    for key, entries in lines.items():
        if len(entries) < MIN_ALTERNATION_LINE_NOTES:
            continue
        pitches = [pitch for _, pitch in sorted(entries)]
        # Marked per note rather than summed per run: two runs a note apart share
        # that note, and adding each run's length independently counts it twice.
        # Summing can report more shaken notes than the line has.
        shaken = [False] * len(pitches)

        def _mark(end: int, run: int) -> None:
            if run + 2 >= 4:
                for index in range(end - run - 2, end):
                    shaken[index] = True

        run = 0
        for index in range(2, len(pitches)):
            if pitches[index] == pitches[index - 2] != pitches[index - 1]:
                run += 1
                continue
            _mark(index, run)
            run = 0
        _mark(len(pitches), run)
        shares[key] = sum(shaken) / len(pitches)
    return shares


def compute_alternation_excesses(
    notes: list[dict[str, int]], provenance: list[dict[str, Any]]
) -> dict[str, float]:
    """How far each line's shake share exceeds the ceiling for its own length.

    Zero or negative is inside the corpus envelope. This, not the bare share, is
    what the axis gates on: the share of a short line and the share of a long
    one are not the same quantity (see ALTERNATION_CEILING_CURVE).
    """
    shares = compute_alternation_shares(notes, provenance)
    counts = _alternation_line_notes(notes, provenance)
    return {key: share - alternation_ceiling(counts[key]) for key, share in shares.items()}


def _sounding_pitch(intervals: list[tuple[int, int, int]], tick: int) -> int | None:
    """Pitch of the latest-onset interval covering ``tick``, or None if silent."""
    found: tuple[int, int, int] | None = None
    for start, end, pitch in intervals:
        if start <= tick < end and (found is None or start > found[0]):
            found = (start, end, pitch)
    return found[2] if found is not None else None


def compute_parallel_counts(
    voice_table: dict[int, list[tuple[int, int, int]]]
) -> tuple[int, int]:
    """Count parallel and hidden perfect fifths/octaves by union-onset sampling.

    For each ordered voice pair, walks the union of all note onsets. At each
    onset where both voices sound, the sounding pitches are sampled. A parallel
    perfect = both voices changed pitch since the previous sampled onset, moved
    in the same direction, and the mod-12 interval was 0 or 7 at both onsets. A
    hidden perfect = a same-direction arrival on interval class 0/7 from a
    different interval where the upper-moving voice leapt (> 2 semitones). This
    mirrors the project's union-onset sampling (see ``_sounding_pitch``), and is
    the cardinal Bach prohibition on parallel fifths/octaves between voices.

    @param voice_table Voice -> onset-sorted (start, end, pitch) intervals.
    @return (parallel_perfect_count, hidden_perfect_count) across all pairs.
    """
    voices = sorted(voice_table.keys())
    onsets = sorted({start for intervals in voice_table.values() for start, _, _ in intervals})
    parallel = 0
    hidden = 0
    for index, lower in enumerate(voices):
        for upper in voices[index + 1 :]:
            previous: tuple[int, int] | None = None
            for tick in onsets:
                pitch_a = _sounding_pitch(voice_table[lower], tick)
                pitch_b = _sounding_pitch(voice_table[upper], tick)
                if pitch_a is None or pitch_b is None:
                    previous = None
                    continue
                if previous is not None:
                    prev_a, prev_b = previous
                    delta_a = pitch_a - prev_a
                    delta_b = pitch_b - prev_b
                    same_dir = (delta_a > 0 and delta_b > 0) or (delta_a < 0 and delta_b < 0)
                    curr_ic = abs(pitch_a - pitch_b) % 12
                    if delta_a != 0 and delta_b != 0 and same_dir and curr_ic in (0, 7):
                        prev_ic = abs(prev_a - prev_b) % 12
                        if prev_ic == curr_ic:
                            parallel += 1
                        else:
                            upper_delta = delta_a if pitch_a >= pitch_b else delta_b
                            if abs(upper_delta) > 2:
                                hidden += 1
                previous = (pitch_a, pitch_b)
    return parallel, hidden


def compute_piece_parallel_counts(notes: list[dict[str, int]]) -> tuple[int, int]:
    """Parallel / hidden perfect counts for a generated.v1 note array."""
    return compute_parallel_counts(_voice_note_table(notes))


def compute_piece_voice_occupancy(
    notes: list[dict[str, int]], expected_voices: int | None = None
) -> dict[int, float]:
    """Fraction of the whole piece each voice is sounding.

    The piece total is the latest note end tick across all voices, so the value
    is piece-relative (sounding_time / piece_total), not bounded by each voice's
    own first/last note like texture_metrics' silence_ratio. When
    ``expected_voices`` is supplied, absent planned voice ids are retained with
    zero occupancy instead of disappearing from the result.
    """
    if not notes:
        return {voice: 0.0 for voice in range(expected_voices or 0)}
    piece_total = max(int(note["start_tick"]) + int(note["duration"]) for note in notes)
    if piece_total <= 0:
        return {voice: 0.0 for voice in range(expected_voices or 0)}
    sounding: dict[int, int] = {
        voice: 0 for voice in range(expected_voices or 0)
    }
    for note in notes:
        voice = int(note["voice"])
        sounding[voice] = sounding.get(voice, 0) + int(note["duration"])
    return {voice: ticks / piece_total for voice, ticks in sounding.items()}


def count_num_voices(notes: list[dict[str, int]]) -> int:
    """Number of distinct voice ids actually present in generated.v1 notes."""
    return len({int(note["voice"]) for note in notes})


def compute_final_quarter_avg_active(notes: list[dict[str, int]]) -> float:
    """Tick-weighted average active voices over the final quarter of the span.

    The piece span is [first onset, last offset] (the same span used by
    compute_texture_metrics). The final quarter is the last 1/4 of that span by
    ticks, so it is meter-independent. Notes are clipped to the window before
    the active-voice decomposition. Returns 0.0 for empty or degenerate input.
    """
    if not notes:
        return 0.0
    first = min(int(note["start_tick"]) for note in notes)
    last = max(int(note["start_tick"]) + int(note["duration"]) for note in notes)
    span = last - first
    if span <= 0:
        return 0.0
    window_begin = last - span // 4
    voices = sorted({int(note["voice"]) for note in notes})
    boundaries = sorted(
        {
            tick
            for note in notes
            for tick in (
                int(note["start_tick"]),
                int(note["start_tick"]) + int(note["duration"]),
            )
            if window_begin <= tick <= last
        }
        | {window_begin, last}
    )
    active_voice_ticks = 0
    total_ticks = 0
    for begin, end in zip(boundaries, boundaries[1:]):
        if end <= begin:
            continue
        active = sum(
            1 for voice in voices if any(_active_at(note, begin, end, voice) for note in notes)
        )
        span_width = end - begin
        active_voice_ticks += active * span_width
        total_ticks += span_width
    return active_voice_ticks / total_ticks if total_ticks > 0 else 0.0


def _active_at(note: dict[str, int], begin: int, end: int, voice: int) -> bool:
    return (
        int(note["voice"]) == voice
        and int(note["start_tick"]) < end
        and begin < int(note["start_tick"]) + int(note["duration"])
    )


def count_intent_spans(provenance: list[dict[str, Any]], voice_intent: str) -> int:
    return len(
        {
            int(prov["span_id"])
            for prov in provenance
            if prov.get("voice_intent") == voice_intent and "span_id" in prov
        }
    )


def evaluate_generated_json(form: str, seed: int, generated_json: Path) -> GateCase:
    notes = _read_notes(generated_json)
    provenance = _read_provenance(generated_json)
    metrics = compute_texture_metrics(notes)
    silence_by_voice = {voice.voice: voice.silence_ratio for voice in metrics.voices}
    entry_bars, entry_intervals, entry_nonperiodic = compute_entry_plan_metrics(
        notes, provenance
    )
    actual_voices = count_num_voices(notes)
    expected_voices = FORM_EXPECTED_VOICES.get(form, actual_voices)
    piece_voice_occupancy = compute_piece_voice_occupancy(notes, expected_voices)
    min_piece_voice_occupancy = min(piece_voice_occupancy.values(), default=0.0)
    parallel_perfect, hidden_perfect = compute_piece_parallel_counts(notes)
    alternation_shares = compute_alternation_shares(notes, provenance)
    alternation_excesses = compute_alternation_excesses(notes, provenance)
    return GateCase(
        form=form,
        seed=seed,
        generated=True,
        max_active_voices=metrics.max_active_voices,
        avg_active_voices=metrics.avg_active_voices,
        mono_ratio=metrics.mono_ratio,
        num_voices=actual_voices,
        expected_voices=expected_voices,
        max_silence_ratio=max(silence_by_voice.values(), default=0.0),
        v2_silence_ratio=compute_entry_relative_silence(
            notes, provenance, 2, silence_by_voice.get(2, 1.0)
        ),
        max_repeated_run=max((voice.max_repeated_run for voice in metrics.voices), default=0),
        max_alternation_share=max(alternation_shares.values(), default=0.0),
        max_alternation_excess=max(alternation_excesses.values(), default=0.0),
        alternation_shares=alternation_shares,
        alternation_excesses=alternation_excesses,
        compass_violation_count=metrics.compass_violation_count,
        register_overlap_ratio=metrics.register_overlap_ratio,
        piece_voice_occupancy=piece_voice_occupancy,
        min_piece_voice_occupancy=min_piece_voice_occupancy,
        final_quarter_avg_active=compute_final_quarter_avg_active(notes),
        middle_entry_bars=entry_bars,
        entry_intervals=entry_intervals,
        entry_plan_nonperiodic=entry_nonperiodic,
        fortspinnung_span_count=count_intent_spans(provenance, "FortspinnungSpan"),
        stretto_span_count=count_intent_spans(provenance, "StrettoCarrier"),
        parallel_perfect_count=parallel_perfect,
        hidden_perfect_count=hidden_perfect,
    )


def model_score_for(
    index_js: Path | None, generated_json: Path
) -> tuple[float, float, float]:
    """Score a generated.json with bach-mcp's corpus models ("gate-3").

    Reuses bachlib.common.score_generated / model_probability so the gate and
    the closure harness obtain the model probability through the same path. A
    missing scorer (no index_js, or a node/bach-mcp error) returns -1.0 so the
    case is recorded as "not scored" rather than failing on a fabricated value.

    @param index_js Path to bach-mcp/dist/index.js, or None to skip scoring.
    @param generated_json The generated.v1 JSON to score.
    @return (v1 probability, v2 KL-model probability, length-invariant v2
        probability); -1.0 when unavailable. v1 gates against the historical
        gate-3 floor; v2 and the length-invariant value gate per form through
        FORM_THRESHOLDS.
    """
    if index_js is None or not index_js.exists():
        return -1.0, -1.0, -1.0
    try:
        score = score_generated(index_js, generated_json)
    except (RuntimeError, OSError):
        return -1.0, -1.0, -1.0
    return (
        model_probability(score),
        model_probability_v2(score),
        model_probability_v2_length_invariant(score),
    )


# bach_cli reports a documented configuration refusal (form/character or
# form/instrument pairing) with this stderr line; any other nonzero exit is a
# generation failure.
REFUSAL_PATTERN = re.compile(
    r"^Error: (?:character|instrument) '[^']*' is incompatible with form ", re.MULTILINE
)


def run_case(
    cli: Path,
    form: str,
    seed: int,
    work_dir: Path,
    target_bars: int | None,
    index_js: Path | None = None,
    key: str | None = None,
    character: str | None = None,
) -> GateCase:
    midi_path = work_dir / f"{form}_{seed}.mid"
    cmd = [
        str(cli),
        "--form",
        form,
        "--seed",
        str(seed),
        "--generated-json",
        "-o",
        str(midi_path),
    ]
    if target_bars is not None:
        cmd.extend(["--bars", str(target_bars)])
    if key is not None:
        cmd.extend(["--key", key])
    if character is not None:
        cmd.extend(["--character", character])
    completed = subprocess.run(
        cmd,
        cwd=REPO_ROOT,
        check=False,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    if completed.returncode != 0:
        return GateCase(
            form=form,
            seed=seed,
            generated=False,
            target_bars=target_bars,
            error=completed.stderr.strip(),
            refused=REFUSAL_PATTERN.search(completed.stderr) is not None,
        )
    generated_json = midi_path.with_suffix(".generated.json")
    if not generated_json.exists():
        return GateCase(
            form=form,
            seed=seed,
            generated=False,
            target_bars=target_bars,
            error="generated JSON missing",
        )
    case = evaluate_generated_json(form, seed, generated_json)
    case.target_bars = target_bars
    case.model_score, case.model_score_v2, case.model_score_v2_length_invariant = (
        model_score_for(index_js, generated_json)
    )
    return case


def _median(values: list[float]) -> float:
    """Median of a value list (0.0 for empty), order-independent."""
    if not values:
        return 0.0
    ordered = sorted(values)
    mid = len(ordered) // 2
    if len(ordered) % 2:
        return ordered[mid]
    return (ordered[mid - 1] + ordered[mid]) / 2.0


def summarize_form(form: str, cases: list[GateCase]) -> dict[str, Any]:
    """Per-form breakdown labelled enforced vs informational.

    Reports each axis's pass count over the form's generated cases plus the
    metric ranges (avg-active min/median, mono-ratio range, occupancy floor,
    parallel ceiling, model-score range). The verdict label is `enforced` when
    the form's failures flip the exit code, else `informational`.
    """
    generated = [case for case in cases if case.generated]
    scored = [case.model_score for case in generated if case.model_scored]
    thresholds = thresholds_for(form)
    axis_pass_counts: dict[str, int] = {}
    axis_total: dict[str, int] = {}
    for case in generated:
        for axis, passed in case.axis_results().items():
            axis_total[axis] = axis_total.get(axis, 0) + 1
            axis_pass_counts[axis] = axis_pass_counts.get(axis, 0) + (1 if passed else 0)
    occupancy_floor = min(
        (case.min_piece_voice_occupancy for case in generated), default=0.0
    )
    return {
        "verdict": "enforced" if thresholds.enforced else "informational",
        "enforced": thresholds.enforced,
        "total": len(cases),
        "generated": len(generated),
        "num_voices": generated[0].num_voices if generated else 0,
        "expected_voices": generated[0].voice_count_target if generated else 0,
        "all_axes_passed": all(case.passes_all_axes for case in generated) and bool(generated),
        "axis_pass_counts": {
            axis: {"passed": axis_pass_counts[axis], "total": axis_total[axis]}
            for axis in sorted(axis_total)
        },
        "min_avg_active_voices": min(
            (case.avg_active_voices for case in generated), default=0.0
        ),
        "median_avg_active_voices": _median(
            [case.avg_active_voices for case in generated]
        ),
        "target_min_avg_active": generated[0].min_avg_active if generated else None,
        "min_mono_ratio": min((case.mono_ratio for case in generated), default=0.0),
        "max_mono_ratio": max((case.mono_ratio for case in generated), default=0.0),
        "target_max_mono_ratio": thresholds.max_mono_ratio,
        "min_piece_voice_occupancy": occupancy_floor,
        "min_final_quarter_avg_active": min(
            (case.final_quarter_avg_active for case in generated), default=0.0
        ),
        "target_min_final_quarter_avg_active": thresholds.min_final_quarter_avg_active,
        "max_parallel_perfect_count": max(
            (case.parallel_perfect_count for case in generated), default=0
        ),
        "min_model_score": min(scored, default=0.0),
        "max_model_score": max(scored, default=0.0),
        "model_scored_cases": len(scored),
        "min_model_score_v2": min(
            (case.model_score_v2 for case in generated if case.model_score_v2 >= 0.0),
            default=0.0,
        ),
        "max_model_score_v2": max(
            (case.model_score_v2 for case in generated if case.model_score_v2 >= 0.0),
            default=0.0,
        ),
        "target_model_score_v2": (
            thresholds.model_score_v2_threshold
            if thresholds.model_score_v2_threshold is not None
            else MODEL_SCORE_V2_THRESHOLD
        ),
        # Length-comparable v2 axis, gated against the 64-bar-calibrated
        # per-form ratchet at every --target-bars setting.
        "min_model_score_v2_length_invariant": min(
            (
                case.model_score_v2_length_invariant
                for case in generated
                if case.model_score_v2_length_invariant >= 0.0
            ),
            default=0.0,
        ),
        "max_model_score_v2_length_invariant": max(
            (
                case.model_score_v2_length_invariant
                for case in generated
                if case.model_score_v2_length_invariant >= 0.0
            ),
            default=0.0,
        ),
        "target_model_score_v2_length_invariant": (
            thresholds.model_score_v2_length_invariant_threshold
            if thresholds.model_score_v2_length_invariant_threshold is not None
            else MODEL_SCORE_V2_LENGTH_INVARIANT_THRESHOLD
        ),
    }


def summarize(cases: list[GateCase]) -> dict[str, Any]:
    # Only enforced-form failures appear in `failing`: informational forms
    # always return passes_texture_gate == True, so all_passed (and the exit
    # code derived from it) reflects enforced failures alone.
    failing = [case for case in cases if not case.passes_texture_gate]
    refused = [case for case in cases if case.refused]
    ran = [case for case in cases if not case.refused]
    scored = [case.model_score for case in cases if case.model_scored]
    forms = sorted({case.form for case in cases})
    return {
        "total": len(cases),
        "passed": len(cases) - len(failing) - len(refused),
        "failed": len(failing),
        "refused": len(refused),
        "refused_cases": [f"{case.form}/seed{case.seed}" for case in refused],
        "all_passed": not failing,
        "max_v2_silence_ratio": max((case.v2_silence_ratio for case in ran), default=0.0),
        "max_repeated_run": max((case.max_repeated_run for case in cases), default=0),
        "min_avg_active_voices": min((case.avg_active_voices for case in ran), default=0.0),
        "min_piece_voice_occupancy": min(
            (case.min_piece_voice_occupancy for case in cases if case.generated), default=0.0
        ),
        "min_model_score": min(scored, default=0.0),
        "model_score_threshold": MODEL_SCORE_THRESHOLD,
        "model_score_enforced": ENFORCE_MODEL_SCORE,
        "model_scored_cases": len(scored),
        "min_model_score_v2": min(
            (case.model_score_v2 for case in cases if case.model_scored_v2),
            default=0.0,
        ),
        "model_scored_v2_cases": sum(1 for case in cases if case.model_scored_v2),
        # Length-comparable v2 axis (gated per form at every length).
        "min_model_score_v2_length_invariant": min(
            (
                case.model_score_v2_length_invariant
                for case in cases
                if case.model_score_v2_length_invariant >= 0.0
            ),
            default=0.0,
        ),
        "max_parallel_perfect_count": max(
            (case.parallel_perfect_count for case in cases if case.generated), default=0
        ),
        "max_hidden_perfect_count": max(
            (case.hidden_perfect_count for case in cases if case.generated), default=0
        ),
        "parallel_perfect_threshold": MAX_PARALLEL_PERFECT_COUNT,
        "forms": {form: summarize_form(form, [c for c in cases if c.form == form]) for form in forms},
        "failures": [case.to_dict() for case in failing],
    }


def _add_arguments(parser: argparse.ArgumentParser) -> None:
    """Register texture-gate CLI arguments on `parser`.

    Shared by register() (subcommand wiring) and main() (standalone parser) so
    the argument surface stays identical between both entry points.
    """
    parser.add_argument("--cli", type=Path, default=REPO_ROOT / "build/bin/bach_cli")
    parser.add_argument("--forms", nargs="+", default=["fugue", "prelude_and_fugue"])
    # seed 0 means auto (random) in bach_cli, so it is excluded from the
    # deterministic sweep; the default runs seeds 1..20.
    parser.add_argument("--seeds", nargs="+", type=int, default=list(range(1, 21)))
    parser.add_argument("--target-bars", type=int)
    parser.add_argument(
        "--key",
        help="bach_cli --key override (e.g. a_minor); default keeps the CLI default key.",
    )
    parser.add_argument(
        "--character",
        help="bach_cli --character override (severe/playful/noble/restless).",
    )
    parser.add_argument(
        "--index-js",
        type=Path,
        default=DEFAULT_INDEX_JS,
        help="Path to bach-mcp/dist/index.js for gate-3 model scoring.",
    )
    parser.add_argument(
        "--no-model-score",
        action="store_true",
        help="Skip bach-mcp model scoring (record model_score as not scored).",
    )
    parser.add_argument("--out", type=Path)


def register(subparsers) -> None:
    """Attach the `texture-gate` subcommand to `subparsers`."""
    parser = subparsers.add_parser(
        "texture-gate",
        help="sweep seed x form and report a texture pass/fail summary",
        description=__doc__,
    )
    _add_arguments(parser)
    parser.set_defaults(func=run)


def model_scoring_unavailable(summary: dict[str, Any], no_model_score: bool) -> bool:
    """Whether gate-3 model scoring was required but silently unavailable.

    Returns True when scoring was requested (no ``--no-model-score``) and
    enforced, the sweep ran at least one case, yet no case obtained a model
    score -- i.e. the bach-mcp scorer was absent. In that state the gate must
    fail rather than report a green, unscored sweep.

    @param summary The summarize() result for the sweep.
    @param no_model_score True when ``--no-model-score`` was passed.
    @return True when the gate should hard-fail for a missing scorer.
    """
    return (
        not no_model_score
        and ENFORCE_MODEL_SCORE
        and summary.get("total", 0) - summary.get("refused", 0) > 0
        and summary.get("model_scored_cases", 0) == 0
    )


def forms_with_incomplete_model_scoring(
    cases: list[GateCase], no_model_score: bool
) -> dict[str, dict[str, int]]:
    """Return per-form model-score coverage gaps.

    A scorer failure in only one form/case must not be hidden by successful
    scores elsewhere. Coverage is complete only when every generated case has
    all three model probabilities.
    """
    if no_model_score or not ENFORCE_MODEL_SCORE:
        return {}
    gaps: dict[str, dict[str, int]] = {}
    for form in sorted({case.form for case in cases}):
        generated = [case for case in cases if case.form == form and case.generated]
        complete = [
            case
            for case in generated
            if case.model_scored
            and case.model_scored_v2
            and case.model_scored_v2_length_invariant
        ]
        if len(complete) != len(generated):
            gaps[form] = {"scored": len(complete), "generated": len(generated)}
    return gaps


def run(args) -> int:
    """Execute the texture-gate sweep described by `args`."""
    if not (args.cli.is_file() and os.access(args.cli, os.X_OK)):
        print(f"texture-gate: bach_cli not found or not executable: {args.cli}", file=sys.stderr)
        return 2
    index_js = None if args.no_model_score else args.index_js

    cases: list[GateCase] = []
    with tempfile.TemporaryDirectory(prefix="bach-fugue-texture-gate-") as tmp:
        work_dir = Path(tmp)
        for form in expand_forms(args.forms):
            for seed in args.seeds:
                cases.append(
                    run_case(
                        args.cli,
                        form,
                        seed,
                        work_dir,
                        args.target_bars,
                        index_js,
                        key=args.key,
                        character=args.character,
                    )
                )

    report = {"summary": summarize(cases), "cases": [case.to_dict() for case in cases]}
    text = json.dumps(report, indent=2, sort_keys=False) + "\n"
    if args.out is not None:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(text, encoding="utf-8")
    else:
        print(text, end="")

    summary = report["summary"]
    # gate-3 (model probability) must not be silently skipped: if model scoring
    # was requested and enforced but the scorer was unavailable for every case,
    # fail the gate rather than green-light an unscored sweep. This mirrors the
    # closure harness, which hard-fails on a missing scorer; passing
    # --no-model-score is the explicit opt-out.
    if model_scoring_unavailable(summary, args.no_model_score):
        print(
            f"texture-gate: gate-3 model scorer unavailable (index_js={args.index_js}); "
            "no case was scored. Pass --no-model-score to skip gate-3 explicitly.",
            file=sys.stderr,
        )
        return 2
    incomplete = forms_with_incomplete_model_scoring(cases, args.no_model_score)
    if incomplete:
        print(
            f"texture-gate: incomplete model scoring by form: {incomplete}",
            file=sys.stderr,
        )
        return 2

    return 0 if summary["all_passed"] else 1


def main() -> int:
    """Standalone entry point reusing the shared argument surface."""
    parser = argparse.ArgumentParser(description=__doc__)
    _add_arguments(parser)
    args = parser.parse_args()
    return run(args)


if __name__ == "__main__":
    raise SystemExit(main())
