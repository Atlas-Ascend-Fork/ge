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

"""Pre-run no-benefit attribution & post-verify mismatch root-cause diagnoser."""

from __future__ import annotations

from collections import defaultdict
from dataclasses import dataclass, field
import re
from typing import Dict, List, Optional, Sequence, Tuple

from ..parsers.ge_proto_parser import GeGraph
from ..parsers.profiling_parser import ProfilingDataset, select_steady_step_records
from ..parsers.soc_detector import SocSpec
from .dag_metrics import DagMetrics
from .recommender import GraphRecommendation

_GE_TIMESTAMP_GRAPH_RE = re.compile(r"^(domi_default)_\d{14}(_\d+)$")


def normalize_ge_graph_identity(name: str) -> str:
    """Strip per-run timestamp from GE auto-generated ``domi_default`` graph names."""
    if not name:
        return ""
    return _GE_TIMESTAMP_GRAPH_RE.sub(r"\1\2", name)


@dataclass
class NoBenefitReason:
    code: str
    severity: str  # "high" | "medium"
    title: str
    explanation: str
    evidence: Dict[str, object] = field(default_factory=dict)
    recommended_next_steps: List[str] = field(default_factory=list)

    def to_dict(self) -> Dict[str, object]:
        return {
            "code": self.code,
            "severity": self.severity,
            "title": self.title,
            "explanation": self.explanation,
            "evidence": self.evidence,
            "recommended_next_steps": self.recommended_next_steps,
        }


@dataclass
class MismatchDiagnosis:
    config_label: str
    baseline_wall_us: float
    candidate_wall_us: float
    actual_speedup: float
    baseline_stream_count: int
    candidate_stream_count: int
    real_overlap_pct: float
    parallel_status: (
        str  # "NO_STREAM_SPLIT" | "FAKE_PARALLEL" | "PARTIAL_OVERLAP" | "TRUE_PARALLEL"
    )
    matched_op_count: int
    op_duration_inflation_ratio: float
    top_inflated_ops: List[Dict[str, object]] = field(default_factory=list)
    extra_movement_op_delta: int = 0
    extra_movement_us_delta: float = 0.0
    extra_event_node_delta: int = 0
    bubble_us_delta: float = 0.0
    summary: str = ""
    root_causes: List[NoBenefitReason] = field(default_factory=list)

    def to_dict(self) -> Dict[str, object]:
        return {
            "config_label": self.config_label,
            "baseline_wall_us": round(self.baseline_wall_us, 2),
            "candidate_wall_us": round(self.candidate_wall_us, 2),
            "actual_speedup": round(self.actual_speedup, 4),
            "baseline_stream_count": self.baseline_stream_count,
            "candidate_stream_count": self.candidate_stream_count,
            "real_overlap_pct": round(self.real_overlap_pct, 2),
            "parallel_status": self.parallel_status,
            "matched_op_count": self.matched_op_count,
            "op_duration_inflation_ratio": round(self.op_duration_inflation_ratio, 4),
            "top_inflated_ops": self.top_inflated_ops,
            "extra_movement_op_delta": self.extra_movement_op_delta,
            "extra_movement_us_delta": round(self.extra_movement_us_delta, 2),
            "extra_event_node_delta": self.extra_event_node_delta,
            "bubble_us_delta": round(self.bubble_us_delta, 2),
            "summary": self.summary,
            "root_causes": [r.to_dict() for r in self.root_causes],
        }


def analyze_pre_run_no_benefit(
    metrics: DagMetrics,
    rec: GraphRecommendation,
    profiling: Optional[ProfilingDataset],
    soc: SocSpec,
) -> List[NoBenefitReason]:
    """Explain from single-stream Baseline why a graph has low/no multi-stream gain."""
    reasons: List[NoBenefitReason] = []

    if rec.is_dynamic:
        reasons.append(
            NoBenefitReason(
                code="DYNAMIC_SHAPE_EXCLUDED",
                severity="medium",
                title="动态 Shape 图不在静态自动多流推荐范围内",
                explanation="当前主线自动多流推荐限定于静态 Shape 图；动态 Shape 请参考支线瓶颈诊断。",
                evidence={"graph_name": rec.graph_name},
                recommended_next_steps=[
                    "若输入 shape 档位有限，优先评估静态分档编译。",
                    "如需探索动态多流，需显式开启 ENABLE_DYNAMIC_SHAPE_MULTI_STREAM=1。",
                ],
            )
        )
        return reasons

    # Only emit no-benefit causes when recommended config is default or speedup is marginal (<1.10x)
    if rec.recommended_config != "default" and rec.predicted_speedup >= 1.10:
        return reasons

    if metrics.theoretical_speedup < 1.05 or metrics.min_path_cover_width <= 1:
        reasons.append(
            NoBenefitReason(
                code="SERIAL_BOUND",
                severity="high",
                title="图拓扑高度串行，缺乏可并行分支（先天上限低）",
                explanation=(
                    f"串行总耗时 {metrics.serial_duration_us:.1f}us，关键路径耗时 {metrics.critical_path_us:.1f}us，"
                    f"理论最大加速比仅 {metrics.theoretical_speedup:.2f}x（最小路径覆盖宽度={metrics.min_path_cover_width}）。"
                ),
                evidence={
                    "serial_duration_us": round(metrics.serial_duration_us, 2),
                    "critical_path_us": round(metrics.critical_path_us, 2),
                    "theoretical_speedup": round(metrics.theoretical_speedup, 4),
                    "min_path_cover_width": metrics.min_path_cover_width,
                },
                recommended_next_steps=[
                    "无需折腾多流，保持 default。",
                    "转向关键路径重算子优化、算子融合（Autofuse / torch_npu 融合算子）或量化。",
                ],
            )
        )

    if (
        metrics.control_edge_speedup_loss >= 0.05
        or metrics.stream_label_duration_ratio >= 0.30
    ):
        reasons.append(
            NoBenefitReason(
                code="CTRL_DEP_LOCKED",
                severity="high",
                title="控制边或 _stream_label 锁死了潜在并行度",
                explanation=(
                    f"仅看数据依赖时理论加速可达 {metrics.data_only_theoretical_speedup:.2f}x，"
                    f"但加入控制边后降至 {metrics.theoretical_speedup:.2f}x；"
                    f"_stream_label 串行组锁定了 {metrics.stream_label_duration_ratio:.1%} 的耗时。"
                ),
                evidence={
                    "data_only_theoretical_speedup": round(
                        metrics.data_only_theoretical_speedup, 4
                    ),
                    "theoretical_speedup": round(metrics.theoretical_speedup, 4),
                    "control_edge_count": metrics.control_edge_count,
                    "stream_label_duration_ratio": round(
                        metrics.stream_label_duration_ratio, 4
                    ),
                },
                recommended_next_steps=[
                    "排查并清理非必要的控制边（input: op:-1）。",
                    "拆分过大的 _stream_label 串行组后重新分析。",
                ],
            )
        )

    if metrics.avg_cube_core_util >= 0.85 or metrics.avg_vec_core_util >= 0.85:
        reasons.append(
            NoBenefitReason(
                code="CORE_SATURATED",
                severity="high",
                title="单算子已基本占满 AIC/AIV 核，并发只能排队争核",
                explanation=(
                    f"AIC 加权核占用 {metrics.avg_cube_core_util:.0%}（上限 {soc.ai_core_cnt}），"
                    f"AIV 加权核占用 {metrics.avg_vec_core_util:.0%}（上限 {soc.vector_core_cnt}）。"
                    "同类算子分到多条流仍会在硬件调度器里串行抢核。"
                ),
                evidence={
                    "avg_cube_core_util": round(metrics.avg_cube_core_util, 4),
                    "avg_vec_core_util": round(metrics.avg_vec_core_util, 4),
                },
                recommended_next_steps=[
                    "仅当 Cube 与 Vector 耗时都可观时才尝试 cv 异构并行。",
                    "或结合算子控核（_op_aicore_num / _op_vectorcore_num）再评估双流。",
                ],
            )
        )

    if metrics.high_mte2_duration_ratio >= 0.45:
        non_def_sims = [s for s in rec.all_simulations if s.config.label != "default"]
        peak_ws = max(
            (getattr(s, "peak_concurrent_ws_mb", 0.0) for s in non_def_sims),
            default=0.0,
        )
        l2_risk = "low"
        saw_unknown = False
        for s in non_def_sims:
            r_val = getattr(s, "l2_thrashing_risk", "low")
            if r_val == "high":
                l2_risk = "high"
                break
            if r_val == "medium":
                l2_risk = "medium"
            elif r_val == "unknown":
                saw_unknown = True
        if l2_risk == "low" and saw_unknown:
            l2_risk = "unknown"
        l2_note = (
            f"（多流峰值并发工作集约 {peak_ws:.1f}MB，L2 驱逐风险：{l2_risk}）"
            if peak_ws > 0.0 or l2_risk != "low"
            else ""
        )
        pipe_split = ""
        if metrics.dual_saturated_duration_ratio > 0.01:
            pipe_split = (
                f"（其中访存受限 {metrics.pure_memory_bound_duration_ratio:.1%}，"
                f"计算与访存双满载 {metrics.dual_saturated_duration_ratio:.1%}）"
            )
        reasons.append(
            NoBenefitReason(
                code="BANDWIDTH_BOUND",
                severity="high",
                title="高 MTE2 访存压力与 L2 驱逐风险：多流并发易引发 L2 Cache 驱逐与争抢",
                explanation=(
                    f"高 MTE2 算子（MTE2>=0.5）占总耗时 {metrics.high_mte2_duration_ratio:.1%}"
                    f"{pipe_split}{l2_note}，并发执行易破坏 L2 时间局部性、引发 L2 Cache 驱逐"
                    "与访存通路/核资源争抢，拉长单算子耗时并抵消并行收益。"
                ),
                evidence={
                    "high_mte2_duration_ratio": round(
                        metrics.high_mte2_duration_ratio, 4
                    ),
                    "pure_memory_bound_duration_ratio": round(
                        metrics.pure_memory_bound_duration_ratio, 4
                    ),
                    "dual_saturated_duration_ratio": round(
                        metrics.dual_saturated_duration_ratio, 4
                    ),
                    "peak_concurrent_ws_mb": round(peak_ws, 2),
                    "l2_thrashing_risk": l2_risk,
                },
                recommended_next_steps=[
                    "优先优化项：先做算子融合（如 Attention/LayerNorm 融合、Autofuse/SuperKernel），"
                    "将中间张量留在片上 L1/UB 消费，直接减少中间张量读写与搬运小算子。",
                    "二期挖潜：对剩余高 MTE2 权重算子评估权重 NZ 格式、权重预取（Prefetch）或量化。",
                    "不建议：高 MTE2 算子主导且存在 L2 驱逐风险，不建议开启多流或算子控核。",
                ],
            )
        )

    if metrics.tiny_op_ratio >= 0.45 or (
        profiling is not None and profiling.bubble_ratio >= 0.20
    ):
        reasons.append(
            NoBenefitReason(
                code="TINY_OP_LAUNCH_BOUND",
                severity="medium",
                title="<10us 小算子碎片或任务调度空洞（Bubble）主导，同步开销易吞噬并行收益",
                explanation=(
                    f"<10us 小算子占比 {metrics.tiny_op_ratio:.1%}（{metrics.tiny_op_count} 个）"
                    + (
                        f"，时间线 Bubble 占比 {profiling.bubble_ratio:.1%}。"
                        if profiling is not None
                        else "。"
                    )
                ),
                evidence={
                    "tiny_op_count": metrics.tiny_op_count,
                    "tiny_op_ratio": round(metrics.tiny_op_ratio, 4),
                    "bubble_ratio": round(profiling.bubble_ratio, 4)
                    if profiling
                    else None,
                },
                recommended_next_steps=[
                    "先做 Autofuse / SuperKernel 合并小算子、降低 task 数量，再评估是否需要多流。",
                ],
            )
        )

    # Check if best simulated non-default candidate lost primarily to event sync overhead
    non_def = [s for s in rec.all_simulations if s.config.label != "default"]
    if non_def and not reasons:
        best = non_def[0]
        if best.event_overhead_us > 0 and best.cross_stream_events >= 4:
            reasons.append(
                NoBenefitReason(
                    code="SYNC_OVERHEAD_EXCEEDS_GAIN",
                    severity="medium",
                    title="跨流 Event 同步与流尾不均衡抵消了并行收益",
                    explanation=(
                        f"最优多流候选 {best.config.label} 引入 {best.cross_stream_events} 次跨流同步"
                        f"（估算开销 {best.event_overhead_us:.1f}us），最终预测加速仅 {best.predicted_speedup:.2f}x。"
                    ),
                    evidence={
                        "best_candidate": best.config.label,
                        "cross_stream_events": best.cross_stream_events,
                        "event_overhead_us": round(best.event_overhead_us, 2),
                        "predicted_speedup": round(best.predicted_speedup, 4),
                    },
                    recommended_next_steps=[
                        "保持 default；若确需并行，先合并紧耦合算子减少跨流切边。",
                    ],
                )
            )

    return reasons


def _merge_intervals(ivs: Sequence[Tuple[float, float]]) -> List[Tuple[float, float]]:
    ordered = sorted((s, e) for s, e in ivs if e > s)
    if not ordered:
        return []
    merged = [ordered[0]]
    for s, e in ordered[1:]:
        ps, pe = merged[-1]
        if s <= pe:
            merged[-1] = (ps, max(pe, e))
        else:
            merged.append((s, e))
    return merged


def _compute_overlap_and_side_share(
    dataset: ProfilingDataset,
) -> Tuple[float, int, float]:
    """Compute ``(overlap_pct, stream_count, side_workload_ratio)`` on one steady step."""
    if not dataset.has_stream_id:
        return 0.0, 0, 0.0
    window = select_steady_step_records(dataset.records)
    if not window:
        return 0.0, len(dataset.distinct_stream_ids), 0.0

    by_stream: Dict[int, List[Tuple[float, float]]] = defaultdict(list)
    for r in window:
        if r.stream_id is None:
            continue
        by_stream[r.stream_id].append((r.start_us, r.end_us))

    stream_count = len(by_stream)
    if stream_count <= 1:
        return 0.0, stream_count, 0.0

    main_sid = max(
        by_stream.keys(),
        key=lambda sid: sum(e - s for s, e in by_stream[sid]),
    )
    main_busy = _merge_intervals(by_stream[main_sid])
    side_intervals: List[Tuple[float, float]] = []
    for sid, ivs in by_stream.items():
        if sid != main_sid:
            side_intervals.extend(ivs)
    side_busy = _merge_intervals(side_intervals)
    main_len = sum(e - s for s, e in main_busy)
    side_len = sum(e - s for s, e in side_busy)
    total_len = main_len + side_len
    side_share = (side_len / total_len) if total_len > 0 else 0.0
    if side_len <= 0:
        return 0.0, stream_count, 0.0

    overlap = 0.0
    i = j = 0
    while i < len(main_busy) and j < len(side_busy):
        s = max(main_busy[i][0], side_busy[j][0])
        e = min(main_busy[i][1], side_busy[j][1])
        if e > s:
            overlap += e - s
        if main_busy[i][1] < side_busy[j][1]:
            i += 1
        else:
            j += 1
    return (overlap / side_len) * 100.0, stream_count, side_share


def compute_real_overlap_pct(dataset: ProfilingDataset) -> Tuple[float, int]:
    """Compute real multi-stream ``overlap_pct`` per ``timeline-overlap-check.md``.

    Uses a single steady-state step window isolated from ``dataset.records``.
    """
    overlap_pct, stream_count, _ = _compute_overlap_and_side_share(dataset)
    return overlap_pct, stream_count


def diagnose_post_verify_mismatch(
    config_label: str,
    baseline_prof: ProfilingDataset,
    candidate_prof: ProfilingDataset,
    *,
    baseline_graph: Optional[GeGraph] = None,
    candidate_graph: Optional[GeGraph] = None,
    actual_speedup_override: Optional[float] = None,
) -> MismatchDiagnosis:
    """Compare baseline vs multi-stream profiling & graphs to prove why speedup vanished."""
    base_wall = baseline_prof.total_wall_us
    cand_wall = candidate_prof.total_wall_us
    actual_sp = (
        actual_speedup_override
        if actual_speedup_override is not None
        else ((base_wall / cand_wall) if cand_wall > 0 else 1.0)
    )

    _, base_streams, _ = _compute_overlap_and_side_share(baseline_prof)
    overlap_pct, cand_streams, side_share = _compute_overlap_and_side_share(
        candidate_prof
    )

    if cand_streams == 0:
        p_status = "UNKNOWN_NO_STREAM_ID"
    elif cand_streams == 1:
        p_status = "NO_STREAM_SPLIT"
    elif overlap_pct < 15.0:
        p_status = "FAKE_PARALLEL"
    elif overlap_pct < 45.0:
        p_status = "PARTIAL_OVERLAP"
    else:
        p_status = "TRUE_PARALLEL"

    # Per-op duration inflation across ops present in both runs
    base_sum = 0.0
    cand_sum = 0.0
    matched = 0
    inflated_list: List[Dict[str, object]] = []

    for op_name, b_op in baseline_prof.op_summaries.items():
        c_op = candidate_prof.op_summaries.get(op_name)
        if c_op is None or b_op.median_duration_us <= 0:
            continue
        matched += 1
        base_sum += b_op.median_duration_us
        cand_sum += c_op.median_duration_us
        delta_us = c_op.median_duration_us - b_op.median_duration_us
        ratio = c_op.median_duration_us / b_op.median_duration_us
        if delta_us > 1.0 and ratio >= 1.10:
            inflated_list.append(
                {
                    "op_name": op_name,
                    "op_type": b_op.op_type,
                    "baseline_us": round(b_op.median_duration_us, 2),
                    "candidate_us": round(c_op.median_duration_us, 2),
                    "inflation_ratio": round(ratio, 3),
                    "delta_us": round(delta_us, 2),
                }
            )

    inflation_ratio = (cand_sum / base_sum) if base_sum > 0 else 1.0
    inflated_list.sort(key=lambda x: -float(x["delta_us"]))

    # Extra movement / event node delta
    move_types = {"TensorMove", "MemSet", "TransData", "BroadcastTo"}
    b_move_cnt = 0
    b_move_us = 0.0
    for op_sum in baseline_prof.op_summaries.values():
        if op_sum.op_type in move_types:
            b_move_cnt += 1
            b_move_us += op_sum.median_duration_us
    c_move_cnt = 0
    c_move_us = 0.0
    for op_sum in candidate_prof.op_summaries.values():
        if op_sum.op_type in move_types:
            c_move_cnt += 1
            c_move_us += op_sum.median_duration_us
    move_cnt_delta = c_move_cnt - b_move_cnt
    move_us_delta = c_move_us - b_move_us

    event_delta = 0
    if baseline_graph is not None and candidate_graph is not None:
        base_id = normalize_ge_graph_identity(baseline_graph.name)
        cand_id = normalize_ge_graph_identity(candidate_graph.name)
        same_name = bool(base_id) and bool(cand_id) and base_id == cand_id
        same_stage = (
            not baseline_graph.stage_name
            or not candidate_graph.stage_name
            or baseline_graph.stage_name == candidate_graph.stage_name
        )
        if same_name and same_stage:
            event_types = {"Send", "Recv", "EventRecord", "EventWait", "StreamActive"}
            b_ev = sum(1 for n in baseline_graph.nodes if n.op_type in event_types)
            c_ev = sum(1 for n in candidate_graph.nodes if n.op_type in event_types)
            event_delta = c_ev - b_ev

    bubble_delta = candidate_prof.bubble_us - baseline_prof.bubble_us

    root_causes: List[NoBenefitReason] = []
    if p_status == "UNKNOWN_NO_STREAM_ID":
        root_causes.append(
            NoBenefitReason(
                code="STREAM_ID_UNAVAILABLE",
                severity="medium",
                title="Profiling 缺少 Stream ID，无法判定切流与跨流重叠率",
                explanation=(
                    "候选 Profiling 的稳态窗口中没有可用的流号信息，"
                    "仅可对比算子耗时与端到端加速比，无法判定是否实际切流或计算跨流 overlap_pct。"
                ),
                evidence={
                    "candidate_has_stream_id": candidate_prof.has_stream_id,
                    "candidate_stream_count": cand_streams,
                },
                recommended_next_steps=[
                    "使用 msprof 采集含 Stream ID 列的 op_summary*.csv 以核验实际切流与跨流重叠率。",
                ],
            )
        )
    elif p_status == "NO_STREAM_SPLIT":
        root_causes.append(
            NoBenefitReason(
                code="NO_STREAM_SPLIT",
                severity="high",
                title="算子实际未切分到多条 Stream",
                explanation=f"多流运行中仅观测到 {cand_streams} 条活跃流，配置可能未生效或所有算子被 GE 合并回主流。",
                evidence={"candidate_stream_count": cand_streams},
                recommended_next_steps=[
                    "检查 plog 确认 MiniDAGStreamPass / EnableCvParallel 是否实际触发。",
                    "检查是否同时设置了 --enable_single_stream 或自定义 Pass 被覆盖。",
                ],
            )
        )
    elif p_status == "FAKE_PARALLEL":
        root_causes.append(
            NoBenefitReason(
                code="FAKE_PARALLEL_EARLY_SYNC",
                severity="high",
                title="已分流但实际时间线几乎无重叠（假并行）",
                explanation=(
                    f"虽分出 {cand_streams} 条流，但实测 overlap_pct 仅 {overlap_pct:.1f}%，"
                    "通常因跨流 EventWait 过早阻塞或 GE 将副流消费者前处理重排到主流关键路径前。"
                ),
                evidence={
                    "candidate_stream_count": cand_streams,
                    "real_overlap_pct": round(overlap_pct, 2),
                },
                recommended_next_steps=[
                    "改用带 MINIDAG_PROFILING_PATH 的加权模式或 MainStream 减少跨流依赖。",
                    "对照 trace_view 检查副流输出在主流上的首次消费/EventWait 位置。",
                ],
            )
        )

    if inflation_ratio >= 1.10 and p_status in {"PARTIAL_OVERLAP", "TRUE_PARALLEL"}:
        if actual_sp >= 1.05:
            root_causes.append(
                NoBenefitReason(
                    code="BENIGN_CORE_SHARING_INFLATION",
                    severity="low",
                    title="多流块级核共享导致单算子耗时拉长（端到端仍获净正收益）",
                    explanation=(
                        f"实测 overlap_pct={overlap_pct:.1f}%、端到端加速 {actual_sp:.2f}x；"
                        f"并发共享核期间同批 {matched} 个算子累计耗时拉长至 {inflation_ratio:.2f}x，"
                        "属正常块共享现象，多流吞吐收益大于单算子膨胀。"
                    ),
                    evidence={
                        "actual_speedup": round(actual_sp, 4),
                        "real_overlap_pct": round(overlap_pct, 2),
                        "op_duration_inflation_ratio": round(inflation_ratio, 4),
                        "top_inflated_ops": inflated_list[:5],
                    },
                    recommended_next_steps=[
                        "若希望进一步压榨收益，可对高膨胀同引擎算子尝试流级/算子级控核验证是否能降低争用。",
                    ],
                )
            )
        else:
            root_causes.append(
                NoBenefitReason(
                    code="HARDWARE_CONTENTION_INFLATION",
                    severity="high",
                    title="真实并行但单算子耗时显著膨胀（L2 Cache 驱逐 / 访存争抢或核排队）",
                    explanation=(
                        f"实测 overlap_pct={overlap_pct:.1f}%，但同批 {matched} 个算子的累计耗时膨胀至单流的 "
                        f"{inflation_ratio:.2f}x，硬件资源争抢吃掉了并行收益。"
                    ),
                    evidence={
                        "real_overlap_pct": round(overlap_pct, 2),
                        "op_duration_inflation_ratio": round(inflation_ratio, 4),
                        "top_inflated_ops": inflated_list[:5],
                    },
                    recommended_next_steps=[
                        "减少并发流数（如降到 2）或切换至 cv 异构并行。",
                        "非高 MTE2 场景可配合控核（_op_aicore_num / _op_vectorcore_num），"
                        "高 MTE2 场景优先算子融合减少 L2 访存压力。",
                    ],
                )
            )

    if (
        move_us_delta > max(5.0, 0.03 * base_wall)
        or move_cnt_delta >= 2
        or event_delta >= 10
    ):
        root_causes.append(
            NoBenefitReason(
                code="EXTRA_MEMORY_OR_SYNC_OVERHEAD",
                severity="medium",
                title="多流引入额外搬运/内存冲突或高频 Event 同步开销",
                explanation=(
                    f"搬运/清零算子变化 {move_cnt_delta:+d} 个（耗时 {move_us_delta:+.1f}us），"
                    f"图内同步节点变化 {event_delta:+d} 个。"
                ),
                evidence={
                    "extra_movement_op_delta": move_cnt_delta,
                    "extra_movement_us_delta": round(move_us_delta, 2),
                    "extra_event_node_delta": event_delta,
                },
                recommended_next_steps=[
                    "降低流数上限或改用 MainStream 减少跨流边与内存复用冲突。",
                ],
            )
        )

    if bubble_delta > max(10.0, 0.05 * base_wall):
        root_causes.append(
            NoBenefitReason(
                code="HOST_BUBBLE_REGRESSION",
                severity="medium",
                title="多流后时间线 Bubble 增大（任务调度或跨流同步等待增加）",
                explanation=f"多流后 Bubble 耗时增加 {bubble_delta:+.1f}us，抵消了计算重叠收益。",
                evidence={
                    "baseline_bubble_us": round(baseline_prof.bubble_us, 2),
                    "candidate_bubble_us": round(candidate_prof.bubble_us, 2),
                    "bubble_us_delta": round(bubble_delta, 2),
                },
                recommended_next_steps=[
                    "优先合并 <10us 小算子（Autofuse / SuperKernel）降低任务调度与跨流同步开销，或回退 default。",
                ],
            )
        )

    if (
        actual_sp < 1.05
        and p_status in {"PARTIAL_OVERLAP", "TRUE_PARALLEL"}
        and not root_causes
    ):
        if side_share < 0.18:
            root_causes.append(
                NoBenefitReason(
                    code="LOW_SIDE_STREAM_COVERAGE",
                    severity="medium",
                    title="副流分摊计算量占比过低，并行收益被固定启动与同步开销抵消",
                    explanation=(
                        f"虽实测 overlap_pct={overlap_pct:.1f}% 且单算子膨胀仅 {inflation_ratio:.2f}x，"
                        f"但副流耗时仅占总核耗时的 {side_share:.1%}，理论节省有限且被额外流/同步开销抵消。"
                    ),
                    evidence={
                        "real_overlap_pct": round(overlap_pct, 2),
                        "side_workload_ratio": round(side_share, 4),
                        "op_duration_inflation_ratio": round(inflation_ratio, 4),
                    },
                    recommended_next_steps=[
                        "改用 LoadBalance 均衡切分多分支，或将过小的副流分支合并回主流以减少同步开销。",
                    ],
                )
            )
        else:
            root_causes.append(
                NoBenefitReason(
                    code="LAUNCH_OR_SYNC_OVERHEAD_OFFSET",
                    severity="medium",
                    title="固定图启动/同步开销与轻度算子膨胀抵消了重叠收益",
                    explanation=(
                        f"实测 overlap_pct={overlap_pct:.1f}%（副流占比 {side_share:.1%}），"
                        f"单算子膨胀 {inflation_ratio:.2f}x，结合流启动与跨流同步开销后净加速仅 {actual_sp:.2f}x。"
                    ),
                    evidence={
                        "real_overlap_pct": round(overlap_pct, 2),
                        "side_workload_ratio": round(side_share, 4),
                        "op_duration_inflation_ratio": round(inflation_ratio, 4),
                        "actual_speedup": round(actual_sp, 4),
                    },
                    recommended_next_steps=[
                        "尝试减少流数降低同步开销，或优先对小算子进行融合后再评估多流。",
                    ],
                )
            )

    summary = _build_mismatch_summary(
        config_label=config_label,
        parallel_status=p_status,
        cand_streams=cand_streams,
        overlap_pct=overlap_pct,
        side_share=side_share,
        inflation_ratio=inflation_ratio,
        event_delta=event_delta,
        move_us_delta=move_us_delta,
        bubble_delta=bubble_delta,
        base_wall=base_wall,
        actual_sp=actual_sp,
    )

    return MismatchDiagnosis(
        config_label=config_label,
        baseline_wall_us=base_wall,
        candidate_wall_us=cand_wall,
        actual_speedup=actual_sp,
        baseline_stream_count=base_streams,
        candidate_stream_count=cand_streams,
        real_overlap_pct=overlap_pct,
        parallel_status=p_status,
        matched_op_count=matched,
        op_duration_inflation_ratio=inflation_ratio,
        top_inflated_ops=inflated_list[:8],
        extra_movement_op_delta=move_cnt_delta,
        extra_movement_us_delta=move_us_delta,
        extra_event_node_delta=event_delta,
        bubble_us_delta=bubble_delta,
        summary=summary,
        root_causes=root_causes,
    )


def _build_mismatch_summary(
    *,
    config_label: str,
    parallel_status: str,
    cand_streams: int,
    overlap_pct: float,
    side_share: float,
    inflation_ratio: float,
    event_delta: int,
    move_us_delta: float,
    bubble_delta: float,
    base_wall: float,
    actual_sp: float,
) -> str:
    """Build a concise plain-Chinese causal conclusion for post-verify mismatch."""
    pct = (actual_sp - 1.0) * 100.0
    if actual_sp < 0.995:
        outcome = f"反而劣化 {pct:.1f}%（{actual_sp:.3f}x）"
    elif actual_sp < 1.05:
        outcome = f"仅提速 {pct:+.1f}%（{actual_sp:.3f}x，未达 1.05x 门禁）"
    else:
        outcome = f"净提速 {pct:+.1f}%（{actual_sp:.3f}x）"

    if parallel_status == "UNKNOWN_NO_STREAM_ID":
        return (
            f"配置 {config_label} 的 Profiling 缺少 Stream ID，无法判定流数与跨流重叠率，"
            f"最终端到端{outcome}；如需切流实锤请改用含 Stream ID 的 op_summary.csv。"
        )
    if parallel_status == "NO_STREAM_SPLIT":
        return (
            f"配置 {config_label} 未切分到多条流（仅 {cand_streams} 条活跃流），"
            f"最终端到端{outcome}，请检查多流 Pass 是否生效。"
        )
    if parallel_status == "FAKE_PARALLEL":
        return (
            f"配置 {config_label} 虽分出 {cand_streams} 条流，但重叠率仅 {overlap_pct:.1f}%（假并行），"
            f"未能形成有效并发，最终端到端{outcome}。"
        )

    par_word = "真并发" if parallel_status == "TRUE_PARALLEL" else "部分并发"
    lead = f"配置 {config_label} 开多流后触发了{par_word}（重叠 {overlap_pct:.1f}%）"

    if actual_sp >= 1.05:
        if inflation_ratio >= 1.10:
            return (
                f"{lead}，虽存在单算子轻度变慢 {inflation_ratio:.2f}x（核/访存共享），"
                f"但并发重叠收益大于争抢代价，最终端到端{outcome}。"
            )
        return (
            f"{lead}，单算子耗时稳定（膨胀 {inflation_ratio:.2f}x），"
            f"并发重叠有效兑现，最终端到端{outcome}。"
        )

    extra_parts: List[str] = []
    if event_delta > 0:
        extra_parts.append(f"+{event_delta} 个跨流同步节点")
    if move_us_delta > 20.0:
        extra_parts.append(f"+{move_us_delta:.1f}us 额外搬运")
    if not extra_parts and bubble_delta > max(10.0, 0.05 * base_wall):
        extra_parts.append(f"+{bubble_delta:.1f}us 调度等待空洞")

    if len(extra_parts) == 1 and event_delta > 0:
        extra_clause = f"再叠加上 {extra_parts[0]}带来的调度等待"
    elif extra_parts:
        extra_clause = f"再叠加上 {'、'.join(extra_parts)}带来的调度与同步开销"
    else:
        extra_clause = ""

    if inflation_ratio >= 1.05:
        drag = (
            f"并发争抢让单算子整体变慢 {inflation_ratio:.2f}x"
            "（L2 Cache 驱逐 / 访存争抢或核排队）"
        )
        if extra_clause:
            return (
                f"{lead}，但{drag}，{extra_clause}，把重叠省出来的时间全吃掉了，"
                f"最终端到端{outcome}。"
            )
        return f"{lead}，但{drag}，把重叠省出来的时间全吃掉了，最终端到端{outcome}。"

    if extra_clause:
        return (
            f"{lead}，但{extra_clause.replace('再叠加上 ', '引入了 ')}，"
            f"把重叠省出来的时间全吃掉了，最终端到端{outcome}。"
        )
    if side_share < 0.18:
        return (
            f"{lead}，但副流计算占比仅 {side_share:.1%}，固定启动与同步开销吃掉了并发收益，"
            f"最终端到端{outcome}。"
        )
    return f"{lead}，但固定启动与跨流同步开销抵消了并发收益，最终端到端{outcome}。"
