# scripts/ — Python tooling

All Python tooling is driven through a single entry point:

```bash
python3 scripts/bach_tools.py --help          # full command catalog
python3 scripts/bach_tools.py <command> --help
```

Implementation lives in the `bachlib/` package (one module per concern).
`validate_generated_json.py` is a path-stable wrapper kept for the C++
`schema_validation_test` subprocess contract. The two `.mjs` files are Node
build helpers wired into `package.json` and are unrelated to `bachlib`.

External corpora (`bach-mcp`, `algomus-data`) are expected as sibling
checkouts of this repository (`../bach-mcp`, `../algomus-data`); every command
that reads them also takes an explicit path flag.

## Commands

| Command | Purpose | Inputs | Outputs | Consumed by |
|---|---|---|---|---|
| `closure` | Phase closure harness: drives `bach_cli --composer-phase <PhaseN>` across seeds, scores via bach-mcp, checks model threshold + required rule bits + byte-stable structural layout. It is a scoring-engine/fixture regression harness, not the shipped-form product gate. `--jobs N` parallelizes seeds (deterministic report). | built `bach_cli`, `../bach-mcp/dist/index.js` | `build/closure_report_<tag>.json` + compact JSON summary on stdout | humans / CI gating |
| `listening` | Build a listening packet: generate 20 seeds, score, render top-N to WAV. | `bach_cli`, bach-mcp | `build/listening_packet/` (manifest.json, WAVs, JSON) | human audition |
| `render` | Render one generated.json to a WAV (simple organ-like synth, no SoundFont). | generated.json | WAV file | human audition |
| `texture-gate` | Sweep seed × shipped form and check texture gates (active voices, silence, repeated runs, compass, entry-plan nonperiodicity, model score: v1 cross-entropy floor + per-form v2 KL floor). Run `texture-gate --forms all` for the scored product gate; the native `ShippedFormSweep.FinalScoreGateAcceptsEveryConfiguration` test covers final validation per shipped form and mode across every compatible character, every length the four scales and `--bars 128` resolve to, and seeds 1-16, with the output key rotating through all twelve tonics. | `bach_cli`, bach-mcp | JSON to stdout (`--out` optional) | humans / CI gating |
| `sweep-score` | Sweep form × character × key × seed and report the structure axes: out-of-key share (counted against the internal C tonic, split by mode), exact-duplicate bar share (sliced on the form's own bar length, 1440 ticks for the 3/4 forms), bass stepwise share, velocity level count, note-gap share, plus bach-mcp's length-invariant model probability, its six KL components' excess over length-matched Bach, and the counterpoint corpus excess distance. Per-form rows are medians over the accepted configurations; refused configurations are listed rather than dropped. `--baseline` prints the delta against an earlier report. | `bach_cli`, bach-mcp | text report to stdout (`--out` JSON optional) | humans / before-after comparison |
| `morphology` | Analyze generated.v1 on a 32nd-note piano-roll grid, optionally compare a Bach reference, rank local deviations, map them to provenance span/intent, and optionally emit occupancy/onset PBM plus coverage PGM planes. Informational only; it does not change a quality-gate verdict. | generated.v1, optional provenance.v1, `../bach-mcp/dist/index.js` | versioned JSON report, optional PBM/PGM | humans / builder diagnosis |
| `completion` | Fugue completion diagnostic report (texture gates, entry plan, voice occupancy, subject rhythm, intent spans). | `bach_cli` | markdown to stdout (`--out` md file, `--json-out` JSON) | humans |
| `coverage` | Bach-technique coverage report; drift-guards `technique_catalog.json` evidence tokens against live C++ enums/rules. | `technique_catalog.json`, `src/composer/{provenance.h,voice_intent.h,validator.cpp}` | text/JSON to stdout (`--json`, `--out`) | humans / drift guard |
| `reachability` | Drift guard for declarations product code has stopped reaching: every `CharacterProfile` field must be read through a member access outside its declaring pair, and every `SubjectCharacter` / `FormType` value must reach a distinct outcome in the form director (its own case body, or an explicit rejection). Declarations are located by symbol over the `src/` tree, so a file split does not make an existing declaration look absent; an unlocatable subject exits 2 instead of passing on an empty set. | `src/` tree | text/JSON to stdout (`--json`, `--out`) | humans / drift guard |
| `validate` | generated.v1 schema validation (no external jsonschema dep). Exit 0 pass / 1 mismatch / 2 IO error. | generated.json, vendored `schema/generated.v1.json` | exit code + messages | C++ `schema_validation_test` (via `validate_generated_json.py`) |
| `output-review` | Capture one fixed form/seed/key request (or `--repeat-of` an earlier manifest) as a reproducible review case: runs `bach_cli`, validates the generated.v1 schema and note/provenance pairing, and records the command, resolved request and file hashes. Exit 0 clean / 1 check failed / 2 bad request, missing CLI or existing output dir. | built `bach_cli` | new `--output-dir` with `piece.mid`, generated/provenance (or diagnostic) JSON, `manifest.json` | output-led review |
| `ornament-report` | Report ornament placement and vocabulary by one-based bar number, or sweep form × character × seed. | generated.v1 + provenance.v1, or `bach_cli` | JSON to stdout (`--out` optional) | ornament-distribution review |
| `extract-subject` | WTC I fugue-subject features from Algomus labels (external clone; not vendored). | `../algomus-data`, `../bach-mcp/data/reference` | `build/algomus_wtc_subject_features.json` | human analysis |
| `extract-subject-stats` | Fugue-subject window statistics (2nd-order interval Markov, rhythm bigrams, contour archetypes, Ryden feature distributions) from Algomus labels + a monophonic-prefix heuristic over corpus fugue movements. | `../algomus-data`, `../bach-mcp/data/reference` | intermediate JSON (default `build/subject_stats.json`, not vendored) | offline subject synthesis |
| `synth-subjects` | Offline fugue-subject pool synthesis: deterministic seeded sampling from the subject-window statistics under the catalog hard constraints (16 positions, 71,72 tail, register envelope, interval whitelist, exact 4-bar rhythm), degeneracy guards, KL-shape ranking with a trigram-NLL floor, dedup against the shipped subjects. | `build/subject_stats.json`, `src/composer/minor_material.h` (read-only) | intermediate JSON (default `build/subject_pool.json`, not vendored) | subject qualification harness |
| `qualify-subjects` | Qualify pool candidates through the real product path: each candidate is patched into every row of its mode in `subject_catalog.inc` in a throwaway git worktree, `bach_cli` is rebuilt incrementally, and the fugue-family forms are judged with the full texture-gate axes (strict v2 / length-invariant floors; the v1 score is recorded, not judged). A build whose output does not state the candidate, or that cannot be scored, stops the run. Resumable JSONL; `--baseline` judges the shipped subjects; `--catalog-out` renders `subject_catalog.inc` including the per-character `kSubjectClass*` index arrays. | `build/subject_pool.json`, git worktree, bach-mcp | `build/subject_qualify.jsonl`, optional `.inc` | subject catalog (runtime selection) |
| `extract-entry-plan` | Fugue entry-plan stats (entry intervals, episode lengths, stretto rate) from `.dez`/CSV annotations. | annotation files | `src/composer/tables/entry_plan_stats.inc` (checked in) + report to stdout | C++ `form_fugue.cpp` |
| `extract-texture` | Texture bands from corpus fugues or generated.json files. | `--corpus` dir or generated.json | `src/composer/tables/texture_stats.inc` (checked in) + report to stdout | C++ tables |
| `extract-melodic` | Corpus melodic probability tables (scale degree, interval Markov, Gaussian fit). | `../bach-mcp/data/reference` | `src/composer/tables/{scale_degree_0th,interval_markov,gaussian_fit}.inc` (checked in) | C++ `melodic_tables.h` |
| `review` | Stream-segregation cue audit on bach-mcp reference JSON. | reference JSON | stdout | human analysis |
| `gen-mirror` | Regenerate `scripts/bachlib/mirror.py` from the C++ harness fixtures (the single source of truth for the mirrored data arrays). `--check` exits 1 when the committed file is stale. | `src/composer/{harness_fixture.cpp,figuration.h,provenance.h}` | `scripts/bachlib/mirror.py` (checked in) | drift guard / `test_mirror_generated.py` |

## bachlib layout

| Module | Contents |
|---|---|
| `common.py` | subprocess + bach-mcp scoring helpers (`run`, `score_generated`, `model_probability`, `heuristic_score`), provenance rule-bit counting, `generate_case()`, `REPO_ROOT`/`DEFAULT_CLI`/`DEFAULT_INDEX_JS` |
| `phases.py` | `normalize_phase`, `fixture_for_seed`, `PHASE_DEFAULTS`, `PHASE_LAYOUT`, `PHASE_TAGS` |
| `mirror.py` | **Byte-stable mirror constants** of C++ `harness_fixture.cpp` (CELLO_PRELUDE–25 layouts, subjects, required-bit sets). GENERATED by `gen_mirror.py` (`bach_tools.py gen-mirror`); regenerate rather than hand-edit. The 12 `test_*_mirror.py` drift guards plus `test_mirror_generated.py` depend on the values. |
| `gen_mirror.py` | Extracts the mirrored data arrays from the C++ source and renders `mirror.py`, making the C++ fixtures the single source of truth. Registers the `gen-mirror` command. |
| `predictors.py` | Structural predictors (`expected_*_sequence`, `structural_check`) mirroring the C++ fixtures byte-for-byte |
| `closure.py` | Closure harness engine (gates, seed loop, report) |
| `texture_metrics.py` / `texture_gate.py` / `completion.py` | Texture diagnostics shared lib + fugue gates + completion report |
| `sweep_score.py` | Sweep structure metrics (out-of-key, duplicate bars, bass stepwise motion, velocity levels, note gaps) joined with bach-mcp's corpus-calibrated axes; aggregates per form and diffs against a stored baseline |
| `morphology.py` | Thin bridge to bach-mcp's canonical piano-roll rasterizer and morphology comparison; no duplicate feature implementation |
| `coverage.py`, `schema.py`, `audio.py`, `review.py` | coverage / generated.v1 validation / WAV + listening packet / segregation review |
| `reachability.py` | declared-but-unreached guards for `CharacterProfile` fields and `SubjectCharacter` / `FormType` values; locates its subjects by symbol over `src/` and raises rather than passing vacuously |
| `extract_subject.py`, `extract_entry_plan.py`, `extract_texture.py`, `extract_melodic.py` | corpus statistics extraction (`.inc` table generators) |
| `subject_stats.py` | fugue-subject window statistics (interval trigram, rhythm bigrams, contour archetypes, Ryden distributions) for offline subject synthesis; outputs intermediate JSON only |
| `subject_synth.py` | offline fugue-subject pool synthesizer (constrained Markov sampling, degeneracy guards, KL-shape ranking, dedup); outputs intermediate JSON only |
| `qualify_subjects.py` | subject qualification harness (worktree patch builds, texture-gate criteria, resumable JSONL, catalog renderer) |

Tests import these modules directly (`import bachlib as rpc` for the
mirror/predictor surface).

## Melodic scorer environment

The free-counterpoint measurement path can be configured with environment
variables. Shipped carrier-based generation does not consult these settings.

| Variable | Values / default |
|---|---|
| `BACH_MELODIC_SELECTION` | `current` (default) or `shadow` |
| `BACH_MELODIC_STEP_BONUS` | `0` disables the step bonus; enabled otherwise |
| `BACH_MELODIC_WP` | proximity weight, default `2.0` |
| `BACH_MELODIC_WR` | range weight, default `1.0` |
| `BACH_MELODIC_WSD` | scale-degree weight, default `0.0` |
| `BACH_MELODIC_WM` | interval-Markov weight, default `0.0` |

## Tests

```bash
python3 -m unittest discover -s scripts/tests -p "test_*.py" -v
```
