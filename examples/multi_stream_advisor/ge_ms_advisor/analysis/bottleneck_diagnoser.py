#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# ----------------------------------------------------------------------------
# Copyright (c) 2026 Huawei Technologies Co., Ltd.
# This program is free software; you can redistribute it and/or modify it under the terms and conditions of
# CANN Open Software License Agreement Version 2.0 (the "License").
# Please refer to the License for details. You may not use this file except in compliance with the License.
# THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
# INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
# See LICENSE in the root of the software repository for the full text of the License.
# ----------------------------------------------------------------------------

"""GE graph + profiling bottleneck diagnoser (covers static & dynamic shapes)."""

from __future__ import annotations

from collections import defaultdict, deque
from dataclasses import dataclass, field
from typing import Dict, List, Optional, Sequence, Set, Tuple

from ..parsers.ge_proto_parser import GeGraph
from ..parsers.profiling_parser import ProfilingDataset
from ..parsers.soc_detector import SocSpec
from .dag_metrics import DagMetrics
from .graph_classifier import DiscoveredGraphBundle

_MOVEMENT_OP_TYPES = frozenset(
    {
        "TransData",
        "Cast",
        "BroadcastTo",
        "MemSet",
        "TensorMove",
        "Reshape",
        "Transpose",
        "TransposeD",
        "Concat",
        "ConcatD",
        "ConcatV2",
        "Slice",
        "StridedSlice",
        "Pad",
        "PadD",
        "Expand",
        "ExpandD",
        "Copy",
    }
)

_HCCL_OP_PREFIXES = (
    "Hcom",
    "AllReduce",
    "AllGather",
    "ReduceScatter",
    "AllToAll",
    "Send",
    "Receive",
)


@dataclass
class BottleneckFinding:
    finding_id: str
    graph_name: str
    category: str
    severity: str  # "high" | "medium" | "low"
    title: str
    impact_us: float
    impact_ratio: float
    summary: str
    evidence: Dict[str, object] = field(default_factory=dict)
    ge_remediations: List[str] = field(default_factory=list)
    model_or_op_remediations: List[str] = field(default_factory=list)
    related_skills: List[str] = field(default_factory=list)

    def to_dict(self) -> Dict[str, object]:
        return {
            "finding_id": self.finding_id,
            "graph_name": self.graph_name,
            "category": self.category,
            "severity": self.severity,
            "title": self.title,
            "impact_us": round(self.impact_us, 2),
            "impact_ratio": round(self.impact_ratio, 4),
            "summary": self.summary,
            "evidence": self.evidence,
            "ge_remediations": self.ge_remediations,
            "model_or_op_remediations": self.model_or_op_remediations,
            "related_skills": self.related_skills,
        }


_AGG_BARRIER_OP_TYPES = frozenset(
    {
        "Concat",
        "ConcatD",
        "ConcatV2",
        "ConcatV2D",
        "Stack",
        "Pack",
        "AddN",
    }
)

_REWRITABLE_LAYOUT_OP_TYPES = frozenset(
    {
        "TransData",
        "Cast",
        "Transpose",
        "TransposeD",
        "Copy",
        "TensorMove",
    }
)


def _compute_dag_cp(
    node_durs: Dict[str, float], edges: Sequence[Tuple[str, str]]
) -> float:
    """Compute critical-path duration (us) for an arbitrary subset of edges."""
    if not node_durs:
        return 0.0
    succ: Dict[str, List[str]] = defaultdict(list)
    indeg: Dict[str, int] = {n: 0 for n in node_durs}
    for u, v in edges:
        if u in node_durs and v in node_durs and u != v:
            succ[u].append(v)
            indeg[v] += 1
    q = deque(n for n, d in indeg.items() if d == 0)
    dp = {n: node_durs[n] for n in node_durs}
    while q:
        u = q.popleft()
        for v in succ[u]:
            cand = dp[u] + node_durs[v]
            if cand > dp[v]:
                dp[v] = cand
            indeg[v] -= 1
            if indeg[v] == 0:
                q.append(v)
    return max(dp.values(), default=0.0)


def _build_collapsed_active_edges(
    graph: GeGraph, active_set: Set[str]
) -> List[Tuple[str, str]]:
    """Collapse edges through zero-duration structural nodes among active compute ops."""
    adj: Dict[str, List[str]] = defaultdict(list)
    for e in graph.edges:
        adj[e.src].append(e.dst)
    collapsed: Set[Tuple[str, str]] = set()
    for u in active_set:
        q = deque(adj.get(u, ()))
        visited: Set[str] = set()
        while q:
            cur = q.popleft()
            if cur in visited:
                continue
            visited.add(cur)
            if cur in active_set:
                if cur != u:
                    collapsed.add((u, cur))
            else:
                for nxt in adj.get(cur, ()):
                    if nxt not in visited:
                        q.append(nxt)
    return sorted(collapsed)


def _find_contiguous_tiny_chains(
    graph: GeGraph, metrics: DagMetrics, max_dur_us: float = 10.0, min_len: int = 4
) -> List[List[str]]:
    """Find contiguous chains of micro-ops (especially Vector/Elemwise)."""
    succs: Dict[str, List[str]] = defaultdict(list)
    preds: Dict[str, List[str]] = defaultdict(list)
    for e in graph.data_edges:
        succs[e.src].append(e.dst)
        preds[e.dst].append(e.src)

    def _is_tiny(name: str) -> bool:
        en = metrics.enriched_nodes.get(name)
        return bool(en and en.is_active and 0.0 < en.duration_us < max_dur_us)

    visited: Set[str] = set()
    chains: List[List[str]] = []
    for node in graph.nodes:
        name = node.name
        if name in visited or not _is_tiny(name):
            continue
        # Start chain if no tiny predecessor (or predecessor already visited)
        tiny_preds = [p for p in preds.get(name, ()) if _is_tiny(p)]
        if tiny_preds and all(p not in visited for p in tiny_preds):
            continue
        chain = [name]
        visited.add(name)
        cur = name
        while True:
            tiny_next = []
            for v in succs.get(cur, ()):
                if _is_tiny(v) and v not in visited:
                    tiny_next.append(v)
            if not tiny_next:
                break
            nxt = tiny_next[0]
            chain.append(nxt)
            visited.add(nxt)
            cur = nxt
        if len(chain) >= min_len:
            chains.append(chain)
    return sorted(chains, key=len, reverse=True)


def diagnose_graph_bottlenecks(
    bundle: DiscoveredGraphBundle,
    metrics: DagMetrics,
    profiling: Optional[ProfilingDataset],
    soc: SocSpec,
) -> List[BottleneckFinding]:
    """Run all static & dynamic GE graph bottleneck checks and map remediations."""
    graph = bundle.primary_graph
    gname = bundle.graph_name
    total_us = max(metrics.serial_duration_us, 1e-6)
    findings: List[BottleneckFinding] = []
    seq = 0

    def _next_id(prefix: str) -> str:
        nonlocal seq
        seq += 1
        return f"{prefix}_{seq:02d}"

    # Build neighbor lookup for context reporting
    preds_map: Dict[str, List[str]] = defaultdict(list)
    succs_map: Dict[str, List[str]] = defaultdict(list)
    for e in graph.data_edges:
        preds_map[e.dst].append(e.src)
        succs_map[e.src].append(e.dst)

    # ------------------------------------------------------------------
    # Rule 1: Critical-path heavy ops (Amdahl bottleneck)
    # ------------------------------------------------------------------
    cp_ranked = sorted(
        (
            (
                name,
                metrics.enriched_nodes[name].duration_us,
                metrics.enriched_nodes[name].node.op_type,
            )
            for name in metrics.critical_path_nodes
            if name in metrics.enriched_nodes
        ),
        key=lambda x: x[1],
        reverse=True,
    )
    mean_op_dur = (
        total_us / max(1, metrics.active_compute_nodes)
        if metrics.active_compute_nodes > 0
        else 0.0
    )
    # Require the op to stand out above the average op (avoid flagging 4 identical 25% branches)
    heavy_cp = [
        item
        for item in cp_ranked
        if (item[1] / total_us) >= 0.15
        and (
            metrics.active_compute_nodes >= 6
            or item[1] >= max(mean_op_dur * 1.35, total_us * 0.35)
        )
    ]
    top3_cp_sum = sum(x[1] for x in cp_ranked[:3])
    if heavy_cp or (
        cp_ranked
        and (top3_cp_sum / total_us) >= 0.50
        and metrics.active_compute_nodes >= 6
    ):
        impact = sum(x[1] for x in (heavy_cp or cp_ranked[:3]))
        ratio = impact / total_us
        sev = "high" if ratio >= 0.40 else "medium"
        findings.append(
            BottleneckFinding(
                finding_id=_next_id("CP"),
                graph_name=gname,
                category="CRITICAL_PATH_HEAVY_OP",
                severity=sev,
                title="关键路径重算子主导端到端耗时（Amdahl 瓶颈）",
                impact_us=impact,
                impact_ratio=ratio,
                summary=(
                    f"关键路径 Top 算子占总耗时 {ratio:.1%}（{impact:.1f}us / {total_us:.1f}us），"
                    "即使并行其他分支，端到端加速上限也受这些节点制约。"
                ),
                evidence={
                    "critical_path_us": round(metrics.critical_path_us, 2),
                    "theoretical_speedup": round(metrics.theoretical_speedup, 3),
                    "top_ops": [
                        {
                            "op_name": n,
                            "op_type": t,
                            "duration_us": round(d, 2),
                            "share": round(d / total_us, 4),
                        }
                        for n, d, t in cp_ranked[:5]
                    ],
                },
                ge_remediations=[
                    "核查重算子的输入 shape/dtype/format 是否触发非最优算子实现（如非 16/32 对齐或高精度回退）。",
                    "若重算子未占满全部 AIC/AIV 核且存在异构分支，优先评估 cv 或加权负载均衡。",
                ],
                model_or_op_remediations=[
                    "优先对该类重算子及其前后轻算子做算子融合（torch_npu 融合算子或 Autofuse/SuperKernel）。",
                    "若重算子独立卡死关键路径，可评估拆分单点重分支以降低关键路径占比。",
                ],
                related_skills=[],
            )
        )

    # ------------------------------------------------------------------
    # Rule 2: Pseudo control dependencies or overly broad _stream_label
    # ------------------------------------------------------------------
    if (
        metrics.control_edge_speedup_loss >= 0.05
        or metrics.stream_label_duration_ratio >= 0.30
    ):
        blocking_ctrl = [
            {"src": e.src, "dst": e.dst}
            for e in graph.control_edges
            if e.src in metrics.enriched_nodes and e.dst in metrics.enriched_nodes
        ][:10]
        ctrl_gain_us = max(
            0.0, metrics.critical_path_us - metrics.data_only_critical_path_us
        )
        label_us = metrics.stream_label_duration_ratio * total_us
        impact = max(ctrl_gain_us, label_us)
        sev = (
            "high"
            if (
                metrics.control_edge_speedup_loss >= 0.15
                or metrics.stream_label_duration_ratio >= 0.5
            )
            else "medium"
        )
        findings.append(
            BottleneckFinding(
                finding_id=_next_id("DEP"),
                graph_name=gname,
                category="CONTROL_DEP_OR_SERIAL_LOCK",
                severity=sev,
                title="控制边或 _stream_label 串行约束锁死可并行分支",
                impact_us=impact,
                impact_ratio=impact / total_us,
                summary=(
                    f"存在 {metrics.control_edge_count} 条控制边（去掉控制边理论加速可由 "
                    f"{metrics.theoretical_speedup:.2f}x 提升至 {metrics.data_only_theoretical_speedup:.2f}x），"
                    f"且 _stream_label 覆盖 {metrics.stream_label_duration_ratio:.1%} 的计算耗时。"
                ),
                evidence={
                    "control_edge_count": metrics.control_edge_count,
                    "speedup_with_ctrl": round(metrics.theoretical_speedup, 3),
                    "speedup_data_only": round(
                        metrics.data_only_theoretical_speedup, 3
                    ),
                    "sample_control_edges": blocking_ctrl,
                    "stream_label_groups": metrics.stream_label_groups,
                },
                ge_remediations=[
                    "排查非状态写/非通信保序的控制边来源（如前端框架插入的保守 control dependency），解除不必要的控制边。",
                    "收缩或拆分过宽的 _stream_label 串行组，仅对真正有共享状态冲突的算子保留相同标签。",
                ],
                model_or_op_remediations=[
                    "在 TorchAir/模型代码中避免把无关分支放在同一个 npu_stream_switch / 串行作用域内。",
                ],
                related_skills=[],
            )
        )

    # ------------------------------------------------------------------
    # Rule 3: Contiguous micro-op fragmentation (Launch / Fusion opportunity)
    # ------------------------------------------------------------------
    tiny_chains = _find_contiguous_tiny_chains(graph, metrics)
    if (
        tiny_chains or (metrics.tiny_op_count >= 10 and metrics.tiny_op_ratio >= 0.40)
    ) and metrics.tiny_op_duration_ratio >= 0.05:
        tiny_dur = metrics.tiny_op_duration_ratio * total_us
        tiny_type_cnt: Dict[str, int] = defaultdict(int)
        tiny_type_us: Dict[str, float] = defaultdict(float)
        for en in metrics.enriched_nodes.values():
            if en.is_active and 0.0 < en.duration_us < 10.0:
                tiny_type_cnt[en.node.op_type] += 1
                tiny_type_us[en.node.op_type] += en.duration_us
        top_tiny_types = sorted(
            tiny_type_us.items(), key=lambda x: (-x[1], -tiny_type_cnt[x[0]])
        )[:5]
        tiny_type_parts: List[str] = []
        for op_t, dur_u in top_tiny_types[:3]:
            tiny_type_parts.append(f"{op_t}({tiny_type_cnt[op_t]}个/{dur_u:.1f}us)")
        tiny_types_str = "、".join(tiny_type_parts)
        tiny_type_detail = f"，主要集中在 {tiny_types_str}" if tiny_types_str else ""
        top_tiny_ev: List[Dict[str, object]] = []
        for op_t, dur_u in top_tiny_types:
            top_tiny_ev.append(
                {
                    "op_type": op_t,
                    "count": tiny_type_cnt[op_t],
                    "total_us": round(dur_u, 2),
                }
            )
        sev = (
            "high"
            if (metrics.tiny_op_duration_ratio >= 0.25 or len(tiny_chains) >= 5)
            else "medium"
        )
        findings.append(
            BottleneckFinding(
                finding_id=_next_id("FRAG"),
                graph_name=gname,
                category="TINY_OP_FRAGMENTATION",
                severity=sev,
                title="大量 <10us 小算子碎片与连续小算子链（优先算子融合降发射与访存）",
                impact_us=tiny_dur,
                impact_ratio=metrics.tiny_op_duration_ratio,
                summary=(
                    f"共发现 {metrics.tiny_op_count} 个 <10us 小算子（占活跃算子 {metrics.tiny_op_ratio:.1%}、"
                    f"占总耗时 {metrics.tiny_op_duration_ratio:.1%}{tiny_type_detail}），"
                    f"形成 {len(tiny_chains)} 条连续小算子链。融合连续小算子可显著降低下发开销与中间张量反复读写。"
                ),
                evidence={
                    "tiny_op_count": metrics.tiny_op_count,
                    "tiny_op_ratio": round(metrics.tiny_op_ratio, 4),
                    "chain_count": len(tiny_chains),
                    "top_tiny_op_types": top_tiny_ev,
                    "top_chains": [
                        {
                            "length": len(ch),
                            "total_us": round(
                                sum(metrics.enriched_nodes[n].duration_us for n in ch),
                                2,
                            ),
                            "ops": [
                                f"{n}({metrics.enriched_nodes[n].node.op_type})"
                                for n in ch[:8]
                            ],
                        }
                        for ch in tiny_chains[:5]
                    ],
                },
                ge_remediations=[
                    (
                        "优先开启 GE 自动融合（Autofuse）或 SuperKernel，合并连续小 Vector/Elemwise 算子"
                        + (f"（重点关注 {tiny_types_str}）" if tiny_types_str else "")
                        + "，降低下发开销与中间张量反复读写。"
                    ),
                    "若同时使用自动多流，适当调小流数上限（如 2~4）或改用 MainStream 避免过多跨流 Event。",
                ],
                model_or_op_remediations=[
                    (
                        "PyTorch 侧可将连续 Norm/Activation/Add/Cast 序列替换为 torch_npu 融合算子；"
                        "ONNX/C++ 推理侧可在导出或图优化阶段开启算子融合 Pass，将细碎小算子合并为大颗粒算子。"
                    ),
                ],
                related_skills=[],
            )
        )

    # ------------------------------------------------------------------
    # Rule 4: Redundant data movement & format/dtype conversion ops
    # ------------------------------------------------------------------
    move_ops = sorted(
        (
            en
            for en in metrics.enriched_nodes.values()
            if en.is_active
            and en.node.op_type in _MOVEMENT_OP_TYPES
            and en.duration_us > 0
        ),
        key=lambda e: e.duration_us,
        reverse=True,
    )
    move_dur = sum(e.duration_us for e in move_ops)
    move_ratio = move_dur / total_us
    if move_ops and (move_ratio >= 0.05 or len(move_ops) >= 8):
        by_type: Dict[str, float] = defaultdict(float)
        for e in move_ops:
            by_type[e.node.op_type] += e.duration_us
        sorted_by_type = sorted(by_type.items(), key=lambda x: -x[1])
        top_move_str = "、".join(f"{k}({v:.1f}us)" for k, v in sorted_by_type[:3])
        td_us = by_type.get("TransData", 0.0)
        tr_us = by_type.get("Transpose", 0.0) + by_type.get("TransposeD", 0.0)
        cast_us = by_type.get("Cast", 0.0)
        bc_us = (
            by_type.get("BroadcastTo", 0.0)
            + by_type.get("Expand", 0.0)
            + by_type.get("ExpandD", 0.0)
        )
        tm_us = (
            by_type.get("TensorMove", 0.0)
            + by_type.get("MemSet", 0.0)
            + by_type.get("Copy", 0.0)
        )

        move_ge_rems: List[str] = []
        move_model_rems: List[str] = []
        move_evidence: Dict[str, object] = {
            "movement_op_count": len(move_ops),
            "by_op_type_us": {k: round(v, 2) for k, v in sorted_by_type},
            "top_ops": [
                {
                    "op_name": e.node.name,
                    "op_type": e.node.op_type,
                    "duration_us": round(e.duration_us, 2),
                    "preds": preds_map.get(e.node.name, [])[:3],
                    "succs": succs_map.get(e.node.name, [])[:3],
                }
                for e in move_ops[:6]
            ],
        }

        if td_us >= 0.20 * move_dur or td_us >= 100.0:
            move_ge_rems.append(
                f"TransData 格式转换耗时达 {td_us:.1f}us（占搬运 {td_us / move_dur:.0%}）："
                "核查精度模式（precision_mode）、前后算子 ND/NZ format 传播与相关融合 Pass，减少 Cube/Vector 间往返格式转换。"
            )
        if tr_us >= 0.20 * move_dur or tr_us >= 100.0:
            move_model_rems.append(
                f"Transpose 布局重排耗时达 {tr_us:.1f}us（占搬运 {tr_us / move_dur:.0%}）："
                "结合 Top 热点算子前后继排查布局重排来源，评估子图融合或统一前后模块 tensor layout。"
            )
        if cast_us >= 0.15 * move_dur:
            move_ge_rems.append(
                f"Cast 精度转换耗时达 {cast_us:.1f}us：核查 precision_mode 与混精黑/白名单，"
                "消除 fp16/bf16<->fp32 来回转换。"
            )
        if bc_us >= 0.15 * move_dur:
            move_model_rems.append(
                f"BroadcastTo/Expand 耗时达 {bc_us:.1f}us：检查广播形状是否可前置共享或与下游 Elemwise/Norm 算子融合。"
            )
        if tm_us >= 0.15 * move_dur:
            move_ge_rems.append(
                f"TensorMove/MemSet/Copy 耗时达 {tm_us:.1f}us：若多流开启后升高说明跨流内存复用冲突，"
                "建议减小流数或改用 cv/MainStream。"
            )
        if not move_ge_rems:
            move_ge_rems.append(
                "检查精度模式（precision_mode）与 format 传播，消除来回 Cast（如 fp16<->fp32）和冗余 TransData。"
            )
            move_ge_rems.append(
                "若多流开启后 TensorMove/MemSet 增多，说明跨流内存冲突增加，建议减小流数或调整策略。"
            )
        if not move_model_rems:
            move_model_rems.append(
                "统一前后模块 dtype 与 tensor layout，避免不必要的 contiguous()/reshape/broadcast。"
            )

        sev = "high" if move_ratio >= 0.15 else "medium"
        findings.append(
            BottleneckFinding(
                finding_id=_next_id("MOVE"),
                graph_name=gname,
                category="REDUNDANT_DATA_MOVEMENT",
                severity=sev,
                title="数据搬运与格式/精度转换算子开销偏高",
                impact_us=move_dur,
                impact_ratio=move_ratio,
                summary=(
                    f"共检测到 {len(move_ops)} 个搬运/变换算子（主要集中在 {top_move_str}），"
                    f"累计耗时 {move_dur:.1f}us（占比 {move_ratio:.1%}）。"
                ),
                evidence=move_evidence,
                ge_remediations=move_ge_rems,
                model_or_op_remediations=move_model_rems,
                related_skills=[],
            )
        )

    # ------------------------------------------------------------------
    # Rule 5: Core saturation or MTE/HBM bandwidth contention
    # ------------------------------------------------------------------
    core_saturated = (metrics.avg_cube_core_util >= 0.85) or (
        metrics.avg_vec_core_util >= 0.85
    )
    bw_heavy = metrics.high_mte2_duration_ratio >= 0.45
    if core_saturated or bw_heavy:
        reasons = []
        if metrics.avg_cube_core_util >= 0.85:
            reasons.append(
                f"AIC 加权核占用率达 {metrics.avg_cube_core_util:.0%}（上限 {soc.ai_core_cnt} 核）"
            )
        if metrics.avg_vec_core_util >= 0.85:
            reasons.append(
                f"AIV 加权核占用率达 {metrics.avg_vec_core_util:.0%}（上限 {soc.vector_core_cnt} 核）"
            )
        if bw_heavy:
            split_txt = ""
            if metrics.dual_saturated_duration_ratio > 0.01:
                split_txt = (
                    f"（访存受限 {metrics.pure_memory_bound_duration_ratio:.1%} / "
                    f"计算与访存双满载 {metrics.dual_saturated_duration_ratio:.1%}）"
                )
            reasons.append(
                f"高 MTE2 算子（MTE2>=0.5）占总耗时 {metrics.high_mte2_duration_ratio:.1%}{split_txt}"
            )
        high_core_ops = []
        high_mte2_ops = []
        for en in metrics.enriched_nodes.values():
            if not en.is_active or en.duration_us <= 0:
                continue
            is_hi_core = (
                soc.ai_core_cnt > 0 and en.cube_block_num >= 0.80 * soc.ai_core_cnt
            ) or (
                soc.vector_core_cnt > 0
                and en.vec_block_num >= 0.80 * soc.vector_core_cnt
            )
            if is_hi_core:
                high_core_ops.append(en)
            mte2_val = 0.0
            if en.profile is not None:
                mte2_val = max(
                    en.profile.aic_mte2_ratio or 0.0,
                    en.profile.aiv_mte2_ratio or 0.0,
                )
            if mte2_val >= 0.5:
                high_mte2_ops.append((en, mte2_val))
        high_core_ops.sort(key=lambda e: -e.duration_us)
        high_mte2_ops.sort(key=lambda item: -item[0].duration_us)
        high_core_dur = sum(en.duration_us for en in high_core_ops)
        impact = max(
            metrics.high_mte2_duration_ratio * total_us if bw_heavy else 0.0,
            high_core_dur,
        )
        if impact <= 0:
            impact = total_us * 0.5
        sev = (
            "high"
            if (core_saturated and bw_heavy) or metrics.high_mte2_duration_ratio >= 0.65
            else "medium"
        )
        ge_rems = (
            [
                "高 MTE2 算子主导（含访存受限或计算访存双满载）：不建议多流或算子控核"
                "（并发易触发 L2 Cache 驱逐与访存/核争抢），应优先算子融合与消除冗余搬运。",
                "若存在非高 MTE2 的独立分支，可仅尝试 cv 异构并发并实测验证。",
            ]
            if bw_heavy
            else [
                "优先尝试异构互补（cv 模式），避免同为重 Cube 或同为重 Vector 的算子同时抢核。",
                "访存压力未饱和时，可对并发抢核算子配合流级/算子级控核"
                "（_op_aicore_num / _op_vectorcore_num）限制单分支占满全核。",
                "使用带 MINIDAG_PROFILING_PATH 的加权负载均衡，让调度器感知核占用与耗时。",
            ]
        )
        res_evidence: Dict[str, object] = {
            "soc_ai_core_cnt": soc.ai_core_cnt,
            "soc_vector_core_cnt": soc.vector_core_cnt,
            "avg_cube_core_util": round(metrics.avg_cube_core_util, 4),
            "avg_vec_core_util": round(metrics.avg_vec_core_util, 4),
            "high_core_duration_ratio": round(high_core_dur / total_us, 4),
            "high_mte2_duration_ratio": round(metrics.high_mte2_duration_ratio, 4),
            "pure_memory_bound_duration_ratio": round(
                metrics.pure_memory_bound_duration_ratio, 4
            ),
            "dual_saturated_duration_ratio": round(
                metrics.dual_saturated_duration_ratio, 4
            ),
        }
        if high_mte2_ops:
            top_mte2_ev: List[Dict[str, object]] = []
            for en, m_val in high_mte2_ops[:5]:
                c_val = en.profile.max_compute_ratio if en.profile is not None else 0.0
                c_pipe = (
                    en.profile.dominant_compute_pipe if en.profile is not None else ""
                )
                profile_cls = (
                    "dual_saturated"
                    if (c_val >= 0.5 and (m_val - c_val) < 0.15)
                    else "memory_bound"
                )
                entry: Dict[str, object] = {
                    "op_name": en.node.name,
                    "op_type": en.node.op_type,
                    "duration_us": round(en.duration_us, 2),
                    "mte2_ratio": round(m_val, 3),
                    "pipe_profile": profile_cls,
                }
                if c_val > 0.0 and c_pipe:
                    entry["compute_pipe"] = c_pipe
                    entry["compute_ratio"] = round(c_val, 3)
                top_mte2_ev.append(entry)
            res_evidence["top_mte2_ops"] = top_mte2_ev
        if high_core_ops:
            top_core_ev: List[Dict[str, object]] = []
            for en in high_core_ops[:5]:
                top_core_ev.append(
                    {
                        "op_name": en.node.name,
                        "op_type": en.node.op_type,
                        "duration_us": round(en.duration_us, 2),
                        "cube_blocks": en.cube_block_num,
                        "vec_blocks": en.vec_block_num,
                    }
                )
            res_evidence["top_high_core_ops"] = top_core_ev
        findings.append(
            BottleneckFinding(
                finding_id=_next_id("RES"),
                graph_name=gname,
                category="CORE_OR_BANDWIDTH_CONTENTION",
                severity=sev,
                title="核资源高占用或访存密集（MTE2 / L2 驱逐）风险",
                impact_us=impact,
                impact_ratio=min(1.0, impact / total_us),
                summary="；".join(reasons)
                + "。同类算子并发极易互相争抢，导致多流无收益或劣化。",
                evidence=res_evidence,
                ge_remediations=ge_rems,
                model_or_op_remediations=[
                    "优先做算子融合（将中间张量留在片上 L1/UB 消费，减少中间张量读写与 L2 压力）；"
                    "融合后剩余高 MTE2 权重算子再评估权重 NZ/预取或量化。",
                ],
                related_skills=[],
            )
        )

    # ------------------------------------------------------------------
    # Rule 6: Host/Bubble bound (multi-stream cannot hide Host launch gaps)
    # ------------------------------------------------------------------
    if profiling is not None:
        jitter_ops = sorted(
            (
                en
                for en in metrics.enriched_nodes.values()
                if en.profile is not None
                and en.profile.sample_count >= 2
                and en.profile.cv >= 0.15
                and en.duration_us >= 10.0
            ),
            key=lambda e: e.duration_us * e.profile.cv,  # type: ignore[union-attr]
            reverse=True,
        )
        high_bubble = profiling.bubble_ratio >= 0.15 and profiling.bubble_us >= 20.0
        if high_bubble:
            impact = profiling.bubble_us
            sev = "high" if profiling.bubble_ratio >= 0.25 else "medium"
            bub_title = (
                "存在显著 Host 下发与任务调度空洞（Bubble 占比偏高）"
                if bundle.is_dynamic
                else "存在显著任务调度或同步等待空洞（Bubble 占比偏高）"
            )
            bub_summary = (
                (
                    f"稳态时间线 Bubble 占比 {profiling.bubble_ratio:.1%}（{profiling.bubble_us:.1f}us），"
                    "动态图 Host 推导/下发或流间等待空洞较明显，多流难以掩盖该类瓶颈。"
                )
                if bundle.is_dynamic
                else (
                    f"稳态时间线 Bubble 占比 {profiling.bubble_ratio:.1%}（{profiling.bubble_us:.1f}us），"
                    "Device 侧任务启动间隙、流间同步等待或未整图下沉空洞较明显，多流难以掩盖此类调度瓶颈。"
                )
            )
            bub_ge_rems = (
                [
                    "动态图 Bubble 偏高时优先评估静态分档整图下沉，或开启 Autofuse / SuperKernel 减少下发节点数。",
                ]
                if bundle.is_dynamic
                else [
                    "优先确认静态图已整图下沉（无 Graph Break），并开启 Autofuse / SuperKernel 合并小算子以降低任务启动与同步空洞。",
                ]
            )
            bub_model_rems = [
                "排查是否存在不必要的同步点（如 .item()/.cpu()/显式 synchronize）或过细碎算子序列。",
            ]
            findings.append(
                BottleneckFinding(
                    finding_id=_next_id("BUB"),
                    graph_name=gname,
                    category="OP_JITTER_OR_HOST_BUBBLE",
                    severity=sev,
                    title=bub_title,
                    impact_us=impact,
                    impact_ratio=min(1.0, profiling.bubble_ratio),
                    summary=bub_summary,
                    evidence={
                        "total_wall_us": round(profiling.total_wall_us, 2),
                        "bubble_us": round(profiling.bubble_us, 2),
                        "bubble_ratio": round(profiling.bubble_ratio, 4),
                        "top_jitter_ops": [
                            {
                                "op_name": e.node.name,
                                "median_us": round(e.duration_us, 2),
                                "cv": round(e.profile.cv, 4),  # type: ignore[union-attr]
                            }
                            for e in jitter_ops[:5]
                        ],
                    },
                    ge_remediations=bub_ge_rems,
                    model_or_op_remediations=bub_model_rems,
                    related_skills=[],
                )
            )

    # ------------------------------------------------------------------
    # Rule 7: HCCL collective communication blocking critical path
    # ------------------------------------------------------------------
    cp_set = set(metrics.critical_path_nodes)
    hccl_cp_ops = [
        en
        for en in metrics.enriched_nodes.values()
        if en.is_active
        and (
            en.effective_core_type == "HCCL"
            or any(en.node.op_type.startswith(p) for p in _HCCL_OP_PREFIXES)
        )
        and en.node.name in cp_set
    ]
    hccl_cp_dur = sum(e.duration_us for e in hccl_cp_ops)
    if hccl_cp_ops and (hccl_cp_dur / total_us) >= 0.08:
        ratio = hccl_cp_dur / total_us
        findings.append(
            BottleneckFinding(
                finding_id=_next_id("HCCL"),
                graph_name=gname,
                category="HCCL_CRITICAL_PATH_BLOCK",
                severity="high" if ratio >= 0.20 else "medium",
                title="HCCL 集合通信位于关键路径并阻塞计算",
                impact_us=hccl_cp_dur,
                impact_ratio=ratio,
                summary=(
                    f"关键路径上存在 {len(hccl_cp_ops)} 个 HCCL 通信算子，"
                    f"累计耗时 {hccl_cp_dur:.1f}us（占总耗时 {ratio:.1%}）。"
                ),
                evidence={
                    "hccl_ops": [
                        {
                            "op_name": e.node.name,
                            "op_type": e.node.op_type,
                            "duration_us": round(e.duration_us, 2),
                        }
                        for e in sorted(hccl_cp_ops, key=lambda x: -x.duration_us)[:6]
                    ]
                },
                ge_remediations=[
                    "确认图中是否存在可与通信并发的独立计算分支，利用多流实现通算掩盖。",
                    "评估开启 MC2（MatMul+AllReduce/AllGather/ReduceScatter）通算融合 Pass。",
                ],
                model_or_op_remediations=[
                    "评估 micro-batch 流水或通信算子前移/异步化。",
                ],
                related_skills=[],
            )
        )

    # ------------------------------------------------------------------
    # Rules 8 & 9: Dynamic-shape specific diagnostics
    # ------------------------------------------------------------------
    if bundle.is_dynamic:
        part_graph = (
            bundle.dynamic_partition_graph
            or bundle.compute_graph_before_lowering
            or graph
        )
        part_calls = [
            n
            for n in part_graph.nodes
            if n.op_type == "PartitionedCall" or n.has_subgraphs
        ]
        dyn_nodes = [
            n
            for n in graph.nodes
            if n.has_dynamic_shape and n.op_type not in {"Data", "Const", "NetOutput"}
        ]

        if len(part_calls) >= 2 or len(bundle.subgraphs) >= 2 or dyn_nodes:
            sample_dyn: List[str] = []
            for dyn_node in dyn_nodes[:8]:
                sample_dyn.append(f"{dyn_node.name}({dyn_node.op_type})")
            findings.append(
                BottleneckFinding(
                    finding_id=_next_id("DYN_PART"),
                    graph_name=gname,
                    category="DYNAMIC_PARTITION_FRAGMENTATION",
                    severity="high" if len(part_calls) >= 4 else "medium",
                    title="动态 Shape 图动静切分与子图切换开销",
                    impact_us=total_us * 0.15,
                    impact_ratio=0.15,
                    summary=(
                        f"图被判定为动态 Shape（依据：{', '.join(bundle.dynamic_reasons)}），"
                        f"包含 {len(part_calls)} 个子图调用节点、{len(dyn_nodes)} 个动态维度节点。"
                    ),
                    evidence={
                        "dynamic_reasons": bundle.dynamic_reasons,
                        "partitioned_call_count": len(part_calls),
                        "subgraph_count": len(bundle.subgraphs),
                        "dynamic_dim_node_count": len(dyn_nodes),
                        "sample_dynamic_nodes": sample_dyn,
                    },
                    ge_remediations=[
                        "若业务输入仅在有限几个 shape 档位波动，优先评估静态多档位编译（避免动态切分与 RT2 推导开销），同时可解锁静态自动多流优化。",
                        "检查导致动静图切碎的中间 Shape/Dynamic 算子，尽量收敛未知维度范围。",
                    ],
                    model_or_op_remediations=[
                        "在推理框架侧对输入做分桶 padding 走静态图捕获。",
                    ],
                    related_skills=[],
                )
            )

        exec_graph = bundle.execute_graph_after_split
        infer_cnt = tiling_cnt = alloc_cnt = launch_cnt = 0
        if exec_graph is not None:
            for n in exec_graph.nodes:
                t = n.op_type
                if "InferShape" in t:
                    infer_cnt += 1
                elif "Tiling" in t:
                    tiling_cnt += 1
                elif "AllocMem" in t or "FreeMem" in t:
                    alloc_cnt += 1
                elif "LaunchKernel" in t:
                    launch_cnt += 1
        findings.append(
            BottleneckFinding(
                finding_id=_next_id("DYN_RT2"),
                graph_name=gname,
                category="DYNAMIC_RT2_HOST_OVERHEAD",
                severity="medium" if (infer_cnt + tiling_cnt) >= 10 else "low",
                title="RT2.0 动态执行图 Host 推导/Tiling 开销与多流约束提示",
                impact_us=profiling.bubble_us if profiling else 0.0,
                impact_ratio=profiling.bubble_ratio if profiling else 0.0,
                summary=(
                    "动态 Shape 图暂不纳入本次主线静态多流自动推荐。"
                    + (
                        f" ExecuteGraphAfterSplit 包含 InferShape={infer_cnt}、Tiling={tiling_cnt}、"
                        f"Alloc/Free={alloc_cnt}、Launch={launch_cnt}。"
                        if exec_graph is not None
                        else " 未捕获到 ExecuteGraphAfterSplit，已基于计算图与 Profiling 完成瓶颈扫描。"
                    )
                ),
                evidence={
                    "has_execute_graph": exec_graph is not None,
                    "infer_shape_nodes": infer_cnt,
                    "tiling_nodes": tiling_cnt,
                    "mem_alloc_free_nodes": alloc_cnt,
                    "launch_nodes": launch_cnt,
                },
                ge_remediations=[
                    (
                        "当前主线自动多流推荐限定于静态 Shape；若后续需验证动态 Shape 多流，"
                        "必须先开启环境变量 ENABLE_DYNAMIC_SHAPE_MULTI_STREAM=1，"
                        "且注意 OM2 路径不支持自动多流。"
                    ),
                    "高频 Tiling/InferShape 占比高时，优先评估静态分档或融合算子减少 RT2 执行节点数。",
                ],
                model_or_op_remediations=[
                    "尽量将动态控制流/Shape 计算外提，避免每个算子重复触发 Host 侧 Tiling。",
                ],
                related_skills=[],
            )
        )

    # ------------------------------------------------------------------
    # Rule 10: Rewritable dependency choke-points (What-If CP counterfactual)
    # ------------------------------------------------------------------
    active_durs = {
        en.node.name: en.duration_us
        for en in metrics.enriched_nodes.values()
        if en.is_active and en.duration_us > 0
    }
    collapsed_edges = (
        _build_collapsed_active_edges(graph, set(active_durs))
        if 3 <= len(active_durs) <= 600
        else []
    )
    if collapsed_edges:
        base_cp = _compute_dag_cp(active_durs, collapsed_edges)
        in_edges: Dict[str, List[Tuple[str, str]]] = defaultdict(list)
        out_edges: Dict[str, List[Tuple[str, str]]] = defaultdict(list)
        for u, v in collapsed_edges:
            out_edges[u].append((u, v))
            in_edges[v].append((u, v))

        choke_opportunities: List[Dict[str, object]] = []
        # A) Early fan-in/fan-out aggregation barriers (Concat / Stack / AddN)
        for n_name, dur in active_durs.items():
            op_t = metrics.enriched_nodes[n_name].node.op_type
            if (
                op_t in _AGG_BARRIER_OP_TYPES
                and len(in_edges[n_name]) >= 2
                and len(out_edges[n_name]) >= 1
            ):
                best_drop: Optional[Tuple[str, float, float]] = None
                for u, v in in_edges[n_name]:
                    rem = [e for e in collapsed_edges if e != (u, v)]
                    cp_after = _compute_dag_cp(active_durs, rem)
                    saved = base_cp - cp_after
                    if best_drop is None or saved > best_drop[1]:
                        best_drop = (u, saved, cp_after)
                if (
                    best_drop
                    and best_drop[1] >= max(5.0, 0.08 * base_cp)
                    and best_drop[2] > 0
                ):
                    src_u, saved_us, cp_after = best_drop
                    choke_opportunities.append(
                        {
                            "kind": "EARLY_AGGREGATION_BARRIER",
                            "barrier_op": n_name,
                            "barrier_type": op_t,
                            "blocking_pred": src_u,
                            "blocking_pred_type": metrics.enriched_nodes[
                                src_u
                            ].node.op_type,
                            "fan_in": len(in_edges[n_name]),
                            "fan_out": len(out_edges[n_name]),
                            "cp_before_us": round(base_cp, 2),
                            "cp_after_us": round(cp_after, 2),
                            "cp_saved_us": round(saved_us, 2),
                            "cp_saved_ratio": round(saved_us / base_cp, 4),
                            "theo_speedup_before": round(total_us / base_cp, 3),
                            "theo_speedup_after": round(total_us / cp_after, 3),
                        }
                    )

        # B) Critical-path layout / format conversion barriers (TransData / Cast / Transpose)
        for n_name in cp_set:
            if n_name not in active_durs:
                continue
            op_t = metrics.enriched_nodes[n_name].node.op_type
            if op_t not in _REWRITABLE_LAYOUT_OP_TYPES:
                continue
            durs_zero = dict(active_durs)
            durs_zero[n_name] = 0.0
            cp_after = _compute_dag_cp(durs_zero, collapsed_edges)
            saved_us = base_cp - cp_after
            if saved_us >= max(5.0, 0.08 * base_cp) and cp_after > 0:
                choke_opportunities.append(
                    {
                        "kind": "CRITICAL_PATH_LAYOUT_BARRIER",
                        "barrier_op": n_name,
                        "barrier_type": op_t,
                        "cp_before_us": round(base_cp, 2),
                        "cp_after_us": round(cp_after, 2),
                        "cp_saved_us": round(saved_us, 2),
                        "cp_saved_ratio": round(saved_us / base_cp, 4),
                        "theo_speedup_before": round(total_us / base_cp, 3),
                        "theo_speedup_after": round(total_us / cp_after, 3),
                    }
                )

        if choke_opportunities:
            choke_opportunities.sort(key=lambda x: -float(x["cp_saved_us"]))
            top_ck = choke_opportunities[0]
            saved_us = float(top_ck["cp_saved_us"])
            saved_ratio = float(top_ck["cp_saved_ratio"])
            if top_ck["kind"] == "EARLY_AGGREGATION_BARRIER":
                detail_str = (
                    f"过早汇合屏障 {top_ck['barrier_type']}({top_ck['barrier_op']}) "
                    f"受慢前置 {top_ck['blocking_pred_type']}({top_ck['blocking_pred']}) 拖累，"
                    f"若延迟汇合/线性拆分，关键路径可缩短 {saved_us:.1f}us（-{saved_ratio:.1%}），"
                    f"理论并发上限由 {top_ck['theo_speedup_before']:.2f}x 提升至 {top_ck['theo_speedup_after']:.2f}x。"
                )
            else:
                detail_str = (
                    f"关键路径格式/搬运卡点 {top_ck['barrier_type']}({top_ck['barrier_op']}) "
                    f"直接拉长关键路径 {saved_us:.1f}us（-{saved_ratio:.1%}），"
                    f"若统一 dtype/layout 消除该转换，理论并发上限可由 {top_ck['theo_speedup_before']:.2f}x "
                    f"提升至 {top_ck['theo_speedup_after']:.2f}x。"
                )
            findings.append(
                BottleneckFinding(
                    finding_id=_next_id("CHOKE"),
                    graph_name=gname,
                    category="DEPENDENCY_CHOKE_POINT",
                    severity="high" if saved_ratio >= 0.18 else "medium",
                    title="发现可改写的高杠杆依赖/搬运卡点（解除后可显著放大并行上限）",
                    impact_us=saved_us,
                    impact_ratio=min(1.0, saved_us / total_us),
                    summary=detail_str,
                    evidence={"choke_points": choke_opportunities[:5]},
                    ge_remediations=[
                        "针对 TransData/Cast 等格式卡点：核查 precision_mode 与前后算子 format 传播，避免在关键路径反复转换。",
                        "针对过早 Concat/AddN 屏障：检查下游是否可延迟汇合或保持独立分支直至最终输出。",
                    ],
                    model_or_op_remediations=[
                        (
                            "若模型存在 Linear(Concat(dense, sparse)) 结构，可在脚本层等价改写为 "
                            "Linear_d(dense) + Linear_s(sparse) 以解除慢分支阻塞。"
                        ),
                        "统一模块输入/输出 dtype（如全程 BF16/FP16）与 ND 布局，消除冗余搬运节点。",
                    ],
                    related_skills=[],
                )
            )

    # ------------------------------------------------------------------
    # Rule 11: Ascend Core-Pinning (控核) Opportunity for Parallel Contention
    # ------------------------------------------------------------------
    if (
        collapsed_edges
        and metrics.min_path_cover_width >= 2
        and metrics.theoretical_speedup >= 1.20
        and total_us >= 35.0
        and metrics.high_mte2_duration_ratio < 0.50
    ):
        # Compute reachability among active ops to verify true parallelism
        succ_c: Dict[str, List[str]] = defaultdict(list)
        for u, v in collapsed_edges:
            succ_c[u].append(v)
        reach_map: Dict[str, Set[str]] = {}
        for u in active_durs:
            vis: Set[str] = set()
            q = deque(succ_c.get(u, ()))
            while q:
                cur = q.popleft()
                if cur in vis:
                    continue
                vis.add(cur)
                for nxt in succ_c.get(cur, ()):
                    if nxt not in vis:
                        q.append(nxt)
            reach_map[u] = vis

        def _are_parallel(a: str, b: str) -> bool:
            return (
                a != b
                and b not in reach_map.get(a, ())
                and a not in reach_map.get(b, ())
            )

        pin_candidates: List[Dict[str, object]] = []
        for engine, cap in (("AIC", soc.ai_core_cnt), ("AIV", soc.vector_core_cnt)):
            if cap <= 2:
                continue
            eng_ops = sorted(
                (
                    en
                    for en in metrics.enriched_nodes.values()
                    if en.is_active
                    and en.duration_us > 0
                    and (
                        (engine == "AIC" and en.cube_block_num > 0)
                        or (engine == "AIV" and en.vec_block_num > 0)
                    )
                ),
                key=lambda e: -e.duration_us,
            )[:40]
            best_sym_pair = None
            best_asym_pair = None
            for i in range(len(eng_ops)):
                a = eng_ops[i]
                ba = a.cube_block_num if engine == "AIC" else a.vec_block_num
                if ba < 0.70 * cap:
                    continue
                for j in range(i + 1, len(eng_ops)):
                    b = eng_ops[j]
                    if not _are_parallel(a.node.name, b.node.name):
                        continue
                    bb = b.cube_block_num if engine == "AIC" else b.vec_block_num
                    if ba + bb <= cap:
                        continue
                    overlap_pot = min(a.duration_us, b.duration_us)
                    # Asymmetric: heavy core-hogger (>=85% cap) vs much lighter branch
                    if ba >= 0.85 * cap and (
                        bb <= 0.35 * cap or b.duration_us <= 0.35 * a.duration_us
                    ):
                        if best_asym_pair is None or overlap_pot > best_asym_pair[0]:
                            best_asym_pair = (overlap_pot, a, b, ba, bb)
                    else:
                        if best_sym_pair is None or overlap_pot > best_sym_pair[0]:
                            best_sym_pair = (overlap_pot, a, b, ba, bb)

            if best_sym_pair is not None:
                ov_p, a, b, ba, bb = best_sym_pair
                k_streams = min(max(2, metrics.min_path_cover_width), 4)
                quota = max(2, cap // k_streams)
                pipe_vals = [
                    v
                    for en in (a, b)
                    if en.profile is not None
                    for v in (
                        (en.profile.aic_mac_ratio,)
                        if engine == "AIC"
                        else (en.profile.aiv_vec_ratio,)
                    )
                    if v is not None
                ]
                avg_pipe = sum(pipe_vals) / len(pipe_vals) if pipe_vals else None
                pin_candidates.append(
                    {
                        "mode": "SYMMETRIC_PARTITION",
                        "engine": engine,
                        "soc_cores": cap,
                        "suggested_streams": k_streams,
                        "suggested_cores_per_stream": quota,
                        "op_a": f"{a.node.name}({a.node.op_type}, {ba}/{cap}, {a.duration_us:.1f}us)",
                        "op_b": f"{b.node.name}({b.node.op_type}, {bb}/{cap}, {b.duration_us:.1f}us)",
                        "overlap_potential_us": round(ov_p, 2),
                        "avg_compute_pipe_ratio": round(avg_pipe, 3)
                        if avg_pipe is not None
                        else None,
                    }
                )
            elif best_asym_pair is not None:
                ov_p, a, b, ba, bb = best_asym_pair
                reserve = max(2, cap // 5)
                pin_candidates.append(
                    {
                        "mode": "ASYMMETRIC_RESERVE",
                        "engine": engine,
                        "soc_cores": cap,
                        "main_cores": cap - reserve,
                        "side_cores": reserve,
                        "op_a": f"{a.node.name}({a.node.op_type}, {ba}/{cap}, {a.duration_us:.1f}us)",
                        "op_b": f"{b.node.name}({b.node.op_type}, {bb}/{cap}, {b.duration_us:.1f}us)",
                        "overlap_potential_us": round(ov_p, 2),
                    }
                )

        if pin_candidates:
            pin_candidates.sort(key=lambda x: -float(x["overlap_potential_us"]))
            top_pin = pin_candidates[0]
            if top_pin["mode"] == "SYMMETRIC_PARTITION":
                eng = str(top_pin["engine"])
                k_s = int(top_pin["suggested_streams"])
                q_c = int(top_pin["suggested_cores_per_stream"])
                cap_c = int(top_pin["soc_cores"])
                pipe_note = ""
                if top_pin.get("avg_compute_pipe_ratio") is not None:
                    pr = float(top_pin["avg_compute_pipe_ratio"])
                    pipe_note = (
                        f"（单算子计算管线利用率仅 {pr:.0%}，减核控核通常能显著降低尾波与争用膨胀）"
                        if pr < 0.65
                        else f"（单算子计算管线利用率较高 {pr:.0%}，控核可能带来单算子变慢，建议配合板端实测或优先 cv 异构）"
                    )
                pin_summary = (
                    f"检测到同引擎 {eng} 可并行分支互相抢核（如 {top_pin['op_a']} 与 {top_pin['op_b']}），"
                    f"且未进入访存瓶颈（访存密集算子占 {metrics.high_mte2_duration_ratio:.1%}）。"
                    f"可评估对称控核：将 {cap_c} 个 {eng} 核按 {k_s} 路均分为每流 {q_c} 核{pipe_note}。"
                )
            else:
                eng = str(top_pin["engine"])
                pin_summary = (
                    f"检测到重算子 {top_pin['op_a']} 占满 {eng} 核，阻塞了可并行轻分支 {top_pin['op_b']}。"
                    f"可评估非对称预留控核：主流限核 {top_pin['main_cores']} 核、旁路预留 {top_pin['side_cores']} 核，"
                    "使轻分支完全隐藏在主分支耗时内。"
                )
            contend_dur = sum(
                en.duration_us
                for en in metrics.enriched_nodes.values()
                if en.is_active
                and (
                    (
                        soc.ai_core_cnt > 0
                        and en.cube_block_num >= 0.70 * soc.ai_core_cnt
                    )
                    or (
                        soc.vector_core_cnt > 0
                        and en.vec_block_num >= 0.70 * soc.vector_core_cnt
                    )
                )
            )
            if top_pin["mode"] == "SYMMETRIC_PARTITION":
                eng = str(top_pin["engine"])
                k_s = int(top_pin["suggested_streams"])
                q_c = int(top_pin["suggested_cores_per_stream"])
                cap_c = int(top_pin["soc_cores"])
                pin_attr = "_op_aicore_num" if eng == "AIC" else "_op_vectorcore_num"
                pin_ge_rems = [
                    (
                        f"按当前 {cap_c} 个 {eng} 核建议对 {k_s} 路并发分支设置每流限核 {q_c} 核："
                        f"通过 GE 算子属性 {pin_attr}={q_c} 或流级控核（aclrtSetStreamAttribute / core_limit）实施。"
                    ),
                    "配合多流并发并与 cv 异构并行对照实测，确认无单算子显著劣化。",
                ]
                pin_model_rems = [
                    (
                        f"PyTorch/TorchAir 侧可为各并行分支包裹 "
                        f"torchair.scope.limit_core_num(aic, aiv)（将 {eng} 限核为 {q_c}）并绑定不同流。"
                    ),
                ]
            else:
                eng = str(top_pin["engine"])
                m_c = int(top_pin["main_cores"])
                s_c = int(top_pin["side_cores"])
                pin_attr = "_op_aicore_num" if eng == "AIC" else "_op_vectorcore_num"
                pin_ge_rems = [
                    (
                        f"按非对称预留建议：主流重分支设置 {pin_attr}={m_c}，旁路轻分支预留 {s_c} 核"
                        "（通过 GE 算子属性或流级 aclrtSetStreamAttribute / core_limit 实施）。"
                    ),
                    "与 cv 异构并行对照实测，确保轻分支完全隐藏在主分支耗时内。",
                ]
                pin_model_rems = [
                    (
                        f"在模型/运行时脚本中将重分支与轻旁路分别绑定到不同限核 Stream"
                        f"（主流 {eng}={m_c}、旁路 {eng}={s_c}），避免轻算子排队。"
                    ),
                ]
            findings.append(
                BottleneckFinding(
                    finding_id=_next_id("PIN"),
                    graph_name=gname,
                    category="CORE_PINNING_OPPORTUNITY",
                    severity="medium",
                    title="同引擎并行分支核抢占（可通过流级/算子级控核解锁并发）",
                    impact_us=contend_dur,
                    impact_ratio=min(1.0, contend_dur / total_us),
                    summary=pin_summary,
                    evidence={
                        "high_mte2_duration_ratio": round(
                            metrics.high_mte2_duration_ratio, 4
                        ),
                        "core_pinning_plans": pin_candidates,
                    },
                    ge_remediations=pin_ge_rems,
                    model_or_op_remediations=pin_model_rems,
                    related_skills=[],
                )
            )

    sev_rank = {"high": 0, "medium": 1, "low": 2}
    findings.sort(
        key=lambda f: (sev_rank.get(f.severity, 3), -f.impact_us, f.finding_id)
    )
    return findings
