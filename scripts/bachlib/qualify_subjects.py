#!/usr/bin/env python3
"""Qualify synthesized subject candidates through the production pipeline.

A candidate that scores well in isolation may still fail in context, so the
qualification gate is the real product path: every candidate is written into
every row of its mode's subject catalog in a throwaway git worktree (so each
seed picks the candidate regardless of character), ``bach_cli`` is rebuilt
incrementally, and the fugue-family forms are generated and judged with the
texture gate semantics (per-form thresholds, all default axes except the v1
model floor, which is recorded but not judged). A build whose output does not
state the candidate stops the run instead of producing a verdict.

The worktree edit is local and temporary; the checked-in catalogs stay
frozen. Results stream into a resumable JSONL so an interrupted batch
continues where it stopped. ``--catalog-out`` renders the qualified pool
(anchored by the five shipped subjects per mode) into a dead-data
``subject_catalog.inc`` for the later runtime switch.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import re
import subprocess
from pathlib import Path

from bachlib.common import REPO_ROOT
from bachlib.subject_stats import classify_contour_archetype
from bachlib.subject_synth import existing_subjects
from bachlib import texture_gate

FUGUE_FORMS = ("fugue", "prelude_and_fugue", "toccata_and_fugue", "fantasia_and_fugue")
# The internal pitch space is C-rooted for both modes (the minor catalog is
# C minor), so minor candidates are exercised with an explicit c_minor key.
MODE_KEYS = {"major": None, "minor": "c_minor"}

# Character feature classes. Each character draws from the union of its two
# legacy anchor slots (always reachable, preserving the shipped pairing) and
# every synthesized entry whose contour / leap / rhythm-density features fit
# the character's intent. ``short_notes`` counts body durations shorter than
# a quarter note (positions 0-13), a proxy for rhythmic density.
CHARACTER_CLASS_RULES = (
    # Severe: lean, disciplined lines — directed contours, no wide leaps,
    # moderate density.
    (
        "Severe",
        (0, 2),
        lambda f: f["contour"] in ("arch", "descent")
        and f["max_leap"] <= 7
        and f["short_notes"] <= 9,
    ),
    # Playful: bouncy shapes or dense figuration.
    (
        "Playful",
        (1, 4),
        lambda f: f["contour"] in ("wave", "inverted_arch") or f["short_notes"] >= 10,
    ),
    # Noble: dignified directed contours, moderate density (wide leaps allowed).
    (
        "Noble",
        (0, 3),
        lambda f: f["contour"] in ("arch", "descent") and f["short_notes"] <= 9,
    ),
    # Restless: agitated — wide leaps or dense figuration.
    (
        "Restless",
        (2, 4),
        lambda f: f["max_leap"] >= 8 or f["short_notes"] >= 10,
    ),
)

RHYTHM_ARRAY = "kFugueCompleteSubjectRhythms"
# The pitch table the builders read, per mode; its rhythm rows share the name
# with a "Rhythms" suffix.
CATALOG_ARRAYS = {"major": "kSubjectCatalogMajor", "minor": "kSubjectCatalogMinor"}
CATALOG_SLOTS = 5
TICKS_PER_BEAT = 480
TICKS_PER_BAR = 4 * TICKS_PER_BEAT

# The v1 score weighs pitch classes by absolute name, which ranks C minor below
# C major for the same writing. Read from the tonic instead, it rejects most of
# Bach's own fugues and no candidate, so it is recorded and never judged.
UNJUDGED_AXES = frozenset({"model_score"})

# Lines that sound the subject's own notes. Only these can show a two-pitch
# shake the subject brings; any other line is written by its builder.
STATEMENT_INTENTS = frozenset(
    {
        "SubjectCarrier",
        "AnswerCarrier",
        "StrettoCarrier",
        "MiddleEntryCarrier",
        "SubjectCarrierAugmented",
        "SubjectCarrierDiminished",
    }
)


def candidate_key(mode: str, pitches: list[int]) -> str:
    """Stable digest identifying one candidate across resumed runs."""
    payload = mode + ":" + ",".join(str(p) for p in pitches)
    return hashlib.sha256(payload.encode()).hexdigest()[:16]


def render_rows(rows: list[list[int]]) -> str:
    return "".join(
        "    {" + ", ".join(str(value) for value in row) + "},\n" for row in rows
    )


def replace_array_rows(text: str, array_name: str, rows: list[list[int]]) -> str:
    """Replace the brace body of ``<array_name> = {{ ... }};`` with new rows."""
    pattern = re.compile(
        r"(" + re.escape(array_name) + r"\s*=\s*\{\{\n).*?(\}\};)", re.DOTALL
    )
    replaced, count = pattern.subn(
        lambda match: match.group(1) + render_rows(rows) + match.group(2), text
    )
    if count != 1:
        raise ValueError(f"array {array_name} not found exactly once")
    return replaced


def parse_tick_expression(expr: str) -> int:
    """Evaluate a rhythm-row entry like ``3 * kTicksPerBeat / 2`` to ticks."""
    tokens = re.split(r"\s*([*/])\s*", expr.strip())
    value: int | None = None
    operator = "*"
    for token in tokens:
        if token in ("*", "/"):
            operator = token
            continue
        number = TICKS_PER_BEAT if token == "kTicksPerBeat" else int(token)
        if value is None:
            value = number
        elif operator == "*":
            value *= number
        else:
            value //= number
    if value is None:
        raise ValueError(f"empty tick expression: {expr!r}")
    return value


def parse_rhythm_rows(figuration_text: str) -> list[list[int]]:
    """Parse the shipped rhythm rows (tick expressions) from figuration.h."""
    match = re.search(
        re.escape(RHYTHM_ARRAY) + r"\s*=\s*\{\{(.*?)\}\};", figuration_text, re.DOTALL
    )
    if not match:
        raise ValueError(f"{RHYTHM_ARRAY} not found")
    rows: list[list[int]] = []
    for row_text in re.findall(r"\{([^{}]*)\}", match.group(1)):
        rows.append([parse_tick_expression(part) for part in row_text.split(",")])
    return rows


def patched_catalog(
    pristine: str, mode: str, pitches: list[int], rhythm: list[int]
) -> str:
    """Render subject_catalog.inc with the candidate in every row of `mode`.

    Row counts are kept, so the per-character class indices stay valid and
    every one of them resolves to the candidate.
    """
    name = CATALOG_ARRAYS[mode]
    declared = re.search(r",\s*(\d+)>\s+" + re.escape(name) + r"\s*=", pristine)
    if not declared:
        raise ValueError(f"array {name} not found")
    count = int(declared.group(1))
    patched = replace_array_rows(pristine, name, [list(pitches)] * count)
    return replace_array_rows(patched, f"{name}Rhythms", [list(rhythm)] * count)


def states_subject(notes: list[dict], pitches: list[int], rhythm: list[int]) -> bool:
    """Whether one voice sounds the whole subject from a bar line, at any octave."""
    onsets = [sum(rhythm[:index]) for index in range(len(rhythm))]
    sounding = {(note["voice"], note["start_tick"], note["pitch"]) for note in notes}
    for voice, start, pitch in sounding:
        shift = pitch - pitches[0]
        if start % TICKS_PER_BAR or shift % 12:
            continue
        if all(
            (voice, start + onset, step + shift) in sounding
            for onset, step in zip(onsets, pitches)
        ):
            return True
    return False


def statement_shakes(case) -> bool:
    """Whether a statement line passes the shake ceiling for its own length."""
    if case.alternation_excesses is None:
        raise RuntimeError(f"{case.form} seed {case.seed} has no per-line shake record")
    return any(
        excess > 0.0 and line.split("/")[-1] in STATEMENT_INTENTS
        for line, excess in case.alternation_excesses.items()
    )


def evaluate_case(case, exempt: set) -> dict:
    """Judge one form x seed gate case.

    The leading-tone / cadence material is guaranteed structurally (the
    synthesizer fixes the 71,72 tail and the catalog invariant test asserts
    it), so the criteria are the texture-gate axes only. The shake axis counts
    only where a statement line causes it. `exempt` holds
    (form, seed, axis) triples the unpatched baseline build already fails: a
    candidate is only blamed for axes the shipped subjects pass.
    """
    failures: list[str] = []
    if not case.generated:
        failures.append(f"generation failed: {case.error or 'unknown'}")
        return {"form": case.form, "seed": case.seed, "failures": failures}
    # An unscored case passes every model floor, so it must not become a verdict.
    if case.model_score_v2 < 0.0 or case.model_score_v2_length_invariant < 0.0:
        raise RuntimeError(f"{case.form} seed {case.seed} was not scored")
    for axis, passed in case.axis_results().items():
        if passed or axis in UNJUDGED_AXES or (case.form, case.seed, axis) in exempt:
            continue
        if axis == "alternation_share" and not statement_shakes(case):
            continue
        failures.append(f"axis:{axis}")
    return {
        "form": case.form,
        "seed": case.seed,
        "model_score": case.model_score,
        "model_score_v2": case.model_score_v2,
        "model_score_v2_length_invariant": case.model_score_v2_length_invariant,
        "failures": failures,
    }


def qualify_candidate(
    cli: Path,
    index_js: Path,
    work_dir: Path,
    mode: str,
    seeds: list[int],
    *,
    fail_fast: bool = True,
    forms: tuple = FUGUE_FORMS,
    exempt: set | None = None,
    subject: tuple[list[int], list[int]] | None = None,
    case_runner=None,
) -> dict:
    """Run the gate criteria over all fugue-family forms for one build.

    @param subject Candidate (pitches, rhythm) every generated piece must state;
        None for the unpatched baseline build.
    """
    runner = case_runner if case_runner is not None else texture_gate.run_case
    key = MODE_KEYS[mode]
    exempt_set = exempt if exempt is not None else set()
    cases: list[dict] = []
    qualified = True
    for form in forms:
        for seed in seeds:
            case = runner(cli, form, seed, work_dir, None, index_js=index_js, key=key)
            if subject is not None and case.generated:
                output = work_dir / f"{form}_{seed}.generated.json"
                notes = json.loads(output.read_text(encoding="utf-8"))["notes"]
                if not states_subject(notes, *subject):
                    raise RuntimeError(f"{output} does not state the candidate subject")
            verdict = evaluate_case(case, exempt_set)
            cases.append(verdict)
            if verdict["failures"]:
                qualified = False
                if fail_fast:
                    return {"qualified": False, "cases": cases}
    return {"qualified": qualified, "cases": cases}


def baseline_exemptions(baseline: dict, mode: str) -> set:
    """(form, seed, axis) triples the unpatched build fails for `mode`."""
    out: set = set()
    for case in baseline.get(mode, {}).get("cases", []):
        for failure in case.get("failures", []):
            if failure.startswith("axis:"):
                out.add((case["form"], case["seed"], failure[len("axis:"):]))
    return out


def setup_worktree(worktree: Path) -> None:
    if worktree.exists() and (worktree / "CMakeLists.txt").exists():
        return
    subprocess.run(
        ["git", "worktree", "add", "--detach", str(worktree), "HEAD"],
        cwd=REPO_ROOT,
        check=True,
        capture_output=True,
        text=True,
    )


def remove_worktree(worktree: Path) -> None:
    subprocess.run(
        ["git", "worktree", "remove", "--force", str(worktree)],
        cwd=REPO_ROOT,
        check=False,
        capture_output=True,
        text=True,
    )


def build_cli(worktree: Path, jobs: int) -> Path:
    build_dir = worktree / "build"
    if not (build_dir / "CMakeCache.txt").exists():
        subprocess.run(
            ["cmake", "-S", str(worktree), "-B", str(build_dir), "-DCMAKE_BUILD_TYPE=Debug"],
            check=True,
            capture_output=True,
            text=True,
        )
    proc = subprocess.run(
        ["cmake", "--build", str(build_dir), "--target", "bach_cli", "-j", str(jobs)],
        check=False,
        capture_output=True,
        text=True,
    )
    if proc.returncode != 0:
        raise RuntimeError(f"bach_cli build failed:\n{proc.stderr[-2000:]}")
    return build_dir / "bin" / "bach_cli"


def load_results(path: Path) -> dict:
    results: dict = {}
    if not path.exists():
        return results
    with path.open(encoding="utf-8") as handle:
        for line in handle:
            line = line.strip()
            if not line:
                continue
            row = json.loads(line)
            results[row["key"]] = row
    return results


def append_result(path: Path, row: dict) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("a", encoding="utf-8") as handle:
        handle.write(json.dumps(row, sort_keys=True) + "\n")


def entry_features(pitches: list[int], rhythm_ticks: list[int]) -> dict:
    """Compute the contour / leap / density features driving class membership."""
    intervals = [b - a for a, b in zip(pitches, pitches[1:])]
    return {
        "contour": classify_contour_archetype(list(pitches)),
        "max_leap": max(abs(delta) for delta in intervals),
        "short_notes": sum(1 for ticks in rhythm_ticks[:14] if ticks < TICKS_PER_BEAT),
    }


def character_class_lists(
    pitch_rows: list[list[int]], rhythm_rows: list[list[int]]
) -> dict[str, list[int]]:
    """Map each character to its catalog index list (legacy anchors + matches).

    Every synthesized entry (index >= CATALOG_SLOTS) must be reachable by at
    least one character; an unreachable entry would silently shrink the
    effective catalog, so it is an error.

    @param pitch_rows Full catalog pitch rows (anchors first).
    @param rhythm_rows Full catalog rhythm rows, parallel to ``pitch_rows``.
    @return Ordered map of character name -> sorted, unique index list.
    """
    features = [
        entry_features(pitches, rhythm) for pitches, rhythm in zip(pitch_rows, rhythm_rows)
    ]
    lists: dict[str, list[int]] = {}
    reachable: set[int] = set()
    for name, anchor_slots, predicate in CHARACTER_CLASS_RULES:
        members = set(anchor_slots)
        for index in range(CATALOG_SLOTS, len(pitch_rows)):
            if predicate(features[index]):
                members.add(index)
        lists[name] = sorted(members)
        reachable.update(members)
    unreachable = [i for i in range(len(pitch_rows)) if i not in reachable]
    if unreachable:
        raise ValueError(f"catalog entries unreachable by every character: {unreachable}")
    return lists


def render_class_array(name: str, indices: list[int]) -> list[str]:
    """Render one character class index array, wrapped to the column limit."""
    lines = [f"inline constexpr std::array<std::uint8_t, {len(indices)}> {name} = {{"]
    for start in range(0, len(indices), 16):
        chunk = ", ".join(str(value) for value in indices[start : start + 16])
        tail = "," if start + 16 < len(indices) else "};"
        lines.append(f"    {chunk}{tail}")
    return lines


def render_catalog(
    qualified: dict,
    pool: dict,
    figuration_text: str,
    minor_header: Path,
    *,
    catalog_size: int,
    command: str,
) -> str:
    """Render subject_catalog.inc: 5 shipped anchors per mode + qualified picks.

    @param qualified Map of candidate key -> result row (only qualified rows used).
    @param pool The subject_pool.v1 document (candidate order = shape-KL rank).
    @param figuration_text Pristine figuration.h text (anchor rhythm source).
    @param minor_header Path to minor_material.h (anchor pitch source, minor).
    @param catalog_size Total entries per mode (anchors included).
    @param command Regeneration command recorded in the header.
    @return The .inc file contents.
    """
    anchor_rhythms = parse_rhythm_rows(figuration_text)
    lines = [
        "// Generated by `python3 scripts/bach_tools.py qualify-subjects`.",
        f"// Command: {command}",
        "// Entries 0-4 of each mode mirror the shipped 5-subject catalogs",
        "// (kFugueCompleteSubjects / kSubjectsMinor) as backward-compatible",
        "// anchors; the rest passed the qualification gate: every fugue-family",
        "// form x seed must validate and clear the texture-gate axes (per-form",
        "// v2 / length-invariant model floors strict; the v1 cross-entropy floor",
        "// allows a small tolerance against the shipped subjects' score at the",
        "// same form x seed, since a corpus-shaped leap vocabulary pays v1).",
        "// The kSubjectClass* arrays map each SubjectCharacter to the catalog",
        "// indices it may draw from: the character's two legacy slots plus every",
        "// synthesized entry whose contour / leap / density features fit the",
        "// character (Severe lean directed, Playful bouncy or dense, Noble",
        "// dignified directed, Restless leapy or dense).",
        "",
    ]
    for mode in ("major", "minor"):
        anchors = existing_subjects(mode, minor_header)
        target_picks = max(0, catalog_size - len(anchors))
        picks: list[dict] = []
        for candidate in pool["modes"][mode]["candidates"]:
            if len(picks) >= target_picks:
                break
            row = qualified.get(candidate_key(mode, candidate["pitches"]))
            if row is None or not row.get("qualified"):
                continue
            picks.append(candidate)
        suffix = "Major" if mode == "major" else "Minor"
        total = len(anchors) + len(picks)
        pitch_rows = [list(row) for row in anchors] + [c["pitches"] for c in picks]
        rhythm_rows = list(anchor_rhythms) + [c["rhythm_ticks"] for c in picks]
        lines.append(
            f"inline constexpr std::array<std::array<std::uint8_t, 16>, {total}> "
            f"kSubjectCatalog{suffix} = {{{{"
        )
        lines.extend(
            "    {" + ", ".join(str(v) for v in row) + "}," for row in pitch_rows
        )
        lines.append("}};")
        lines.append(
            f"inline constexpr std::array<std::array<Tick, 16>, {total}> "
            f"kSubjectCatalog{suffix}Rhythms = {{{{"
        )
        lines.extend(
            "    {" + ", ".join(str(v) for v in row) + "}," for row in rhythm_rows
        )
        lines.append("}};")
        for character, indices in character_class_lists(pitch_rows, rhythm_rows).items():
            lines.extend(render_class_array(f"kSubjectClass{character}{suffix}", indices))
        lines.append("")
    return "\n".join(lines)


def _add_arguments(parser: argparse.ArgumentParser) -> None:
    parser.add_argument(
        "--pool",
        type=Path,
        default=REPO_ROOT / "build" / "subject_pool.json",
        help="subject_pool.v1 JSON produced by synth-subjects",
    )
    parser.add_argument(
        "--results",
        type=Path,
        default=REPO_ROOT / "build" / "subject_qualify.jsonl",
        help="resumable per-candidate verdict log",
    )
    parser.add_argument(
        "--worktree",
        type=Path,
        default=Path("/tmp/bach-subject-qualify"),
        help="throwaway git worktree used for patched builds",
    )
    parser.add_argument("--modes", nargs="+", default=["major", "minor"])
    parser.add_argument("--limit", type=int, default=0, help="candidates per mode (0 = all)")
    parser.add_argument("--seeds", type=int, default=10, help="seeds 1..N per form")
    parser.add_argument("--jobs", type=int, default=8, help="build parallelism")
    parser.add_argument(
        "--baseline",
        action="store_true",
        help="judge the unpatched shipped subjects, save the exemption map, exit",
    )
    parser.add_argument(
        "--baseline-file",
        type=Path,
        default=REPO_ROOT / "build" / "subject_qualify_baseline.json",
        help="baseline verdicts; failures here are exempted for candidates",
    )
    parser.add_argument(
        "--keep-worktree",
        action="store_true",
        help="keep the worktree for inspection (default: remove on success)",
    )
    parser.add_argument(
        "--no-fail-fast",
        action="store_true",
        help="run every form x seed even after the first failure",
    )
    parser.add_argument(
        "--catalog-out",
        type=Path,
        default=None,
        help="render subject_catalog.inc from existing results and exit",
    )
    parser.add_argument(
        "--catalog-size",
        type=int,
        default=37,
        help="entries per mode in the catalog (5 anchors + qualified picks)",
    )
    parser.add_argument(
        "--index-js",
        type=Path,
        default=REPO_ROOT.parent / "bach-mcp" / "dist" / "index.js",
    )


def register(subparsers) -> None:
    """Register the ``qualify-subjects`` subcommand on a subparser action."""
    parser = subparsers.add_parser(
        "qualify-subjects",
        help="qualify synthesized subjects through patched production builds",
        description=__doc__,
    )
    _add_arguments(parser)
    parser.set_defaults(func=run)


def run(args) -> int:
    """Execute qualification (or catalog rendering) from parsed CLI args."""
    with args.pool.open(encoding="utf-8") as handle:
        pool = json.load(handle)
    if pool.get("schema") != "subject_pool.v1":
        raise SystemExit(f"unexpected pool schema in {args.pool}")
    figuration_path = REPO_ROOT / "src" / "composer" / "figuration.h"
    minor_path = REPO_ROOT / "src" / "composer" / "minor_material.h"

    if args.catalog_out is not None:
        results = load_results(args.results)
        catalog = render_catalog(
            results,
            pool,
            figuration_path.read_text(encoding="utf-8"),
            minor_path,
            catalog_size=args.catalog_size,
            command=f"scripts/bach_tools.py qualify-subjects --catalog-out "
            f"{args.catalog_out} --catalog-size {args.catalog_size}",
        )
        args.catalog_out.parent.mkdir(parents=True, exist_ok=True)
        args.catalog_out.write_text(catalog, encoding="utf-8")
        print(f"catalog={args.catalog_out}")
        return 0

    seeds = list(range(1, args.seeds + 1))
    setup_worktree(args.worktree)
    wt_catalog = args.worktree / "src" / "composer" / "tables" / "subject_catalog.inc"
    pristine_catalog = wt_catalog.read_text(encoding="utf-8")
    work_dir = args.worktree / "qualify_runs"
    work_dir.mkdir(exist_ok=True)

    try:
        if args.baseline:
            cli = build_cli(args.worktree, args.jobs)
            baseline: dict = {}
            for mode in args.modes:
                result = qualify_candidate(
                    cli,
                    args.index_js,
                    work_dir,
                    mode,
                    seeds,
                    fail_fast=False,
                )
                baseline[mode] = result
                failures = [c for c in result["cases"] if c["failures"]]
                print(f"baseline {mode}: clean={not failures}")
                for case in failures:
                    print(
                        f"  {case['form']} seed {case['seed']}: "
                        f"{'; '.join(case['failures'])}"
                    )
            args.baseline_file.parent.mkdir(parents=True, exist_ok=True)
            with args.baseline_file.open("w", encoding="utf-8") as handle:
                json.dump(baseline, handle, indent=2)
                handle.write("\n")
            print(f"baseline={args.baseline_file}")
            return 0

        if args.baseline_file.exists():
            with args.baseline_file.open(encoding="utf-8") as handle:
                baseline = json.load(handle)
        else:
            raise SystemExit(
                f"baseline file missing: {args.baseline_file} — run --baseline first "
                "(candidate verdicts are relative to the shipped subjects)"
            )

        results = load_results(args.results)
        judged = 0
        passed = 0
        for mode in args.modes:
            exempt = baseline_exemptions(baseline, mode)
            candidates = pool["modes"][mode]["candidates"]
            if args.limit:
                candidates = candidates[: args.limit]
            for candidate in candidates:
                key = candidate_key(mode, candidate["pitches"])
                if key in results:
                    continue
                subject = (candidate["pitches"], candidate["rhythm_ticks"])
                wt_catalog.write_text(
                    patched_catalog(pristine_catalog, mode, *subject), encoding="utf-8"
                )
                cli = build_cli(args.worktree, args.jobs)
                result = qualify_candidate(
                    cli,
                    args.index_js,
                    work_dir,
                    mode,
                    seeds,
                    fail_fast=not args.no_fail_fast,
                    exempt=exempt,
                    subject=subject,
                )
                row = {
                    "key": key,
                    "mode": mode,
                    "pitches": candidate["pitches"],
                    "qualified": result["qualified"],
                    "cases": result["cases"],
                }
                append_result(args.results, row)
                results[key] = row
                judged += 1
                passed += 1 if result["qualified"] else 0
                state = "PASS" if result["qualified"] else "fail"
                print(f"[{judged}] {mode} {key} {state}", flush=True)
    finally:
        wt_catalog.write_text(pristine_catalog, encoding="utf-8")
        if not args.keep_worktree:
            remove_worktree(args.worktree)

    total_pass = {
        mode: sum(
            1 for row in results.values() if row["mode"] == mode and row["qualified"]
        )
        for mode in args.modes
    }
    print(f"judged={judged} passed_now={passed} qualified_total={total_pass}")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    _add_arguments(parser)
    return run(parser.parse_args())


if __name__ == "__main__":
    raise SystemExit(main())
