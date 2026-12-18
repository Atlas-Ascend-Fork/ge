#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# ----------------------------------------------------------------------------
# Copyright (c) 2026 Huawei Technologies Co., Ltd.
# This program is free software, you can redistribute it and/or modify it under the terms and conditions of
# CANN Open Software License Agreement Version 2.0 (the "License").
# Please refer to the License for details. You may not use this file except in compliance with the License.
# THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
# INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
# See LICENSE in the root of the software repository for the full text of the License.
# ----------------------------------------------------------------------------

"""Command-line interface for GE Multi-Stream Advisor.

Subcommands:
- ``run``: Collect 1 baseline run -> analyze all graphs -> recommend -> optional ``--verify``.
- ``collect``: Run Step 1 baseline dump + msprof collection only.
- ``analyze``: Pure offline analysis from existing ``ge_proto`` dir + optional profiling CSV.
- ``verify``: Run lightweight on-board verification from an existing analysis report or explicit configs.
- ``diagnose-mismatch``: Compare baseline vs multi-stream profiling/proto to explain zero/negative gain.
"""

from __future__ import annotations

import argparse
import json
import os
import sys
import time
from pathlib import Path
from typing import Any, Dict, List, Optional, Sequence

from .analysis import (
    CandidateConfig,
    GraphRecommendation,
    analyze_pre_run_no_benefit,
    compute_dag_metrics,
    diagnose_graph_bottlenecks,
    diagnose_post_verify_mismatch,
    discover_graphs_from_dir,
    parse_candidate_config,
    recommend_for_static_graph,
    recommend_global_config,
)
from .collectors import CollectionArtifact, LocalCollector, RemoteOfflineCollector
from .parsers import (
    ProfilingDataset,
    SocSpec,
    detect_soc_spec,
    export_minidag_profiling_csv,
    parse_ge_proto_file,
    parse_profiling_csv,
)
from .reporting import write_json_report, write_markdown_report
from .verification import (
    DEFAULT_AUTOTUNE_SCRIPT,
    DEFAULT_EARLY_STOP_MIN_SPEEDUP,
    DEFAULT_EARLY_STOP_RATIO,
    run_board_verification,
)


def _make_run_dir(parent: Path) -> Path:
    parent.mkdir(parents=True, exist_ok=True)
    stamp = time.strftime("%Y%m%d_%H%M%S")
    base = parent / f"run_{stamp}_{os.getpid()}"
    if not base.exists():
        base.mkdir(parents=True, exist_ok=True)
        return base
    idx = 1
    while True:
        cand = parent / f"run_{stamp}_{os.getpid()}_{idx}"
        if not cand.exists():
            cand.mkdir(parents=True, exist_ok=True)
            return cand
        idx += 1


def _parse_extra_configs(raw: Optional[str]) -> List[CandidateConfig]:
    if not raw:
        return []
    items: List[CandidateConfig] = []
    seen: set[str] = set()
    for part in raw.split(","):
        token = part.strip()
        if not token:
            continue
        cfg = parse_candidate_config(token, source="user_extra")
        if cfg.label not in seen:
            seen.add(cfg.label)
            items.append(cfg)
    return items


def run_analysis_pipeline(
    dump_dir: Path,
    run_dir: Path,
    soc: SocSpec,
    *,
    profiling_csv: Optional[Path] = None,
    extra_configs: Sequence[CandidateConfig] = (),
    top_k: int = 3,
    min_speedup: float = 1.05,
    event_sync_us: float = 1.5,
    drop_first_prof: int = 1,
    collection_artifact: Optional[CollectionArtifact] = None,
) -> Dict[str, Any]:
    """Execute Step 2 (parse/classify) + Step 3 (main & side analysis) + Step 4 (report)."""
    # A separate verify invocation may read the report from another directory.
    dump_dir = dump_dir.absolute()
    run_dir = run_dir.absolute()
    if profiling_csv is not None:
        profiling_csv = profiling_csv.absolute()
    analysis_dir = run_dir / "analysis"
    analysis_dir.mkdir(parents=True, exist_ok=True)

    bundles = discover_graphs_from_dir(dump_dir)
    if not bundles:
        raise RuntimeError(f"No ge_proto*.txt files found under {dump_dir}")

    profiling: Optional[ProfilingDataset] = None
    clean_prof_csv: Optional[Path] = None
    if profiling_csv is not None and profiling_csv.is_file():
        profiling = parse_profiling_csv(profiling_csv, drop_first=drop_first_prof)
        clean_prof_csv = export_minidag_profiling_csv(
            profiling, analysis_dir / "op_profile_clean.csv"
        )

    graph_entries: List[Dict[str, Any]] = []
    graph_recs: List[GraphRecommendation] = []
    metrics_by_graph = {}
    graphs_by_name = {}

    for bundle in bundles:
        graphs_by_name[bundle.graph_name] = bundle.primary_graph
        graph_prof = (
            profiling.select_for_node_names(
                [n.name for n in bundle.primary_graph.nodes]
            )
            if profiling is not None
            else None
        )
        metrics = compute_dag_metrics(bundle.primary_graph, graph_prof, soc)
        metrics_by_graph[bundle.graph_name] = metrics

        if bundle.is_dynamic:
            rec = GraphRecommendation(
                graph_name=bundle.graph_name,
                is_dynamic=True,
                skipped_reason="Dynamic-shape graph excluded from static auto-multistream recommendation.",
            )
        else:
            rec = recommend_for_static_graph(
                bundle.primary_graph,
                metrics,
                soc,
                profiling_csv_path=clean_prof_csv,
                extra_configs=extra_configs,
                top_k=top_k,
                min_speedup=min_speedup,
                event_sync_us=event_sync_us,
            )
        graph_recs.append(rec)

        bottlenecks = diagnose_graph_bottlenecks(bundle, metrics, graph_prof, soc)
        no_benefit = analyze_pre_run_no_benefit(metrics, rec, graph_prof, soc)

        graph_entries.append(
            {
                "graph_name": bundle.graph_name,
                "is_dynamic": bundle.is_dynamic,
                "dynamic_reasons": bundle.dynamic_reasons,
                "primary_stage": bundle.primary_graph.stage_name,
                "primary_proto_path": bundle.primary_graph.source_path,
                "available_stages": sorted(bundle.stage_graphs.keys()),
                "subgraph_count": len(bundle.subgraphs),
                "metrics": metrics.to_summary_dict(),
                "recommendation": rec.to_dict(),
                "no_benefit_reasons": [r.to_dict() for r in no_benefit],
                "bottlenecks": [b.to_dict() for b in bottlenecks],
            }
        )

    global_rec = recommend_global_config(
        graph_recs,
        metrics_by_graph,
        min_speedup=min_speedup,
        graphs_by_name=graphs_by_name,
        soc=soc,
        profiling_csv_path=clean_prof_csv,
        event_sync_us=event_sync_us,
    )

    # Persist structured intermediate artifacts
    write_json_report(
        {
            "graphs": [
                {
                    "graph_name": g["graph_name"],
                    "is_dynamic": g["is_dynamic"],
                    "dynamic_reasons": g["dynamic_reasons"],
                    "primary_stage": g["primary_stage"],
                    "available_stages": g["available_stages"],
                    "metrics": g["metrics"],
                }
                for g in graph_entries
            ]
        },
        analysis_dir / "parsed_graphs.json",
    )
    write_json_report(
        {
            "global_recommendation": global_rec.to_dict(),
            "per_graph": [g["recommendation"] for g in graph_entries],
        },
        analysis_dir / "multistream_sim.json",
    )
    all_bottlenecks = []
    no_benefit_map = {}
    for g in graph_entries:
        all_bottlenecks.extend(g["bottlenecks"])
        no_benefit_map[g["graph_name"]] = g["no_benefit_reasons"]
    write_json_report(
        {
            "bottlenecks": all_bottlenecks,
            "no_benefit_reasons": no_benefit_map,
        },
        analysis_dir / "bottlenecks.json",
    )

    env_meta = {
        "soc": soc.to_dict(),
        "dump_dir": str(dump_dir),
        "profiling_csv": str(profiling_csv) if profiling_csv else None,
        "extra_configs": [c.to_dict() for c in extra_configs],
    }
    write_json_report(env_meta, run_dir / "env_meta.json")

    static_bundles = [b for b in bundles if not b.is_dynamic]
    primary_bundle = (
        max(
            static_bundles,
            key=lambda b: metrics_by_graph[b.graph_name].serial_duration_us,
        )
        if static_bundles
        else (bundles[0] if bundles else None)
    )
    payload: Dict[str, Any] = {
        "schema_version": "ge_ms_advisor.report.v1",
        "run_dir": str(run_dir),
        "env_meta": env_meta,
        "collection": collection_artifact.to_dict() if collection_artifact else None,
        "profiling_source": str(profiling_csv) if profiling_csv else None,
        "clean_profiling_csv": str(clean_prof_csv) if clean_prof_csv else None,
        "global_recommendation": global_rec.to_dict(),
        "graphs": graph_entries,
        "verification": None,
        "_internal": {
            "global_rec_obj": global_rec,
            "profiling_obj": profiling,
            "clean_prof_csv": clean_prof_csv,
            "primary_proto_path": (
                Path(primary_bundle.primary_graph.source_path)
                if primary_bundle and primary_bundle.primary_graph.source_path
                else None
            ),
        },
    }

    public_payload = {k: v for k, v in payload.items() if k != "_internal"}
    write_json_report(public_payload, run_dir / "report.json")
    write_markdown_report(public_payload, run_dir / "report.md")
    return payload


def _print_console_summary(payload: Dict[str, Any]) -> None:
    g_rec = payload["global_recommendation"]
    graphs = payload["graphs"]
    print(f"[ge-ms-advisor] run_dir: {payload['run_dir']}")
    print(
        f"[ge-ms-advisor] analyzed {len(graphs)} graph(s): "
        f"{sum(1 for g in graphs if not g['is_dynamic'])} static, "
        f"{sum(1 for g in graphs if g['is_dynamic'])} dynamic"
    )
    print(
        f"[ge-ms-advisor] global recommendation (offline): {g_rec['recommended_config']} "
        f"(speedup={g_rec['weighted_predicted_speedup']:.2f}x, confidence={g_rec['confidence']})"
    )
    for g in graphs:
        rec = g["recommendation"]
        tag = (
            "dynamic(skipped)"
            if g["is_dynamic"]
            else f"{rec['recommended_config']} ({rec['predicted_speedup']:.2f}x)"
        )
        print(
            f"  - graph={g['graph_name']}: {tag}, bottlenecks={len(g['bottlenecks'])}"
        )
    verify = payload.get("verification")
    if verify and verify.get("executed"):
        if not verify.get("verified", True):
            print(
                f"[ge-ms-advisor] on-board verification FAILED: "
                f"{verify.get('failure_reason') or 'no valid measurements'}"
            )
        else:
            print(
                f"[ge-ms-advisor] on-board winner: {verify['winner_label']} "
                f"(actual_speedup={verify['winner_speedup']:.2f}x, "
                f"rolled_back={verify['rolled_back_to_default']})"
            )
        mismatches = verify.get("mismatch_diagnoses") or []
        for mm in mismatches[:2]:
            if mm.get("summary"):
                print(f"  [mismatch] {mm['summary']}")
            else:
                causes = mm.get("root_causes", [])
                rc_codes = ", ".join(r.get("code", "") for r in causes)
                print(
                    f"  [mismatch] {mm.get('config_label', '')}: actual={mm.get('actual_speedup', 1.0):.2f}x, "
                    f"overlap={mm.get('real_overlap_pct', 0.0):.1f}%, "
                    f"inflation={mm.get('op_duration_inflation_ratio', 1.0):.2f}x"
                    + (f", causes=[{rc_codes}]" if rc_codes else "")
                )

    # Print concise no-benefit attribution & top bottleneck guidance directly to console
    all_no_ben = []
    all_findings = []
    for g in graphs:
        all_no_ben.extend(g.get("no_benefit_reasons") or [])
        all_findings.extend(g.get("bottlenecks") or [])

    if all_no_ben:
        print("[ge-ms-advisor] no-benefit / low-gain attribution:")
        seen_codes = set()
        for item in all_no_ben:
            code = str(item.get("code", ""))
            if code in seen_codes:
                continue
            seen_codes.add(code)
            print(f"  - [{code} | {item.get('severity', '')}] {item.get('title', '')}")
            steps = item.get("recommended_next_steps") or []
            if steps:
                print(f"    -> {steps[0]}")

    if all_findings:
        print("[ge-ms-advisor] bottleneck analysis & optimization guidance:")
        for finding in all_findings[:5]:
            sev = str(finding.get("severity", "")).upper()
            title = str(finding.get("title", ""))
            imp_us = float(finding.get("impact_us", 0.0))
            imp_pct = float(finding.get("impact_ratio", 0.0)) * 100.0
            print(f"  - [{sev}] {title} ({imp_us:.1f}us, {imp_pct:.1f}%)")
            ge_rems = finding.get("ge_remediations") or []
            if ge_rems:
                print(f"    [GE] {ge_rems[0]}")
            op_rems = finding.get("model_or_op_remediations") or []
            if op_rems:
                print(f"    [Model/Op] {op_rems[0]}")

    print(f"[ge-ms-advisor] report: {Path(payload['run_dir']) / 'report.md'}")


def _cmd_collect(args: argparse.Namespace) -> int:
    run_dir = _make_run_dir(Path(args.output_dir))
    baseline_dir = run_dir / "baseline"
    if args.mode == "offline":
        collector = RemoteOfflineCollector(args.compile_command, Path(args.target))
    else:
        collector = LocalCollector(
            args.command,
            use_msprof=not args.no_msprof,
            aic_metrics=args.aic_metrics,
        )
    artifact = collector.collect(baseline_dir, timeout=args.timeout)
    write_json_report(artifact.to_dict(), baseline_dir / "baseline_manifest.json")
    print(f"[ge-ms-advisor] collected baseline under {baseline_dir}")
    print(
        f"  proto_files={len(artifact.proto_files)}, profiling_csv={artifact.profiling_csv}"
    )
    for warn in artifact.warnings:
        print(f"  [warning] {warn}")
    return 0 if artifact.exit_code == 0 else artifact.exit_code


def _cmd_analyze(args: argparse.Namespace) -> int:
    prof_path = Path(args.profiling_csv) if args.profiling_csv is not None else None
    if prof_path is not None and not prof_path.is_file():
        print(
            f"[ge-ms-advisor] error: profiling CSV is not a file: {prof_path}",
            file=sys.stderr,
        )
        return 1
    run_dir = _make_run_dir(Path(args.output_dir))
    soc = detect_soc_spec(
        soc_version=args.soc,
        ai_core_cnt=args.aic_cores,
        vector_core_cnt=args.aiv_cores,
        l2_cache_mb=args.l2_cache_mb,
    )
    extra_cfgs = _parse_extra_configs(args.extra_configs)

    payload = run_analysis_pipeline(
        Path(args.dump_dir),
        run_dir,
        soc,
        profiling_csv=prof_path,
        extra_configs=extra_cfgs,
        top_k=max(args.verify_top_k, 3),
        min_speedup=args.min_speedup,
        event_sync_us=args.event_sync_us,
        drop_first_prof=args.drop_first_prof,
    )
    _print_console_summary(payload)
    return 0


def _cmd_run(args: argparse.Namespace) -> int:
    run_dir = _make_run_dir(Path(args.output_dir))
    soc = detect_soc_spec(
        soc_version=args.soc,
        ai_core_cnt=args.aic_cores,
        vector_core_cnt=args.aiv_cores,
        l2_cache_mb=args.l2_cache_mb,
    )
    extra_cfgs = _parse_extra_configs(args.extra_configs)

    if args.mode == "offline":
        collector = RemoteOfflineCollector(args.compile_command, Path(args.target))
        artifact = collector.collect(run_dir / "baseline", timeout=args.timeout)
    else:
        collector = LocalCollector(
            args.command,
            use_msprof=not args.no_msprof,
            aic_metrics=args.aic_metrics,
        )
        artifact = collector.collect(run_dir / "baseline", timeout=args.timeout)

    write_json_report(
        artifact.to_dict(), run_dir / "baseline" / "baseline_manifest.json"
    )
    if artifact.exit_code != 0:
        print(
            f"[ge-ms-advisor] error: baseline command exited with code "
            f"{artifact.exit_code}; see {run_dir / 'baseline' / 'collect_stdout.log'}",
            file=sys.stderr,
        )
        return int(artifact.exit_code)
    if not artifact.proto_files:
        print(
            "[ge-ms-advisor] error: no ge_proto*.txt collected; see collect_stdout.log",
            file=sys.stderr,
        )
        return 1

    payload = run_analysis_pipeline(
        artifact.dump_dir,
        run_dir,
        soc,
        profiling_csv=artifact.profiling_csv,
        extra_configs=extra_cfgs,
        top_k=max(args.verify_top_k, 3),
        min_speedup=args.min_speedup,
        event_sync_us=args.event_sync_us,
        drop_first_prof=args.drop_first_prof,
        collection_artifact=artifact,
    )

    verify_failed = False
    if args.verify:
        internal = payload["_internal"]
        verify_report = run_board_verification(
            args.command,
            internal["global_rec_obj"],
            run_dir / "verify",
            verify_top_k=args.verify_top_k,
            extra_configs=extra_cfgs,
            profiling_csv_for_weighted=internal["clean_prof_csv"],
            baseline_profiling=internal["profiling_obj"],
            baseline_proto_path=internal["primary_proto_path"],
            autotune_script=Path(args.autotune_script),
            repeat=args.repeat,
            drop_first=args.drop_first,
            min_steps=args.min_steps,
            timeout=args.timeout,
            diagnose_mismatch=args.diagnose_mismatch,
            early_stop=not args.no_early_stop,
            early_stop_ratio=args.early_stop_ratio,
            early_stop_min_speedup=args.early_stop_min_speedup,
        )
        payload["verification"] = verify_report.to_dict()
        public_payload = {k: v for k, v in payload.items() if k != "_internal"}
        write_json_report(public_payload, run_dir / "report.json")
        write_markdown_report(public_payload, run_dir / "report.md")
        verify_failed = bool(verify_report.failure_reason) or (
            verify_report.executed and not verify_report.verified
        )
        if not verify_report.executed:
            print(
                f"[ge-ms-advisor] verification skipped: {verify_report.skipped_reason}"
            )

    _print_console_summary(payload)
    return 1 if verify_failed else 0


def _cmd_verify(args: argparse.Namespace) -> int:
    report_path = Path(args.report_json)
    payload = json.loads(report_path.read_text(encoding="utf-8"))
    g_raw = payload["global_recommendation"]
    from .analysis.recommender import GlobalRecommendation

    global_rec = GlobalRecommendation(
        recommended_config=g_raw["recommended_config"],
        recommended_ge_mode=g_raw["recommended_ge_mode"],
        requires_profiling_env=bool(g_raw["requires_profiling_env"]),
        weighted_predicted_speedup=float(g_raw["weighted_predicted_speedup"]),
        confidence=g_raw["confidence"],
        min_speedup=float(g_raw.get("min_speedup", 1.05)),
        ranked_configs=g_raw.get("ranked_configs", []),
        top_candidates=g_raw.get("top_candidates", []),
        rationale=g_raw.get("rationale", []),
    )
    extra_cfgs = _parse_extra_configs(args.extra_configs)
    out_dir = (
        Path(args.output_dir) if args.output_dir else report_path.parent / "verify"
    )
    clean_prof = (
        Path(payload["clean_profiling_csv"])
        if payload.get("clean_profiling_csv")
        else None
    )
    base_prof = (
        parse_profiling_csv(payload["profiling_source"])
        if payload.get("profiling_source")
        and Path(payload["profiling_source"]).is_file()
        else None
    )
    base_proto = None
    if payload.get("graphs"):
        static_graphs = [g for g in payload["graphs"] if not g.get("is_dynamic")]
        chosen = (
            max(
                static_graphs,
                key=lambda g: float(
                    g.get("metrics", {}).get("serial_duration_us", 0.0)
                ),
            )
            if static_graphs
            else payload["graphs"][0]
        )
        p = chosen.get("primary_proto_path")
        if p and Path(p).is_file():
            base_proto = Path(p)

    v_rep = run_board_verification(
        args.command,
        global_rec,
        out_dir,
        verify_top_k=args.verify_top_k,
        extra_configs=extra_cfgs,
        profiling_csv_for_weighted=clean_prof,
        baseline_profiling=base_prof,
        baseline_proto_path=base_proto,
        autotune_script=Path(args.autotune_script),
        repeat=args.repeat,
        drop_first=args.drop_first,
        min_steps=args.min_steps,
        timeout=args.timeout,
        diagnose_mismatch=args.diagnose_mismatch,
        early_stop=not args.no_early_stop,
        early_stop_ratio=args.early_stop_ratio,
        early_stop_min_speedup=args.early_stop_min_speedup,
    )
    payload["verification"] = v_rep.to_dict()
    write_json_report(payload, report_path)
    write_markdown_report(payload, report_path.parent / "report.md")
    if not v_rep.executed:
        print(f"[ge-ms-advisor] verification skipped: {v_rep.skipped_reason}")
        return 1 if v_rep.failure_reason else 0
    if not v_rep.verified:
        print(
            f"[ge-ms-advisor] verification FAILED: "
            f"{v_rep.failure_reason or 'no valid measurements'}",
            file=sys.stderr,
        )
        return 1
    print(
        f"[ge-ms-advisor] verification winner: {v_rep.winner_label} ({v_rep.winner_speedup:.2f}x)"
    )
    return 0


def _cmd_diagnose_mismatch(args: argparse.Namespace) -> int:
    base_prof = parse_profiling_csv(args.baseline_prof)
    cand_prof = parse_profiling_csv(args.candidate_prof)
    base_graph = (
        parse_ge_proto_file(args.baseline_proto)[0] if args.baseline_proto else None
    )
    cand_graph = (
        parse_ge_proto_file(args.candidate_proto)[0] if args.candidate_proto else None
    )
    diag = diagnose_post_verify_mismatch(
        args.config_label,
        base_prof,
        cand_prof,
        baseline_graph=base_graph,
        candidate_graph=cand_graph,
    )
    text = json.dumps(diag.to_dict(), indent=2, ensure_ascii=False)
    if args.output:
        Path(args.output).write_text(text, encoding="utf-8")
    print(text)
    return 0


def _add_common_analysis_args(parser: argparse.ArgumentParser) -> None:
    parser.add_argument("--soc", help="Target Ascend SoC version (e.g., Ascend910B2)")
    parser.add_argument("--aic-cores", type=int, help="Override AIC core count")
    parser.add_argument("--aiv-cores", type=int, help="Override AIV core count")
    parser.add_argument(
        "--l2-cache-mb",
        type=float,
        help="Override SoC L2 cache capacity in MiB (when CANN platform INI is unavailable)",
    )
    parser.add_argument(
        "--extra-configs",
        default="",
        help=(
            "Comma-separated extra configs to simulate and verify alongside "
            "Top-K (e.g., cv,MainStream:4,LoadBalance:4+prof)"
        ),
    )
    parser.add_argument(
        "--verify-top-k",
        type=int,
        default=3,
        help="Number of top diverse offline-recommended configs to verify on board when --verify is set (default: 3)",
    )
    parser.add_argument(
        "--min-speedup",
        type=float,
        default=1.05,
        help="Minimum predicted speedup required to recommend non-default config (default: 1.05)",
    )
    parser.add_argument(
        "--event-sync-us",
        type=float,
        default=1.5,
        help="Cross-stream event sync overhead model in microseconds (default: 1.5)",
    )
    parser.add_argument(
        "--drop-first-prof",
        type=int,
        default=1,
        help="Warmup samples to drop per op when aggregating multi-step profiling (default: 1)",
    )
    parser.add_argument(
        "--output-dir",
        default="./ge_ms_advisor_output",
        help="Parent directory for run outputs",
    )


def _add_verify_args(parser: argparse.ArgumentParser) -> None:
    parser.add_argument(
        "--autotune-script",
        default=str(DEFAULT_AUTOTUNE_SCRIPT),
        help="Path to GE ge_ms_autotune.py",
    )
    parser.add_argument(
        "--repeat", type=int, default=3, help="Verification repeats per candidate"
    )
    parser.add_argument(
        "--drop-first", type=int, default=1, help="Warmup steps to drop during verify"
    )
    parser.add_argument(
        "--min-steps", type=int, default=5, help="Minimum valid steps per verify trial"
    )
    parser.add_argument(
        "--timeout", type=int, default=1800, help="Per-stage timeout in seconds"
    )
    parser.add_argument(
        "--diagnose-mismatch",
        action="store_true",
        help=(
            "When on-board speedup falls short of prediction, collect "
            "multi-stream profiling and run root-cause comparison"
        ),
    )
    parser.add_argument(
        "--no-early-stop",
        action="store_true",
        help="Disable satisficing early-stop and verify all Top-K recommended candidates exhaustively",
    )
    parser.add_argument(
        "--early-stop-ratio",
        type=float,
        default=DEFAULT_EARLY_STOP_RATIO,
        help=(
            "Min realized net gain ratio (actual-1)/(pred-1) to trigger "
            f"early-stop (default: {DEFAULT_EARLY_STOP_RATIO})"
        ),
    )
    parser.add_argument(
        "--early-stop-min-speedup",
        type=float,
        default=DEFAULT_EARLY_STOP_MIN_SPEEDUP,
        help=f"Min on-board speedup for obvious gain early-stop (default: {DEFAULT_EARLY_STOP_MIN_SPEEDUP})",
    )


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="ge-ms-advisor",
        description="GE Multi-Stream Analyzer, Recommender, Bottleneck Diagnoser & Lightweight Verifier",
    )
    sub = parser.add_subparsers(dest="subcommand", required=True)

    # run
    p_run = sub.add_parser(
        "run",
        help="Collect 1 baseline run, analyze all graphs, recommend configs, optional --verify",
    )
    p_run.add_argument(
        "--mode",
        choices=("local", "offline"),
        default="local",
        help="local (v1 single-host) or offline (v2 cross-host)",
    )
    p_run.add_argument(
        "--command",
        required=True,
        help="User execution command (includes compile + execute)",
    )
    p_run.add_argument(
        "--compile-command", help="v2 cross-machine offline compile command"
    )
    p_run.add_argument("--target", help="v2 cross-machine target JSON path")
    p_run.add_argument(
        "--no-msprof",
        action="store_true",
        help="Skip msprof wrapper during baseline collection",
    )
    p_run.add_argument(
        "--aic-metrics", default="PipeUtilization", help="msprof --aic-metrics value"
    )
    p_run.add_argument(
        "--verify",
        action="store_true",
        help="Explicitly run lightweight on-board verification after analysis",
    )
    _add_common_analysis_args(p_run)
    _add_verify_args(p_run)
    p_run.set_defaults(func=_cmd_run)

    # collect
    p_col = sub.add_parser(
        "collect", help="Run baseline dump + profiling collection only"
    )
    p_col.add_argument("--mode", choices=("local", "offline"), default="local")
    p_col.add_argument("--command", required=True)
    p_col.add_argument("--compile-command")
    p_col.add_argument("--target")
    p_col.add_argument("--no-msprof", action="store_true")
    p_col.add_argument("--aic-metrics", default="PipeUtilization")
    p_col.add_argument("--timeout", type=int, default=1800)
    p_col.add_argument("--output-dir", default="./ge_ms_advisor_output")
    p_col.set_defaults(func=_cmd_collect)

    # analyze
    p_ana = sub.add_parser(
        "analyze",
        help="Pure offline analysis from existing ge_proto dir and optional profiling CSV",
    )
    p_ana.add_argument(
        "--dump-dir",
        required=True,
        help="Directory (or single file) containing ge_proto*.txt",
    )
    p_ana.add_argument(
        "--profiling-csv", help="Path to baseline op_summary*.csv or kernel_details.csv"
    )
    _add_common_analysis_args(p_ana)
    p_ana.set_defaults(func=_cmd_analyze)

    # verify
    p_ver = sub.add_parser(
        "verify",
        help="Run lightweight on-board verification using an existing report.json",
    )
    p_ver.add_argument(
        "--report-json",
        required=True,
        help="Path to report.json generated by run/analyze",
    )
    p_ver.add_argument(
        "--command",
        required=True,
        help="User execution command for on-board verification",
    )
    p_ver.add_argument(
        "--extra-configs",
        default="",
        help="Extra configs to merge with Top-K recommendations",
    )
    p_ver.add_argument("--verify-top-k", type=int, default=2)
    p_ver.add_argument("--output-dir", help="Verification output directory")
    _add_verify_args(p_ver)
    p_ver.set_defaults(func=_cmd_verify)

    # diagnose-mismatch
    p_mis = sub.add_parser(
        "diagnose-mismatch",
        help="Compare baseline vs multi-stream profiling/proto to explain no-gain",
    )
    p_mis.add_argument(
        "--config-label",
        required=True,
        help="Candidate config label (e.g. LoadBalance:4)",
    )
    p_mis.add_argument(
        "--baseline-prof",
        required=True,
        help="Baseline op_summary*.csv or kernel_details.csv",
    )
    p_mis.add_argument(
        "--candidate-prof",
        required=True,
        help="Multi-stream op_summary*.csv or kernel_details.csv",
    )
    p_mis.add_argument(
        "--baseline-proto", help="Optional baseline ge_proto_*_Build.txt"
    )
    p_mis.add_argument(
        "--candidate-proto", help="Optional multi-stream ge_proto_*_Build.txt"
    )
    p_mis.add_argument("--output", help="Optional JSON output path")
    p_mis.set_defaults(func=_cmd_diagnose_mismatch)

    return parser


def main(argv: Optional[Sequence[str]] = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    return int(args.func(args))


if __name__ == "__main__":
    raise SystemExit(main())
