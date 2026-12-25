"""Tests for the subject qualification harness (pure parts only)."""

from __future__ import annotations

import json
import sys
import tempfile
import unittest
from pathlib import Path

SCRIPTS_DIR = Path(__file__).resolve().parent.parent
if str(SCRIPTS_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPTS_DIR))

from bachlib import qualify_subjects as qualify  # noqa: E402
from bachlib import texture_gate  # noqa: E402

FIGURATION_FIXTURE = """\
inline constexpr std::array<std::array<std::uint8_t, 16>, 5> kFugueCompleteSubjects = {{
    // comment row
    {72, 74, 76, 77},
    {76, 74, 72, 74},
}};

inline constexpr std::array<std::array<Tick, 16>, 5> kFugueCompleteSubjectRhythms = {{
    {kTicksPerBeat, kTicksPerBeat / 2, 2 * kTicksPerBeat, 3 * kTicksPerBeat / 2},
    {kTicksPerBeat / 4, kTicksPerBeat, kTicksPerBeat, 4 * kTicksPerBeat},
}};
"""

CATALOG_FIXTURE = """\
inline constexpr std::array<std::array<std::uint8_t, 16>, 3> kSubjectCatalogMajor = {{
    {72, 74, 76, 77},
    {76, 74, 72, 74},
    {79, 77, 76, 77},
}};
inline constexpr std::array<std::array<Tick, 16>, 3> kSubjectCatalogMajorRhythms = {{
    {480, 240, 240, 480},
    {240, 240, 480, 960},
    {480, 480, 480, 480},
}};
inline constexpr std::array<std::uint8_t, 2> kSubjectClassSevereMajor = {
    0, 2};

inline constexpr std::array<std::array<std::uint8_t, 16>, 2> kSubjectCatalogMinor = {{
    {72, 74, 75, 77},
    {75, 74, 72, 74},
}};
inline constexpr std::array<std::array<Tick, 16>, 2> kSubjectCatalogMinorRhythms = {{
    {480, 240, 240, 480},
    {240, 240, 480, 960},
}};
"""


class TickExpressionTest(unittest.TestCase):
    def test_parses_catalog_expressions(self) -> None:
        self.assertEqual(qualify.parse_tick_expression("kTicksPerBeat"), 480)
        self.assertEqual(qualify.parse_tick_expression("kTicksPerBeat / 2"), 240)
        self.assertEqual(qualify.parse_tick_expression("kTicksPerBeat / 4"), 120)
        self.assertEqual(qualify.parse_tick_expression("2 * kTicksPerBeat"), 960)
        self.assertEqual(qualify.parse_tick_expression("3 * kTicksPerBeat / 2"), 720)
        self.assertEqual(qualify.parse_tick_expression("4 * kTicksPerBeat"), 1920)

    def test_parse_rhythm_rows(self) -> None:
        rows = qualify.parse_rhythm_rows(FIGURATION_FIXTURE)
        self.assertEqual(rows, [[480, 240, 960, 720], [120, 480, 480, 1920]])


class ArrayPatchTest(unittest.TestCase):
    def test_replace_rows_keeps_wrapper(self) -> None:
        patched = qualify.replace_array_rows(
            FIGURATION_FIXTURE, "kFugueCompleteSubjects", [[60, 62], [64, 65]]
        )
        self.assertIn("kFugueCompleteSubjects = {{\n    {60, 62},\n    {64, 65},\n}};", patched)
        # The rhythm array is untouched.
        self.assertIn("kTicksPerBeat / 4", patched)

    def test_missing_array_raises(self) -> None:
        with self.assertRaises(ValueError):
            qualify.replace_array_rows(FIGURATION_FIXTURE, "kNotThere", [[1]])

    def test_patched_catalog_fills_every_row_of_one_mode(self) -> None:
        for mode, rows, other in (("major", 3, "Minor"), ("minor", 2, "Major")):
            with self.subTest(mode=mode):
                patched = qualify.patched_catalog(CATALOG_FIXTURE, mode, [60] * 4, [120] * 4)
                self.assertEqual(patched.count("{60, 60, 60, 60},"), rows)
                self.assertEqual(patched.count("{120, 120, 120, 120},"), rows)
                self.assertIn("0, 2};", patched)
                # The other mode's two tables are untouched.
                start = CATALOG_FIXTURE.index(f"kSubjectCatalog{other} ")
                end = CATALOG_FIXTURE.index("}};", CATALOG_FIXTURE.index("}};", start) + 1)
                self.assertIn(CATALOG_FIXTURE[start:end], patched)

    def test_patched_catalog_leaves_no_shipped_subject_reachable(self) -> None:
        # The table the builders include, not a copy of it.
        composer = SCRIPTS_DIR.parent / "src" / "composer"
        self.assertIn(
            '#include "composer/tables/subject_catalog.inc"',
            (composer / "subject_catalog.h").read_text(encoding="utf-8"),
        )
        shipped = (composer / "tables" / "subject_catalog.inc").read_text(encoding="utf-8")
        for mode, name in qualify.CATALOG_ARRAYS.items():
            patched = qualify.patched_catalog(shipped, mode, [60] * 16, [480] * 16)
            for array, value in ((name, "60"), (f"{name}Rhythms", "480")):
                body = patched.split(f" {array} = {{{{\n")[1].split("}};")[0]
                row = "    {" + ", ".join([value] * 16) + "},"
                self.assertEqual(set(body.splitlines()), {row})

    def test_patched_catalog_without_the_table_raises(self) -> None:
        with self.assertRaises(ValueError):
            qualify.patched_catalog(FIGURATION_FIXTURE, "major", [60] * 4, [480] * 4)


class StatesSubjectTest(unittest.TestCase):
    PITCHES = [72, 74, 76, 77]
    RHYTHM = [480, 240, 240, 960]

    def _notes(self, shift: int = 0, start: int = 1920, voice: int = 1) -> list[dict]:
        onsets = [0, 480, 720, 960]
        return [
            {"voice": voice, "start_tick": start + onset, "pitch": pitch + shift}
            for onset, pitch in zip(onsets, self.PITCHES)
        ]

    def _states(self, notes: list[dict]) -> bool:
        return qualify.states_subject(notes, self.PITCHES, self.RHYTHM)

    def test_found_at_any_octave_among_other_notes(self) -> None:
        other = [{"voice": 0, "start_tick": 1920, "pitch": 84}]
        self.assertTrue(self._states(other + self._notes(shift=-12)))

    def test_not_found_when_altered(self) -> None:
        wrong_pitch = self._notes()
        wrong_pitch[2]["pitch"] -= 1
        wrong_rhythm = self._notes()
        wrong_rhythm[2]["start_tick"] += 120
        split_voices = self._notes()
        split_voices[3]["voice"] = 2
        for notes in (
            wrong_pitch,
            wrong_rhythm,
            split_voices,
            self._notes(shift=-5),
            self._notes(start=2400),
            self._notes()[:3],
            [],
        ):
            self.assertFalse(self._states(notes))


class FakeCase:
    def __init__(self, form: str, seed: int, *, generated: bool = True, axes=None):
        self.form = form
        self.seed = seed
        self.generated = generated
        self.error = None if generated else "boom"
        self._axes = axes if axes is not None else {"generated": True}
        self.model_score = 0.85
        self.model_score_v2 = 0.85
        self.model_score_v2_length_invariant = 0.85
        self.alternation_excesses = None

    def axis_results(self):
        return dict(self._axes)


class QualifyCandidateTest(unittest.TestCase):
    def _runner(self, fail_form: str | None = None):
        def runner(cli, form, seed, work_dir, target_bars, index_js=None, key=None):
            axes = {"generated": True, "compass": form != fail_form}
            return FakeCase(form, seed, axes=axes)

        return runner

    def test_all_axes_pass_qualifies(self) -> None:
        result = qualify.qualify_candidate(
            Path("cli"),
            Path("idx"),
            Path("/tmp"),
            "major",
            [1, 2],
            case_runner=self._runner(),
        )
        self.assertTrue(result["qualified"])
        self.assertEqual(len(result["cases"]), len(qualify.FUGUE_FORMS) * 2)

    def test_fail_fast_stops_at_first_failure(self) -> None:
        result = qualify.qualify_candidate(
            Path("cli"),
            Path("idx"),
            Path("/tmp"),
            "major",
            [1, 2],
            fail_fast=True,
            case_runner=self._runner(fail_form="fugue"),
        )
        self.assertFalse(result["qualified"])
        self.assertEqual(len(result["cases"]), 1)
        self.assertIn("axis:compass", result["cases"][0]["failures"])

    def test_baseline_exemption_suppresses_known_failure(self) -> None:
        baseline = {
            "major": {
                "cases": [
                    {"form": "fugue", "seed": 1, "failures": ["axis:compass"]},
                    {"form": "fugue", "seed": 2, "failures": []},
                ]
            }
        }
        exempt = qualify.baseline_exemptions(baseline, "major")
        self.assertEqual(exempt, {("fugue", 1, "compass")})
        result = qualify.qualify_candidate(
            Path("cli"),
            Path("idx"),
            Path("/tmp"),
            "major",
            [1],
            forms=("fugue",),
            exempt=exempt,
            case_runner=self._runner(fail_form="fugue"),
        )
        # The only failing axis is exempted on (fugue, seed 1).
        self.assertTrue(result["qualified"])

    def test_exemption_is_seed_specific(self) -> None:
        exempt = {("fugue", 1, "compass")}
        result = qualify.qualify_candidate(
            Path("cli"),
            Path("idx"),
            Path("/tmp"),
            "major",
            [1, 2],
            forms=("fugue",),
            exempt=exempt,
            case_runner=self._runner(fail_form="fugue"),
        )
        self.assertFalse(result["qualified"])  # seed 2 is not exempted.

    def _judge(self, case, **kwargs) -> dict:
        def runner(cli, form, seed, work_dir, target_bars, index_js=None, key=None):
            return case

        return qualify.qualify_candidate(
            Path("cli"),
            Path("idx"),
            kwargs.pop("work_dir", Path("/tmp")),
            "major",
            [1],
            forms=("fugue",),
            case_runner=runner,
            **kwargs,
        )

    def test_v1_floor_is_recorded_not_judged(self) -> None:
        case = FakeCase("fugue", 1, axes={"generated": True, "model_score": False})
        case.model_score = 0.5
        result = self._judge(case)
        self.assertTrue(result["qualified"])
        self.assertEqual(result["cases"][0]["model_score"], 0.5)

    def test_v2_floors_are_judged(self) -> None:
        for axis in ("model_score_v2", "model_score_v2_length_invariant"):
            with self.subTest(axis=axis):
                result = self._judge(FakeCase("fugue", 1, axes={"generated": True, axis: False}))
                self.assertFalse(result["qualified"])

    def _shake_case(self, lines: dict[str, list[int]]) -> FakeCase:
        """A case judged on the shake axis from the lines' own notes."""
        notes, provenance = [], []
        for voice, (intent, pitches) in enumerate(lines.items()):
            for index, pitch in enumerate(pitches):
                notes.append({"voice": voice, "start_tick": index * 240, "pitch": pitch})
                provenance.append({"voice_intent": intent, "source": "Material"})
        excesses = texture_gate.compute_alternation_excesses(notes, provenance)
        axes = {"generated": True, "alternation_share": max(excesses.values()) <= 0.0}
        case = FakeCase("fugue", 1, axes=axes)
        case.alternation_excesses = excesses
        return case

    def test_shake_is_judged_in_every_statement_line(self) -> None:
        shake, scale = [72, 74] * 16, list(range(60, 92))
        for intent in sorted(qualify.STATEMENT_INTENTS):
            with self.subTest(intent=intent):
                case = self._shake_case({intent: shake, "FigurationCarrier": scale})
                result = self._judge(case)
                self.assertFalse(result["qualified"])
                self.assertEqual(result["cases"][0]["failures"], ["axis:alternation_share"])

    def test_shake_in_another_line_does_not_count_against_the_subject(self) -> None:
        shake, scale = [72, 74] * 16, list(range(60, 92))
        for intent in ("FigurationCarrier", "CountersubjectCarrier"):
            with self.subTest(intent=intent):
                case = self._shake_case({"SubjectCarrier": scale, intent: shake})
                self.assertFalse(case.axis_results()["alternation_share"])
                self.assertTrue(self._judge(case)["qualified"])

    def test_failed_shake_axis_without_a_line_record_raises(self) -> None:
        case = FakeCase("fugue", 1, axes={"generated": True, "alternation_share": False})
        with self.assertRaises(RuntimeError):
            self._judge(case)

    def test_statement_intents_are_names_the_composer_writes(self) -> None:
        table = SCRIPTS_DIR.parent / "src" / "composer" / "voice_intent.cpp"
        text = table.read_text(encoding="utf-8")
        for intent in qualify.STATEMENT_INTENTS:
            self.assertIn(f'{{"{intent}", ', text)

    def test_unscored_case_raises(self) -> None:
        for field in ("model_score_v2", "model_score_v2_length_invariant"):
            with self.subTest(field=field):
                case = FakeCase("fugue", 1)
                setattr(case, field, -1.0)
                with self.assertRaises(RuntimeError):
                    self._judge(case)

    def test_output_must_state_the_candidate(self) -> None:
        subject = ([72, 74], [480, 480])
        notes = [
            {"voice": 0, "start_tick": 0, "pitch": 72},
            {"voice": 0, "start_tick": 480, "pitch": 74},
        ]
        with tempfile.TemporaryDirectory() as tmp:
            output = Path(tmp) / "fugue_1.generated.json"
            output.write_text(json.dumps({"notes": notes}), encoding="utf-8")
            kwargs = {"work_dir": Path(tmp), "subject": subject}
            self.assertTrue(self._judge(FakeCase("fugue", 1), **kwargs)["qualified"])
            notes[1]["pitch"] = 76
            output.write_text(json.dumps({"notes": notes}), encoding="utf-8")
            with self.assertRaises(RuntimeError):
                self._judge(FakeCase("fugue", 1), **kwargs)

    def test_minor_mode_passes_c_minor_key(self) -> None:
        seen_keys = []

        def runner(cli, form, seed, work_dir, target_bars, index_js=None, key=None):
            seen_keys.append(key)
            return FakeCase(form, seed, generated=False)

        qualify.qualify_candidate(
            Path("cli"), Path("idx"), Path("/tmp"), "minor", [1], case_runner=runner
        )
        self.assertEqual(seen_keys, ["c_minor"])


class CatalogRenderTest(unittest.TestCase):
    def test_renders_anchors_plus_qualified_picks(self) -> None:
        pool = {
            "modes": {
                "major": {
                    "candidates": [
                        {"pitches": [60] * 16, "rhythm_ticks": [480] * 16},
                        {"pitches": [62] * 16, "rhythm_ticks": [240] * 16},
                    ]
                },
                "minor": {"candidates": []},
            }
        }
        qualified = {
            qualify.candidate_key("major", [62] * 16): {"qualified": True},
            qualify.candidate_key("major", [60] * 16): {"qualified": False},
        }
        minor_header = SCRIPTS_DIR.parent / "src" / "composer" / "minor_material.h"
        figuration = (
            SCRIPTS_DIR.parent / "src" / "composer" / "figuration.h"
        ).read_text(encoding="utf-8")
        catalog = qualify.render_catalog(
            qualified,
            pool,
            figuration,
            minor_header,
            catalog_size=6,
            command="toy command",
        )
        # 5 anchors + the single qualified pick.
        self.assertIn("16>, 6> kSubjectCatalogMajor = {{", catalog)
        self.assertIn("{62, 62", catalog)
        self.assertNotIn("{60, 60", catalog)
        # Anchor row 0 of the real shipped catalog.
        self.assertIn("{72, 74, 76, 77, 79, 81, 79, 77, 76, 74, 76, 77, 79, 77, 71, 72},", catalog)
        # Anchor rhythm row 0 resolved to ticks.
        self.assertIn("{480, 240, 240, 480, 480, 240, 240, 480, 480, 480, 240, 240, 480, 480, 480, 1920},", catalog)
        # Minor side renders anchors even with no qualified picks.
        self.assertIn("16>, 5> kSubjectCatalogMinor", catalog)

class CharacterClassTest(unittest.TestCase):
    LEAN_ARCH = [60, 62, 64, 65, 67, 69, 71, 72, 72, 71, 69, 67, 65, 64, 62, 60]

    @staticmethod
    def flat_anchors() -> tuple[list[list[int]], list[list[int]]]:
        return [[60 + i] * 16 for i in range(5)], [[480] * 16 for _ in range(5)]

    def test_entry_features_reports_contour_leap_density(self) -> None:
        rhythm = [240] * 8 + [480] * 8
        feats = qualify.entry_features(self.LEAN_ARCH, rhythm)
        self.assertEqual(feats["contour"], "arch")
        self.assertEqual(feats["max_leap"], 2)
        self.assertEqual(feats["short_notes"], 8)

    def test_class_lists_union_anchors_with_feature_matches(self) -> None:
        pitches, rhythms = self.flat_anchors()
        # Lean directed entry (index 5): Severe and Noble material.
        pitches.append(self.LEAN_ARCH)
        rhythms.append([480] * 16)
        # Dense entry (index 6): Playful and Restless material.
        pitches.append(self.LEAN_ARCH)
        rhythms.append([240] * 14 + [480, 480])
        lists = qualify.character_class_lists(pitches, rhythms)
        self.assertEqual(lists["Severe"], [0, 2, 5])
        self.assertEqual(lists["Noble"], [0, 3, 5])
        self.assertEqual(lists["Playful"], [1, 4, 6])
        self.assertEqual(lists["Restless"], [2, 4, 6])

    def test_unreachable_entry_raises(self) -> None:
        pitches, rhythms = self.flat_anchors()
        # A flat, leap-free, low-density entry matches no character class.
        pitches.append([60] * 16)
        rhythms.append([480] * 16)
        with self.assertRaises(ValueError):
            qualify.character_class_lists(pitches, rhythms)

    def test_render_class_array_wraps_long_lists(self) -> None:
        lines = qualify.render_class_array("kSubjectClassToy", list(range(20)))
        self.assertIn("std::array<std::uint8_t, 20> kSubjectClassToy", lines[0])
        self.assertEqual(len(lines), 3)
        self.assertTrue(lines[1].endswith(","))
        self.assertTrue(lines[2].endswith("};"))

    def test_rendered_catalog_contains_class_arrays(self) -> None:
        pool = {
            "modes": {
                "major": {"candidates": []},
                "minor": {"candidates": []},
            }
        }
        minor_header = SCRIPTS_DIR.parent / "src" / "composer" / "minor_material.h"
        figuration = (
            SCRIPTS_DIR.parent / "src" / "composer" / "figuration.h"
        ).read_text(encoding="utf-8")
        catalog = qualify.render_catalog(
            {}, pool, figuration, minor_header, catalog_size=5, command="toy"
        )
        for character in ("Severe", "Playful", "Noble", "Restless"):
            self.assertIn(f"kSubjectClass{character}Major", catalog)
            self.assertIn(f"kSubjectClass{character}Minor", catalog)

    def test_catalog_size_equal_to_anchors_renders_anchors_only(self) -> None:
        # Legacy fallback: --catalog-size 5 retires every synthesized entry,
        # even when qualified candidates exist in the pool.
        pool = {
            "modes": {
                "major": {
                    "candidates": [{"pitches": [62] * 16, "rhythm_ticks": [240] * 16}]
                },
                "minor": {"candidates": []},
            }
        }
        qualified = {qualify.candidate_key("major", [62] * 16): {"qualified": True}}
        minor_header = SCRIPTS_DIR.parent / "src" / "composer" / "minor_material.h"
        figuration = (
            SCRIPTS_DIR.parent / "src" / "composer" / "figuration.h"
        ).read_text(encoding="utf-8")
        catalog = qualify.render_catalog(
            qualified, pool, figuration, minor_header, catalog_size=5, command="toy"
        )
        self.assertIn("16>, 5> kSubjectCatalogMajor = {{", catalog)
        self.assertNotIn("{62, 62", catalog)
        # Classes shrink to the legacy slot pairs.
        self.assertIn("2> kSubjectClassSevereMajor = {\n    0, 2};", catalog)

    def test_candidate_key_stable(self) -> None:
        first = qualify.candidate_key("major", [60, 62])
        second = qualify.candidate_key("major", [60, 62])
        self.assertEqual(first, second)
        self.assertNotEqual(first, qualify.candidate_key("minor", [60, 62]))


if __name__ == "__main__":
    unittest.main()
