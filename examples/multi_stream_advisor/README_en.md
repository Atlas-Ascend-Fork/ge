# GE Multi-Stream Advisor (Python CLI + Companion Agent Skill)

[简体中文](README.md)

A zero-intrusion **offline analyzer, guided on-board verifier, dual-loop no-benefit root-cause attributor, and concurrency bottleneck diagnoser** for Ascend GE static-shape graphs, delivered as both a standalone Python CLI and a companion Agent Skill.

> **Design Philosophy**: Multi-stream performance on Ascend NPUs is governed by interacting factors (graph topology, same-engine core contention, L2 cache thrashing and memory-path contention, tiny-op launch/dispatch overhead, and cross-stream synchronization). Single-baseline analysis accurately catches no-concurrency graphs and dominant bottlenecks, but cannot safely guarantee one-shot global optimum selection or blind automated graph/core rewrites. Therefore this tool combines **analysis-guided bounded on-board verification** with an **actionable Bottleneck Diagnosis Report + human/pilot optimization loop**.

---

## Quick Start: One-Sentence Enablement via Companion Skill (Recommended)

After pulling this directory, **symlink** the bundled Skill into your coding agent's skills directory (for example, `~/.agents/skills/`). If you **copy** the Skill directory instead of symlinking it, install the CLI once with `pip install -e examples/multi_stream_advisor --no-build-isolation --no-deps` (or export `GE_MS_ADVISOR_DIR`) so the agent can locate `ge-ms-advisor`:

```bash
mkdir -p ~/.agents/skills
ln -s "$(pwd)/examples/multi_stream_advisor/skill/ge-multistream-advisor" ~/.agents/skills/ge-multistream-advisor
```

Once installed, you do not need to memorize CLI flags or manually build/clean the temporary tuning pass — **just tell your agent in one sentence**:

- **Zero-intrusion offline analysis & op-level bottleneck report**:
  > "Use `ge-multistream-advisor` to analyze whether `python3 infer.py` benefits from auto-multistream and pinpoint its main graph bottlenecks."
- **Guided on-board verification + root-cause diagnosis** (the agent auto-builds and cleans up the temporary pass):
  > "Use `ge-multistream-advisor` to find and verify the best multi-stream config for `python3 infer.py`, and explain any bottleneck or mismatch."
- **Pure offline analysis on existing `dump_graphs` and `op_summary.csv`**:
  > "Use `ge-multistream-advisor` to analyze `./dump_graphs` and `./op_summary.csv` offline and list concrete bottleneck ops."

---

## Scope & Dependencies

### What This Tool Does

- **Zero-Intrusion Single-Baseline Capture**: Wraps the user's original execution command with `DUMP_GE_GRAPH=2` (`ge_proto`) and `msprof` to collect all compiled static/dynamic graphs and profiling metrics in **1 single-stream run**.
- **Guided On-Board Verification (`run --verify`)**: Runs block-sharing, memory-path contention, and L2 cache working-set thrashing simulation over GE's native auto-multistream space (`default`, `cv`, `LoadBalance:N`, `MainStream:N`, `LoadBalance:N+prof`), combining **0-round pre-run pruning + tier-diversified Top-3 + 80% satisficing early-stop + automatic rollback to `default`**.
- **Dual-Loop No-Benefit Attribution**: Combines 7 pre-run physical rules (`SERIAL_BOUND`, `CTRL_DEP_LOCKED`, `CORE_SATURATED`, `BANDWIDTH_BOUND`, `TINY_OP_LAUNCH_BOUND`, `SYNC_OVERHEAD_EXCEEDS_GAIN`, `DYNAMIC_SHAPE_EXCLUDED`) with 7 post-verify `--diagnose-mismatch` profiling checks (steady-step segmentation, non-model task filtering, real `overlap_pct`, side-stream coverage, and contention inflation).
- **Concurrency Bottleneck Diagnostics**: Scans 11 bottleneck categories, distinguishing **memory-bound vs compute-and-memory dual-saturated high-MTE2 ops**, highlighting **counterfactual dependency/layout choke-point savings**, **same-engine core-pinning quotas**, and **tiny-op fusion chains**.

### Boundaries & Dependency on `../multi_stream_autotune`

- **Static-Shape Mainline**: Auto-multistream recommendation and `--verify` focus on static-shape GE graphs; dynamic-shape graphs (`-1/-2` dims) are automatically excluded from auto-multistream and routed to sideline bottleneck diagnosis.
- **Relationship with `../multi_stream_autotune`**:
  - **Offline analysis, bottleneck diagnosis, and `diagnose-mismatch`**: **100% standalone** with zero dependency on `multi_stream_autotune`.
  - **When `--verify` is enabled**: Reuses `../multi_stream_autotune/ge_ms_autotune.py` (configurable via `--autotune-script`) and requires building/installing `../multi_stream_autotune/custom_pass/libge_ms_autotune_pass.so`. For exhaustive full-space benchmarking, run `../multi_stream_autotune/ge_ms_autotune.py` directly.
- **What It Does Not Do**: Does not auto-patch user model scripts, does not auto-apply risky core limits, and does not check numerical accuracy across candidate configs (validate accuracy inside the target script).

---

## End-to-End User Workflow

```text
[ User Command ]  ──▶  [ Step 1: Collect & Analyze ]      ──▶  ◆ Concurrency headroom?
 (Zero-intrusion)       ge-ms-advisor run --verify             ├── No  → 0-round prune, keep default
                        (1 baseline run + rank + diagnose)     └── Yes → Step 2: Diverse Top-3 on-board verify
                                                                         (80% early-stop / auto rollback)
                                                                             ├── Pass → Deploy winning config
                                                                             └── Blocked → Bottleneck Report
                                                                                           (rewrite / core-pin pilot)
                                                                                                │
                                   ◀────────── Round 2 Loop: Re-evaluate after remediation ─────┘
```

---

## Directory Layout

```text
multi_stream_advisor/
├── README.md / README_en.md
├── setup.py                              Optional editable install (exposes ge-ms-advisor CLI)
├── ge_ms_advisor/
│   ├── cli.py                            Subcommands: run / collect / analyze / verify / diagnose-mismatch
│   ├── collectors/                       Local single-host collector & remote two-stage interface stub
│   ├── parsers/                          GE Proto parser, msprof steady-step parser, SoC core detector
│   ├── analysis/                         Classifier, DAG metrics, physics simulator, recommender, 7+7 attribution, diagnoser
│   ├── verification/                     Guided on-board verifier (early-stop / rollback / mismatch prof)
│   └── reporting/                        Markdown and JSON report generators
├── skill/ge-multistream-advisor/         Companion Agent Skill & reference guides
└── tests/                                Offline unit test suite (45 tests, no NPU required)
```

---

## Prerequisites

1. **Base Environment**:
   - Python 3.7+ (standard library only; offline stream partitioning reuses `multistream`, or set `export MULTISTREAM_PKG_PATH=/path/to/graph-autofusion`);
   - For online `run` / `collect`, source CANN (`source /path/to/cann/set_env.sh && export ASCEND_HOME_PATH=/path/to/cann`) with `msprof` in `PATH` (or pass `--no-msprof` for topology-only fallback);
   - The target command must trigger fresh GE graph compilation on each process invocation (no stale `.om` cache reuse).

2. **Only When Using `--verify` (Build & Install Custom Pass)**:
   Follow [../multi_stream_autotune/README_en.md](../multi_stream_autotune/README_en.md) to build and install `libge_ms_autotune_pass.so`:

   ```bash
   cd examples/multi_stream_autotune
   cmake -S custom_pass -B build -DASCEND_HOME_PATH="${ASCEND_HOME_PATH}"
   cmake --build build --parallel

   PASS_DIR="${ASCEND_OPP_PATH:-$ASCEND_HOME_PATH/opp}/vendors/ge_ms_autotune/custom_fusion_passes"
   mkdir -p "${PASS_DIR}"
   install -m 750 build/libge_ms_autotune_pass.so "${PASS_DIR}/"
   ```

   **Remove the tuning `.so` once verification finishes if it was installed for this run** (do not delete a pre-existing shared pass owned by other jobs):
   ```bash
   rm -f "${PASS_DIR}/libge_ms_autotune_pass.so"
   ```

---

## Quick Start

```bash
# 1. Recommended: single baseline capture + analysis + guided on-board verification (Top-3 + 80% early-stop)
PYTHONPATH=examples/multi_stream_advisor \
python3 -m ge_ms_advisor.cli run \
    --command "python3 run_model.py" \
    --verify --verify-top-k 3 \
    --output-dir ./ge_ms_advisor_output

# 2. Offline analysis & bottleneck report only (no board verification, no custom pass required)
PYTHONPATH=examples/multi_stream_advisor \
python3 -m ge_ms_advisor.cli run \
    --command "python3 run_model.py" \
    --output-dir ./ge_ms_advisor_output

# 3. Pure offline analysis from existing ge_proto dumps and profiling CSV (no NPU required)
PYTHONPATH=examples/multi_stream_advisor \
python3 -m ge_ms_advisor.cli analyze \
    --dump-dir ./dump_graphs \
    --profiling-csv ./op_summary.csv \
    --soc Ascend910_9362 \
    --output-dir ./ge_ms_advisor_output

# 4. Post-verify mismatch root-cause diagnosis from baseline vs multi-stream op_summary CSVs
PYTHONPATH=examples/multi_stream_advisor \
python3 -m ge_ms_advisor.cli diagnose-mismatch \
    --config-label LoadBalance:4 \
    --baseline-prof ./single_op_summary.csv \
    --candidate-prof ./multi_op_summary.csv
```

---

## Key CLI Options

| Option | Default | Description |
|---|---|---|
| `--verify` | off | Enable guided on-board verification after offline analysis |
| `--verify-top-k` | `3` | Max tier-diversified candidate configs to test on board |
| `--early-stop-ratio` | `0.80` | Realized net-gain ratio `(actual-1)/(pred-1)` to trigger early-stop |
| `--early-stop-min-speedup` | `1.10` | Minimum on-board speedup required for early-stop |
| `--no-early-stop` | off | Disable early-stop and test all Top-K candidates |
| `--extra-configs` | `""` | Extra comma-separated configs to simulate & verify (e.g., `cv,MainStream:4`) |
| `--diagnose-mismatch` | off | Automatically collect multi-stream profiling on underperformance |
| `--autotune-script` | `../multi_stream_autotune/ge_ms_autotune.py` | Path to verification driver script |
| `--no-msprof` | off | Skip `msprof` capture (topology-only degraded mode) |

---

## Outputs, Production Deployment & Testing

- **Outputs** (`<output-dir>/run_<timestamp>/`): `report.md`, `report.json`, `analysis/op_profile_clean.csv` (pass to `MINIDAG_PROFILING_PATH` for `+prof` configs), `baseline/`, and `verify/`.
- **Production Config**: Apply the verified config to GE option `ge.autoMultistreamParallelMode`; for `CORE_PINNING_OPPORTUNITY` (when not memory/L2-thrashing bound), evaluate coordinated AIC + AIV core limits (e.g., via `torchair.scope.limit_core_num`) and verify on board; for high-MTE2 / L2-thrashing graphs, prioritize operator fusion first before re-evaluating multi-stream.
- **Companion Agent Skill**: See [skill/ge-multistream-advisor/SKILL.md](skill/ge-multistream-advisor/SKILL.md).
- **Offline Unit Tests** (23 tests, no NPU required):

```bash
PYTHONPATH=examples/multi_stream_advisor \
python3 -m unittest discover -s examples/multi_stream_advisor/tests -v
```
