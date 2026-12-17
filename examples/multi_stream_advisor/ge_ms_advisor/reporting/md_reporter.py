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

"""Human-readable Markdown report renderer for GE Multi-Stream Advisor."""

from __future__ import annotations

from pathlib import Path
from typing import Any, Dict, List


def _format_ge_usage_snippet(
    ge_mode: str, use_profiling: bool, profiling_csv_path: str
) -> List[str]:
    lines: List[str] = []
    if ge_mode == "default":
        lines.append("- **结论**：保持 `default`（不开启自动多流）。")
        return lines
    lines.append(f"- **在线 GE Option**：`ge.autoMultistreamParallelMode={ge_mode}`")
    lines.append(f"- **离线 ATC 参数**：`--multi_stream_parallel_mode={ge_mode}`")
    if use_profiling:
        lines.append(
            f"- **加权负载均衡 Profiling 环境变量**：`export MINIDAG_PROFILING_PATH={profiling_csv_path}`"
        )
    return lines


def _format_finding_evidence(evidence: Dict[str, Any]) -> List[str]:
    """Render concise, actionable op-level evidence bullets for Section 4."""
    if not isinstance(evidence, dict) or not evidence:
        return []
    out: List[str] = []

    by_op_type = evidence.get("by_op_type_us")
    if isinstance(by_op_type, dict) and by_op_type:
        parts = []
        for idx, (op_type, dur_us) in enumerate(by_op_type.items()):
            if idx >= 6:
                break
            parts.append(f"`{op_type}` {float(dur_us):.1f}us")
        if parts:
            out.append(f"- **按算子类型耗时拆解**：{'、'.join(parts)}")

    top_tiny_types = evidence.get("top_tiny_op_types")
    if isinstance(top_tiny_types, list) and top_tiny_types:
        parts = []
        for item in top_tiny_types[:5]:
            if isinstance(item, dict):
                parts.append(
                    f"`{item.get('op_type', '')}` {item.get('count', 0)}个/{float(item.get('total_us', 0.0)):.1f}us"
                )
        if parts:
            out.append(f"- **主要 <10us 小算子类型分布**：{'、'.join(parts)}")

    top_ops = evidence.get("top_ops")
    if isinstance(top_ops, list) and top_ops:
        out.append("- **Top 热点算子定位**：")
        for item in top_ops[:5]:
            if not isinstance(item, dict):
                continue
            name = str(item.get("op_name", ""))
            op_type = str(item.get("op_type", ""))
            dur_us = float(item.get("duration_us", 0.0))
            share = item.get("share")
            share_str = (
                f"（占全图 {float(share) * 100:.1f}%）" if share is not None else ""
            )
            preds = item.get("preds") or []
            succs = item.get("succs") or []
            ctx_parts = []
            if preds:
                ctx_parts.append(f"前置 `{preds[0]}`")
            if succs:
                ctx_parts.append(f"后继 `{succs[0]}`")
            ctx_str = f" | {' -> '.join(ctx_parts)}" if ctx_parts else ""
            out.append(
                f"  - `{name}` (`{op_type}`, `{dur_us:.1f}us`{share_str}){ctx_str}"
            )

    top_mte2_ops = evidence.get("top_mte2_ops")
    if isinstance(top_mte2_ops, list) and top_mte2_ops:
        out.append("- **Top 高 MTE2 算子（MTE2>=0.5，含计算流水对照）**：")
        for item in top_mte2_ops[:5]:
            if isinstance(item, dict):
                c_pipe = str(item.get("compute_pipe") or "")
                c_val = item.get("compute_ratio")
                p_cls = str(item.get("pipe_profile") or "")
                cls_label = (
                    "计算访存双满载"
                    if p_cls == "dual_saturated"
                    else ("访存受限" if p_cls == "memory_bound" else "")
                )
                extra = ""
                if c_pipe and c_val is not None:
                    extra += f", {c_pipe}=`{float(c_val):.2f}`"
                if cls_label:
                    extra += f", `{cls_label}`"
                out.append(
                    f"  - `{item.get('op_name', '')}` (`{item.get('op_type', '')}`, "
                    f"`{float(item.get('duration_us', 0.0)):.1f}us`, "
                    f"MTE2=`{float(item.get('mte2_ratio', 0.0)):.2f}`{extra})"
                )

    top_high_core_ops = evidence.get("top_high_core_ops")
    if isinstance(top_high_core_ops, list) and top_high_core_ops and not top_mte2_ops:
        out.append("- **Top 高占核算子**：")
        for item in top_high_core_ops[:5]:
            if isinstance(item, dict):
                out.append(
                    f"  - `{item.get('op_name', '')}` (`{item.get('op_type', '')}`, "
                    f"`{float(item.get('duration_us', 0.0)):.1f}us`, "
                    f"AIC/AIV=`{item.get('cube_blocks', 0)}/{item.get('vec_blocks', 0)}`)"
                )

    top_chains = evidence.get("top_chains")
    if isinstance(top_chains, list) and top_chains:
        out.append("- **典型连续小算子链**：")
        for chain in top_chains[:3]:
            if isinstance(chain, dict):
                chain_ops = chain.get("ops") or []
                ops_preview = " -> ".join(str(x) for x in chain_ops[:6])
                if len(chain_ops) > 6:
                    ops_preview += " -> ..."
                out.append(
                    f"  - 长度 `{chain.get('length', 0)}`（累计 `{float(chain.get('total_us', 0.0)):.1f}us`）：`{ops_preview}`"
                )

    choke_points = evidence.get("choke_points")
    if isinstance(choke_points, list) and choke_points:
        out.append("- **高杠杆改写卡点明细**：")
        for ck in choke_points[:3]:
            if isinstance(ck, dict):
                out.append(
                    f"  - `{ck.get('barrier_op', '')}` (`{ck.get('barrier_type', '')}`)："
                    f"关键路径可缩短 `{float(ck.get('cp_saved_us', 0.0)):.1f}us`，"
                    f"理论上限 `{float(ck.get('theo_speedup_before', 1.0)):.2f}x -> "
                    f"{float(ck.get('theo_speedup_after', 1.0)):.2f}x`"
                )

    pin_plans = evidence.get("core_pinning_plans")
    if isinstance(pin_plans, list) and pin_plans:
        out.append("- **建议控核配额明细**：")
        for plan in pin_plans[:2]:
            if not isinstance(plan, dict):
                continue
            eng = str(plan.get("engine", ""))
            if plan.get("mode") == "SYMMETRIC_PARTITION":
                out.append(
                    f"  - 对称限核 `{eng}`：`{plan.get('suggested_streams', 2)}` 路并发 × "
                    f"每流 `{plan.get('suggested_cores_per_stream', 0)}/{plan.get('soc_cores', 0)}` 核"
                    f"（冲突算子 `{plan.get('op_a', '')}` vs `{plan.get('op_b', '')}`）"
                )
            else:
                out.append(
                    f"  - 非对称预留 `{eng}`：主流 `{plan.get('main_cores', 0)}` 核 / "
                    f"旁路 `{plan.get('side_cores', 0)}` 核"
                    f"（冲突算子 `{plan.get('op_a', '')}` vs `{plan.get('op_b', '')}`）"
                )

    hccl_ops = evidence.get("hccl_ops")
    if isinstance(hccl_ops, list) and hccl_ops:
        out.append("- **关键路径 HCCL 算子**：")
        for item in hccl_ops[:5]:
            if isinstance(item, dict):
                out.append(
                    f"  - `{item.get('op_name', '')}` (`{item.get('op_type', '')}`, "
                    f"`{float(item.get('duration_us', 0.0)):.1f}us`)"
                )

    ctrl_edges = evidence.get("sample_control_edges")
    if isinstance(ctrl_edges, list) and ctrl_edges:
        out.append("- **典型阻塞控制边**：")
        for edge in ctrl_edges[:5]:
            if isinstance(edge, dict):
                out.append(f"  - `{edge.get('src', '')}` -> `{edge.get('dst', '')}`")

    jitter_ops = evidence.get("top_jitter_ops")
    if isinstance(jitter_ops, list) and jitter_ops:
        out.append("- **高抖动算子**：")
        for item in jitter_ops[:5]:
            if isinstance(item, dict):
                out.append(
                    f"  - `{item.get('op_name', '')}`（中位 `{float(item.get('median_us', 0.0)):.1f}us`，"
                    f"CV=`{float(item.get('cv', 0.0)):.2f}`）"
                )

    dyn_nodes = evidence.get("sample_dynamic_nodes")
    if isinstance(dyn_nodes, list) and dyn_nodes:
        out.append(
            f"- **动态维度节点示例**：`{', '.join(str(x) for x in dyn_nodes[:6])}`"
        )

    return out


def render_markdown_report(payload: Dict[str, Any]) -> str:
    """Render full structured report payload into a clear Chinese Markdown report."""
    lines: List[str] = []
    meta = payload.get("env_meta", {})
    soc = meta.get("soc", {})
    global_rec = payload.get("global_recommendation", {})
    graphs = payload.get("graphs", [])
    verify = payload.get("verification")
    clean_prof = str(payload.get("clean_profiling_csv") or "<op_profile_clean.csv>")

    lines.append("# GE 多流分析与性能诊断报告")
    lines.append("")
    lines.append("## 1. 环境与全局结论")
    lines.append("")
    static_cnt = sum(1 for g in graphs if not g["is_dynamic"])
    dyn_cnt = sum(1 for g in graphs if g["is_dynamic"])
    lines.append(
        f"- **目标芯片**：`{soc.get('soc_version', 'unknown')}` "
        f"（AIC={soc.get('ai_core_cnt', '?')} 核，"
        f"AIV={soc.get('vector_core_cnt', '?')} 核，"
        f"来源：`{soc.get('source', 'unknown')}`）"
    )
    lines.append(
        f"- **分析图总数**：{len(graphs)} 张（静态 {static_cnt} 张，动态 {dyn_cnt} 张）"
    )
    if payload.get("profiling_source"):
        lines.append(f"- **Profiling 来源**：`{payload['profiling_source']}`")
    lines.append("")

    # Global recommendation box
    if verify and verify.get("executed") and verify.get("verified", True):
        win_label = verify.get("winner_label", "default")
        win_mode = verify.get("winner_ge_mode", "default")
        win_prof = bool(verify.get("winner_requires_profiling_env", False))
        win_sp = verify.get("winner_speedup", 1.0)
        scope = verify.get("measurement_scope", "single_graph")
        scope_note = (
            f"（多图端到端汇总：{len(verify.get('measured_objects', []))} 个执行对象）"
            if scope == "multi_graph_e2e"
            else ""
        )
        lines.append(
            f"### 最终推荐配置（经上板实测验证）：`{win_label}`（实测加速比 **{win_sp:.2f}x**）{scope_note}"
        )
        if verify.get("rolled_back_to_default"):
            lines.append(
                "- **提示**：候选配置上板未达到加速门禁，已自动回退 `default`。"
            )
        lines.extend(_format_ge_usage_snippet(win_mode, win_prof, clean_prof))
    elif verify and verify.get("executed") and not verify.get("verified", True):
        lines.append("### 上板验证未产出有效实测数据（验证失败）")
        if verify.get("failure_reason"):
            lines.append(f"- **失败原因**：{verify['failure_reason']}")
        lines.append("- **建议**：先检查临时调测 Pass 与 STEP 日志，再重新执行验证。")
    else:
        g_cfg = global_rec.get("recommended_config", "default")
        g_mode = global_rec.get("recommended_ge_mode", "default")
        g_prof = bool(global_rec.get("requires_profiling_env", False))
        g_sp = global_rec.get("weighted_predicted_speedup", 1.0)
        g_conf = global_rec.get("confidence", "high")
        lines.append(
            f"### 全局推荐配置（离线仿真）：`{g_cfg}`（加权预测加速 **{g_sp:.2f}x**，置信度：`{g_conf}`）"
        )
        lines.extend(_format_ge_usage_snippet(g_mode, g_prof, clean_prof))
        for reason in global_rec.get("rationale", []):
            lines.append(f"- **依据**：{reason}")
    lines.append("")

    # Multi-graph overview table
    lines.append("## 2. 多图总览")
    lines.append("")
    lines.append(
        "| 图名 | 类型 | 活跃算子 | Prof 匹配率 | 串行耗时(us) | 关键路径(us) | 理论上限 | 宽度 | 推荐配置 | 预测加速 |"
    )
    lines.append("| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | --- | ---: |")
    for g in graphs:
        m = g["metrics"]
        rec = g["recommendation"]
        kind = "动态" if g["is_dynamic"] else "静态"
        rec_str = (
            "（动态跳过）" if g["is_dynamic"] else f"`{rec['recommended_config']}`"
        )
        sp_str = "-" if g["is_dynamic"] else f"{rec['predicted_speedup']:.2f}x"
        lines.append(
            f"| `{g['graph_name']}` | {kind} | {m['active_compute_nodes']} | "
            f"{m['profile_match_ratio'] * 100:.0f}% | {m['serial_duration_us']:.1f} | "
            f"{m['critical_path_us']:.1f} | {m['theoretical_speedup']:.2f}x | "
            f"{m['min_path_cover_width']} | {rec_str} | {sp_str} |"
        )
    lines.append("")

    # Per-graph detail sections
    lines.append("## 3. 分图多流仿真与无收益归因")
    lines.append("")
    for g in graphs:
        gname = g["graph_name"]
        rec = g["recommendation"]
        no_ben = g.get("no_benefit_reasons", [])
        lines.append(
            f"### 图 `{gname}`（{'动态 Shape' if g['is_dynamic'] else '静态 Shape'}）"
        )
        lines.append("")
        if g["is_dynamic"]:
            lines.append(
                f"- **动态判定依据**：`{', '.join(g.get('dynamic_reasons', []))}`"
            )
            lines.append(
                "- 当前主线静态多流推荐已跳过本图，请查看第 4 节支线性能关键点诊断。"
            )
        else:
            lines.append(
                f"- **推荐配置**：`{rec['recommended_config']}`"
                f"（预测加速 **{rec['predicted_speedup']:.2f}x**，"
                f"置信度：`{rec['confidence']}`）"
            )
            for r in rec.get("rationale", []):
                lines.append(f"- {r}")
            sims = rec.get("all_simulations", [])
            if sims:
                lines.append("")
                lines.append(
                    "| 配置 | 来源 | 流数 | 预测耗时(us) | 预测加速 | 跨流Event | 仿真重叠% | 峰值AIC/AIV核 | L2驱逐风险 | 争抢风险 | 置信度 |"
                )
                lines.append(
                    "| --- | --- | ---: | ---: | ---: | ---: | ---: | --- | --- | --- | --- |"
                )
                for s in sims[:10]:
                    cfg = s["config"]
                    l2_r = s.get("l2_thrashing_risk", "low")
                    ws_mb = float(s.get("peak_concurrent_ws_mb", 0.0) or 0.0)
                    l2_cell = f"{l2_r} ({ws_mb:.0f}MB)" if ws_mb >= 1.0 else l2_r
                    lines.append(
                        f"| `{cfg['label']}` | {cfg['source']} | {s['required_streams']} | "
                        f"{s['predicted_makespan_us']:.1f} | {s['predicted_speedup']:.2f}x | "
                        f"{s['cross_stream_events']} | {s['sim_overlap_pct']:.1f}% | "
                        f"{s['peak_aic_blocks']}/{s['peak_aiv_blocks']} | "
                        f"{l2_cell} | {s['contention_risk']} | {s['confidence']} |"
                    )
        if no_ben:
            lines.append("")
            lines.append("**多流无收益 / 低收益归因：**")
            for item in no_ben:
                lines.append(
                    f"- **[`{item['code']}` | {item['severity']}] {item['title']}**：{item['explanation']}"
                )
                for step in item.get("recommended_next_steps", []):
                    lines.append(f"  - 建议：{step}")
        lines.append("")

    # Sideline bottleneck diagnosis
    lines.append("## 4. 支线任务：GE 图性能关键点与解决建议")
    lines.append("")
    all_findings = []
    for g in graphs:
        all_findings.extend(g.get("bottlenecks", []))
    if not all_findings:
        lines.append("当前未命中显著性能瓶颈规则。")
    else:
        for f in all_findings:
            lines.append(
                f"### [{f['severity'].upper()}] `{f['graph_name']}` · {f['title']} (`{f['category']}`)"
            )
            lines.append("")
            lines.append(
                f"- **影响估计**：约 `{f['impact_us']:.1f} us`（占比 `{f['impact_ratio'] * 100:.1f}%`）"
            )
            lines.append(f"- **现象与证据**：{f['summary']}")
            ev_lines = _format_finding_evidence(f.get("evidence") or {})
            lines.extend(ev_lines)
            if f.get("ge_remediations"):
                lines.append("- **GE 配置 / 编译侧建议**：")
                for rem in f["ge_remediations"]:
                    lines.append(f"  - {rem}")
            if f.get("model_or_op_remediations"):
                lines.append("- **模型 / 算子侧建议**：")
                for rem in f["model_or_op_remediations"]:
                    lines.append(f"  - {rem}")
            if f.get("related_skills"):
                lines.append(
                    f"- **关联专项 Skill**：`{', '.join(f['related_skills'])}`"
                )
            lines.append("")

    # Optional on-board verification section
    if verify is not None:
        lines.append("## 5. 上板验证实测结果（`--verify`）")
        lines.append("")
        if not verify.get("executed"):
            lines.append(f"- **未执行上板验证**：{verify.get('skipped_reason', '')}")
        else:
            if verify.get("verified", True):
                lines.append(
                    f"- **实测胜出配置**：`{verify['winner_label']}`（实测加速比 **{verify['winner_speedup']:.2f}x**）"
                )
            if verify.get("verified", True) and verify.get("early_stopped"):
                lines.append(
                    f"- **达标即停（Early-Stop）**：{verify.get('early_stop_reason', '')}"
                )
            audit = verify.get("early_stop_audit") or {}
            if verify.get("verified", True) and audit.get("suggestion"):
                lines.append(
                    f"- **早停阈值评估（`{audit.get('status', '')}`）**：{audit['suggestion']}"
                )
            lines.append("")
            lines.append(
                "| 配置 | 来源 | 有效轮次 | 步数 | 中位耗时(us) | P90(us) | CV | 实测加速 | 仿真加速 | 增益兑现率 | 结论 |"
            )
            lines.append(
                "| --- | --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | --- |"
            )
            for e in verify.get("entries", []):
                med = f"{e['median_us']:.1f}" if e.get("median_us") is not None else "-"
                p90 = f"{e['p90_us']:.1f}" if e.get("p90_us") is not None else "-"
                cv = f"{e['cv']:.4f}" if e.get("cv") is not None else "-"
                asp = (
                    f"{e['actual_speedup']:.2f}x"
                    if e.get("actual_speedup") is not None
                    else "-"
                )
                psp = (
                    f"{e['predicted_speedup']:.2f}x"
                    if e.get("predicted_speedup") is not None
                    else "-"
                )
                rr = (
                    f"{e['realized_gain_ratio'] * 100:.0f}%"
                    if e.get("realized_gain_ratio") is not None
                    else "-"
                )
                lines.append(
                    f"| `{e['label']}` | {e['origin']} | {e['valid_runs']}/{e['total_runs']} | "
                    f"{e['steps']} | {med} | {p90} | {cv} | {asp} | {psp} | {rr} | {e['verdict']} |"
                )

            mismatches = verify.get("mismatch_diagnoses", [])
            if mismatches:
                lines.append("")
                lines.append("### 仿真 vs 上板偏差实锤分析（`--diagnose-mismatch`）")
                for mm in mismatches:
                    if mm.get("summary"):
                        lines.append(
                            f"- **结论（配置 `{mm['config_label']}`）**：{mm['summary']}"
                        )
                        lines.append(
                            f"  - 实测指标：实测加速 `{mm['actual_speedup']:.3f}x`，"
                            f"活跃流数 `{mm['baseline_stream_count']} -> {mm['candidate_stream_count']}`，"
                            f"重叠率 `{mm['real_overlap_pct']:.1f}%`（`{mm['parallel_status']}`），"
                            f"单算子膨胀 `{mm['op_duration_inflation_ratio']:.2f}x`，"
                            f"跨流同步节点 `{mm.get('extra_event_node_delta', 0):+d}`，"
                            f"搬运耗时变化 `{mm['extra_movement_us_delta']:+.1f}us`，"
                            f"Bubble 变化 `{mm['bubble_us_delta']:+.1f}us`。"
                        )
                    else:
                        lines.append(
                            f"- **配置 `{mm['config_label']}`**：实测加速 `{mm['actual_speedup']:.2f}x`，"
                            f"活跃流数 `{mm['baseline_stream_count']} -> {mm['candidate_stream_count']}`，"
                            f"真实重叠率 `overlap_pct={mm['real_overlap_pct']:.1f}%`（`{mm['parallel_status']}`），"
                            f"单算子耗时膨胀率 `{mm['op_duration_inflation_ratio']:.2f}x`，"
                            f"搬运耗时变化 `{mm['extra_movement_us_delta']:+.1f}us`，"
                            f"Bubble 变化 `{mm['bubble_us_delta']:+.1f}us`。"
                        )
                    for rc in mm.get("root_causes", []):
                        lines.append(
                            f"  - **[`{rc['code']}`] {rc['title']}**：{rc['explanation']}"
                        )
        lines.append("")

    return "\n".join(lines).rstrip() + "\n"


def write_markdown_report(payload: Dict[str, Any], output_path: str | Path) -> Path:
    path = Path(output_path)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(render_markdown_report(payload), encoding="utf-8")
    return path
