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

"""Unified parser for Ascend profiling CSVs (``op_summary*.csv`` & ``kernel_details.csv``).

Normalizes both ``msprof`` (``op_summary_*.csv``) and ``torch_npu.profiler``
(``kernel_details.csv``) into a common steady-state per-op profile table plus
raw execution records for timeline bubble and overlap_pct calculations.
"""

from __future__ import annotations

import csv
import math
import statistics
from collections import defaultdict
from dataclasses import dataclass, field
from pathlib import Path
from typing import Dict, Iterable, List, Mapping, Optional, Sequence, Tuple


@dataclass(frozen=True)
class RawKernelRecord:
    op_name: str
    op_type: str
    task_type: str
    stream_id: Optional[int]
    start_us: float
    duration_us: float
    wait_us: float
    block_num: int
    mix_block_num: int
    model_id: str = ""
    step_id: str = ""
    aic_mac_ratio: Optional[float] = None
    aic_mte2_ratio: Optional[float] = None
    aiv_vec_ratio: Optional[float] = None
    aiv_mte2_ratio: Optional[float] = None
    input_shapes: str = ""
    output_shapes: str = ""

    @property
    def end_us(self) -> float:
        return self.start_us + self.duration_us

    @property
    def cube_block_num(self) -> int:
        if self.task_type == "AI_CORE":
            return self.block_num
        if self.task_type == "MIX_AIC":
            return self.block_num
        if self.task_type == "MIX_AIV":
            return self.mix_block_num
        return 0

    @property
    def vec_block_num(self) -> int:
        if self.task_type == "AI_VECTOR_CORE":
            return self.block_num
        if self.task_type == "MIX_AIC":
            return self.mix_block_num
        if self.task_type == "MIX_AIV":
            return self.block_num
        return 0


@dataclass
class OpProfileSummary:
    op_name: str
    op_type: str
    task_type: str
    sample_count: int
    median_duration_us: float
    mean_duration_us: float
    p90_duration_us: float
    cv: float
    block_num: int
    mix_block_num: int
    cube_block_num: int
    vec_block_num: int
    stream_ids: List[int] = field(default_factory=list)
    aic_mac_ratio: Optional[float] = None
    aic_mte2_ratio: Optional[float] = None
    aiv_vec_ratio: Optional[float] = None
    aiv_mte2_ratio: Optional[float] = None
    model_ids: List[str] = field(default_factory=list)

    @property
    def max_mte2_ratio(self) -> float:
        vals = [v for v in (self.aic_mte2_ratio, self.aiv_mte2_ratio) if v is not None]
        return max(vals) if vals else 0.0

    @property
    def max_compute_ratio(self) -> float:
        vals = [v for v in (self.aic_mac_ratio, self.aiv_vec_ratio) if v is not None]
        return max(vals) if vals else 0.0

    @property
    def dominant_compute_pipe(self) -> str:
        mac = self.aic_mac_ratio or 0.0
        vec = self.aiv_vec_ratio or 0.0
        if mac <= 0.0 and vec <= 0.0:
            return ""
        return "MAC" if mac >= vec else "VEC"


@dataclass
class ProfilingDataset:
    source_path: str
    source_format: str  # "op_summary" | "kernel_details"
    records: List[RawKernelRecord]
    op_summaries: Dict[str, OpProfileSummary]
    short_name_index: Dict[str, OpProfileSummary]
    total_wall_us: float
    sum_kernel_duration_us: float
    bubble_us: float
    bubble_ratio: float
    distinct_stream_ids: List[int]
    model_ids: List[str]
    has_stream_id: bool = True
    op_summaries_by_model: Dict[str, Dict[str, OpProfileSummary]] = field(
        default_factory=dict
    )
    short_name_index_by_model: Dict[str, Dict[str, OpProfileSummary]] = field(
        default_factory=dict
    )

    def match(
        self, node_name: str, *, model_id: Optional[str] = None
    ) -> Optional[OpProfileSummary]:
        summaries = (
            self.op_summaries_by_model.get(model_id, self.op_summaries)
            if model_id is not None and model_id in self.op_summaries_by_model
            else self.op_summaries
        )
        short_idx = (
            self.short_name_index_by_model.get(model_id, self.short_name_index)
            if model_id is not None and model_id in self.short_name_index_by_model
            else self.short_name_index
        )
        hit = summaries.get(node_name)
        if hit is not None:
            return hit
        slash = node_name.rfind("/")
        if slash >= 0 and slash + 1 < len(node_name):
            short_start = slash + 1
            return short_idx.get(node_name[short_start:])
        return short_idx.get(node_name)

    def for_model(self, model_id: str) -> "ProfilingDataset":
        """Return a view scoped strictly to ``model_id``."""
        if model_id not in self.op_summaries_by_model:
            return self
        scoped_recs = [r for r in self.records if (r.model_id or "") == model_id]
        wall_us, sum_dur_us, bubble_us, bubble_ratio = _compute_steady_timeline_stats(
            scoped_recs
        )
        streams = sorted({r.stream_id for r in scoped_recs if r.stream_id is not None})
        return ProfilingDataset(
            source_path=self.source_path,
            source_format=self.source_format,
            records=scoped_recs,
            op_summaries=self.op_summaries_by_model[model_id],
            short_name_index=self.short_name_index_by_model.get(model_id, {}),
            total_wall_us=wall_us,
            sum_kernel_duration_us=sum_dur_us,
            bubble_us=bubble_us,
            bubble_ratio=bubble_ratio,
            distinct_stream_ids=streams,
            model_ids=[model_id] if model_id else [],
            has_stream_id=self.has_stream_id and bool(streams),
            op_summaries_by_model={model_id: self.op_summaries_by_model[model_id]},
            short_name_index_by_model={
                model_id: self.short_name_index_by_model.get(model_id, {})
            },
        )

    def select_for_node_names(
        self, node_names: Sequence[str], *, preferred_model_id: Optional[str] = None
    ) -> "ProfilingDataset":
        """Pick the model-scoped dataset that best matches a graph's node names."""
        if len(self.op_summaries_by_model) <= 1:
            return self
        if preferred_model_id and preferred_model_id in self.op_summaries_by_model:
            return self.for_model(preferred_model_id)
        name_set = set(node_names)
        best_mid: Optional[str] = None
        best_score = -1
        for mid in sorted(self.op_summaries_by_model.keys()):
            summaries = self.op_summaries_by_model[mid]
            short_idx = self.short_name_index_by_model.get(mid, {})
            exact_hits = sum(1 for n in name_set if n in summaries)
            short_hits = 0
            for n in name_set:
                if n in summaries:
                    continue
                slash = n.rfind("/")
                next_idx = slash + 1
                short = n[next_idx:] if (slash >= 0 and next_idx < len(n)) else n
                if short in short_idx:
                    short_hits += 1
            score = exact_hits * 1000 + short_hits
            if score > best_score:
                best_score = score
                best_mid = mid
        if best_mid is not None and best_score > 0:
            return self.for_model(best_mid)
        return self


def _normalize_task_type(raw: str) -> str:
    text = (raw or "").strip().upper()
    mapping = {
        "AI_CORE": "AI_CORE",
        "AIC": "AI_CORE",
        "AI_VECTOR_CORE": "AI_VECTOR_CORE",
        "AIV": "AI_VECTOR_CORE",
        "MIX_AIC": "MIX_AIC",
        "MIX_AIV": "MIX_AIV",
        "AI_CPU": "AI_CPU",
        "AICPU": "AI_CPU",
        "HCCL": "HCCL",
        "COMMUNICATION": "HCCL",
        "FFTS_PLUS": "FFTS_PLUS",
    }
    return mapping.get(text, text or "UNKNOWN")


def _parse_float_opt(raw: Optional[str]) -> Optional[float]:
    if raw is None:
        return None
    text = raw.strip()
    if not text or text in {"N/A", "NA", "None", "-"}:
        return None
    try:
        val = float(text)
    except ValueError:
        return None
    return val if math.isfinite(val) else None


def _parse_int_opt(raw: Optional[str], default: int = 0) -> int:
    val = _parse_float_opt(raw)
    if val is None or val < 0:
        return default
    return int(round(val))


def _first_present(row: Mapping[str, str], keys: Sequence[str]) -> Optional[str]:
    for key in keys:
        if key in row and row[key] is not None and row[key].strip() != "":
            return row[key]
    return None


def _detect_format(headers: Sequence[str]) -> str:
    header_set = set(headers)
    if "Op Name" in header_set and "Task Duration(us)" in header_set:
        return "op_summary"
    if "Name" in header_set and "Duration(us)" in header_set:
        return "kernel_details"
    raise ValueError(
        f"Unsupported profiling CSV headers: {list(headers)[:10]}. "
        "Expected msprof op_summary*.csv or torch_npu kernel_details.csv."
    )


def _merge_intervals(
    intervals: Sequence[Tuple[float, float]],
) -> List[Tuple[float, float]]:
    valid = sorted((s, e) for s, e in intervals if e > s)
    if not valid:
        return []
    merged: List[Tuple[float, float]] = [valid[0]]
    for start, end in valid[1:]:
        prev_s, prev_e = merged[-1]
        if start <= prev_e:
            merged[-1] = (prev_s, max(prev_e, end))
        else:
            merged.append((start, end))
    return merged


_NON_MODEL_ID = "4294967295"


def filter_model_records(
    records: Sequence[RawKernelRecord],
) -> List[RawKernelRecord]:
    """Exclude framework/init tasks (Model ID 4294967295) when real model records exist."""
    real_model = [r for r in records if r.model_id and r.model_id != _NON_MODEL_ID]
    return real_model if real_model else list(records)


def select_steady_step_records(
    records: Sequence[RawKernelRecord],
) -> List[RawKernelRecord]:
    """Isolate one representative steady-state step from multi-step kernel records.

    Handles both explicit ``Step Id`` (``kernel_details.csv``) and gap-delimited
    repeated graph executions in ``msprof`` ``op_summary*.csv`` (which omits ``Step Id``).
    """
    filtered = filter_model_records(records)
    timed = [r for r in filtered if r.start_us > 0 and r.duration_us > 0]
    if not timed:
        return []

    step_groups: Dict[str, List[RawKernelRecord]] = defaultdict(list)
    for rec in timed:
        step_groups[rec.step_id or "0"].append(rec)
    if len(step_groups) > 1:

        def _step_sort_key(step_key: str) -> Tuple[int, float, str]:
            cleaned = step_key.strip()
            try:
                return (0, float(int(cleaned)), cleaned)
            except ValueError:
                pass
            recs = step_groups[step_key]
            earliest = min(r.start_us for r in recs) if recs else 0.0
            return (1, earliest, cleaned)

        ordered_keys = sorted(step_groups.keys(), key=_step_sort_key)
        return step_groups[ordered_keys[-1]]

    # Segment by inter-step idle gaps when Step Id is unavailable
    ordered = sorted(timed, key=lambda r: (r.start_us, r.end_us))
    durs = [r.duration_us for r in ordered]
    med_dur = statistics.median(durs) if durs else 10.0
    gap_threshold = max(500.0, 5.0 * med_dur)

    steps: List[List[RawKernelRecord]] = []
    cur: List[RawKernelRecord] = [ordered[0]]
    cur_max_end = ordered[0].end_us
    for rec in ordered[1:]:
        if rec.start_us - cur_max_end > gap_threshold:
            steps.append(cur)
            cur = [rec]
            cur_max_end = rec.end_us
        else:
            cur.append(rec)
            if rec.end_us > cur_max_end:
                cur_max_end = rec.end_us
    steps.append(cur)

    if len(steps) <= 1:
        return ordered

    # Keep full-length steps (at least 70% of max op count per step), drop first warmup step
    max_len = max(len(s) for s in steps)
    full_steps = [s for s in steps if len(s) >= max(1, int(max_len * 0.7))]
    steady_steps = full_steps[1:] if len(full_steps) > 1 else full_steps

    # Pick the step with median wall duration among steady steps for stability
    def _step_wall(st: Sequence[RawKernelRecord]) -> float:
        return max(r.end_us for r in st) - min(r.start_us for r in st)

    steady_steps.sort(key=_step_wall)
    return steady_steps[len(steady_steps) // 2]


def _compute_steady_timeline_stats(
    records: Sequence[RawKernelRecord],
) -> Tuple[float, float, float, float]:
    """Compute wall time, busy sum, bubble, and bubble ratio on a steady single-step window."""
    window = select_steady_step_records(records)
    if not window:
        total_dur = sum(r.duration_us for r in records if r.duration_us > 0)
        return total_dur, total_dur, 0.0, 0.0

    intervals = [(r.start_us, r.end_us) for r in window]
    merged = _merge_intervals(intervals)
    if not merged:
        return 0.0, 0.0, 0.0, 0.0
    wall_us = merged[-1][1] - merged[0][0]
    busy_us = sum(e - s for s, e in merged)
    sum_dur = sum(r.duration_us for r in window)
    bubble_us = max(0.0, wall_us - busy_us)
    bubble_ratio = (bubble_us / wall_us) if wall_us > 0 else 0.0
    return wall_us, sum_dur, bubble_us, bubble_ratio


def parse_profiling_csv(
    csv_path: str | Path, *, drop_first: int = 1
) -> ProfilingDataset:
    """Parse ``op_summary*.csv`` or ``kernel_details.csv`` into steady-state profiles."""
    path = Path(csv_path)
    records: List[RawKernelRecord] = []

    with path.open("r", encoding="utf-8-sig", newline="") as handle:
        reader = csv.DictReader(handle)
        if not reader.fieldnames:
            raise ValueError(f"Profiling CSV has no header: {path}")
        source_format = _detect_format(reader.fieldnames)
        header_set = {col.strip() for col in reader.fieldnames}
        csv_has_stream_col = bool(header_set & {"Stream ID", "Stream Id"})
        observed_stream_id = False

        for row in reader:
            if source_format == "op_summary":
                op_name = (_first_present(row, ("Op Name",)) or "").strip()
                op_type = (_first_present(row, ("OP Type", "Op Type")) or "").strip()
                task_type = _normalize_task_type(
                    _first_present(row, ("Task Type",)) or ""
                )
                duration = _parse_float_opt(_first_present(row, ("Task Duration(us)",)))
                start = (
                    _parse_float_opt(
                        _first_present(row, ("Task Start Time(us)", "Task Start Time"))
                    )
                    or 0.0
                )
                wait = (
                    _parse_float_opt(_first_present(row, ("Task Wait Time(us)",)))
                    or 0.0
                )
                block_num = _parse_int_opt(
                    _first_present(row, ("Block Num", "Block Dim")), 0
                )
                mix_block_num = _parse_int_opt(
                    _first_present(row, ("Mix Block Num", "Mix Block Dim")), 0
                )
                raw_stream = _first_present(row, ("Stream ID", "Stream Id"))
                stream_id: Optional[int] = None
                if raw_stream is not None:
                    parsed_sid = _parse_int_opt(raw_stream, -1)
                    if parsed_sid >= 0:
                        stream_id = parsed_sid
                        observed_stream_id = True
                model_id = (_first_present(row, ("Model ID", "Model Id")) or "").strip()
                step_id = (
                    _first_present(row, ("Step ID", "Step Id", "Iteration ID")) or ""
                ).strip()
            else:
                op_name = (_first_present(row, ("Name",)) or "").strip()
                op_type = (_first_present(row, ("Type",)) or "").strip()
                task_type = _normalize_task_type(
                    _first_present(row, ("Accelerator Core", "Task Type")) or ""
                )
                duration = _parse_float_opt(_first_present(row, ("Duration(us)",)))
                start = (
                    _parse_float_opt(_first_present(row, ("Start Time(us)",))) or 0.0
                )
                wait = _parse_float_opt(_first_present(row, ("Wait Time(us)",))) or 0.0
                block_num = _parse_int_opt(
                    _first_present(row, ("Block Dim", "Block Num")), 0
                )
                mix_block_num = _parse_int_opt(
                    _first_present(row, ("Mix Block Dim", "Mix Block Num")), 0
                )
                raw_stream = _first_present(row, ("Stream ID", "Stream Id"))
                stream_id = None
                if raw_stream is not None:
                    parsed_sid = _parse_int_opt(raw_stream, -1)
                    if parsed_sid >= 0:
                        stream_id = parsed_sid
                        observed_stream_id = True
                model_id = (_first_present(row, ("Model ID", "Model Id")) or "").strip()
                step_id = (_first_present(row, ("Step Id", "Step")) or "").strip()

            if not op_name or duration is None or duration <= 0.0:
                continue

            aic_mac = _parse_float_opt(
                _first_present(row, ("aic_mac_ratio", "mac_ratio"))
            )
            aic_mte2 = _parse_float_opt(
                _first_present(row, ("aic_mte2_ratio", "mte2_ratio"))
            )
            aiv_vec = _parse_float_opt(
                _first_present(row, ("aiv_vec_ratio", "vec_ratio"))
            )
            aiv_mte2 = _parse_float_opt(_first_present(row, ("aiv_mte2_ratio",)))
            input_shapes = (_first_present(row, ("Input Shapes",)) or "").strip()
            output_shapes = (_first_present(row, ("Output Shapes",)) or "").strip()

            records.append(
                RawKernelRecord(
                    op_name=op_name,
                    op_type=op_type,
                    task_type=task_type,
                    stream_id=stream_id,
                    start_us=start,
                    duration_us=duration,
                    wait_us=wait,
                    block_num=block_num,
                    mix_block_num=mix_block_num,
                    model_id=model_id,
                    step_id=step_id,
                    aic_mac_ratio=aic_mac,
                    aic_mte2_ratio=aic_mte2,
                    aiv_vec_ratio=aiv_vec,
                    aiv_mte2_ratio=aiv_mte2,
                    input_shapes=input_shapes,
                    output_shapes=output_shapes,
                )
            )

    model_records = filter_model_records(records)

    def _build_summaries(
        recs: Sequence[RawKernelRecord],
    ) -> Tuple[Dict[str, OpProfileSummary], Dict[str, OpProfileSummary]]:
        by_op: Dict[str, List[RawKernelRecord]] = defaultdict(list)
        for rec in recs:
            by_op[rec.op_name].append(rec)

        summaries: Dict[str, OpProfileSummary] = {}
        short_candidates: Dict[str, List[OpProfileSummary]] = defaultdict(list)

        for op_name, items in by_op.items():
            steady = items[drop_first:] if len(items) > drop_first else items
            durs = sorted(item.duration_us for item in steady)
            med = statistics.median(durs)
            mean = statistics.mean(durs)
            p90 = durs[max(0, math.ceil(0.9 * len(durs)) - 1)]
            std = statistics.pstdev(durs) if len(durs) > 1 else 0.0
            cv = (std / mean) if mean > 0 else 0.0

            rep = steady[-1]
            blk = int(round(statistics.median(item.block_num for item in steady)))
            mix_blk = int(
                round(statistics.median(item.mix_block_num for item in steady))
            )
            cube_blk = int(
                round(statistics.median(item.cube_block_num for item in steady))
            )
            vec_blk = int(
                round(statistics.median(item.vec_block_num for item in steady))
            )

            def _med_opt(vals: Iterable[Optional[float]]) -> Optional[float]:
                clean = [v for v in vals if v is not None]
                return statistics.median(clean) if clean else None

            sids = sorted(
                {item.stream_id for item in steady if item.stream_id is not None}
            )
            mids = sorted({item.model_id for item in steady if item.model_id})
            summary = OpProfileSummary(
                op_name=op_name,
                op_type=rep.op_type,
                task_type=rep.task_type,
                sample_count=len(steady),
                median_duration_us=med,
                mean_duration_us=mean,
                p90_duration_us=p90,
                cv=cv,
                block_num=blk,
                mix_block_num=mix_blk,
                cube_block_num=cube_blk,
                vec_block_num=vec_blk,
                stream_ids=sids,
                aic_mac_ratio=_med_opt(item.aic_mac_ratio for item in steady),
                aic_mte2_ratio=_med_opt(item.aic_mte2_ratio for item in steady),
                aiv_vec_ratio=_med_opt(item.aiv_vec_ratio for item in steady),
                aiv_mte2_ratio=_med_opt(item.aiv_mte2_ratio for item in steady),
                model_ids=mids,
            )
            summaries[op_name] = summary
            slash = op_name.rfind("/")
            next_idx = slash + 1
            short = (
                op_name[next_idx:]
                if (slash >= 0 and next_idx < len(op_name))
                else op_name
            )
            short_candidates[short].append(summary)

        # Only allow short-name fallback when the shortened name is unambiguous.
        short_idx: Dict[str, OpProfileSummary] = {}
        for short, hits in short_candidates.items():
            if len(hits) == 1:
                short_idx[short] = hits[0]
        return summaries, short_idx

    by_model_recs: Dict[str, List[RawKernelRecord]] = defaultdict(list)
    for rec in model_records:
        by_model_recs[rec.model_id or ""].append(rec)

    op_summaries_by_model: Dict[str, Dict[str, OpProfileSummary]] = {}
    short_name_index_by_model: Dict[str, Dict[str, OpProfileSummary]] = {}
    for mid, mrecs in by_model_recs.items():
        m_sum, m_short = _build_summaries(mrecs)
        op_summaries_by_model[mid] = m_sum
        short_name_index_by_model[mid] = m_short

    if len(op_summaries_by_model) == 1:
        only_mid = next(iter(op_summaries_by_model))
        op_summaries = op_summaries_by_model[only_mid]
        short_name_index = short_name_index_by_model[only_mid]
    else:
        # Global fallback keeps per-model aggregation isolated; do not mix warmup
        # across models or overwrite colliding op names silently.
        op_summaries = {}
        short_candidates_global: Dict[str, List[OpProfileSummary]] = defaultdict(list)
        name_counts: Dict[str, int] = defaultdict(int)
        for m_sum in op_summaries_by_model.values():
            for nm in m_sum:
                name_counts[nm] += 1
        for mid in sorted(op_summaries_by_model.keys()):
            for nm, summ in op_summaries_by_model[mid].items():
                if name_counts[nm] == 1:
                    op_summaries[nm] = summ
                slash = nm.rfind("/")
                next_idx = slash + 1
                short = nm[next_idx:] if (slash >= 0 and next_idx < len(nm)) else nm
                short_candidates_global[short].append(summ)
        short_name_index = {}
        for short_key, hits in short_candidates_global.items():
            if len(hits) == 1:
                short_name_index[short_key] = hits[0]

    wall_us, sum_dur_us, bubble_us, bubble_ratio = _compute_steady_timeline_stats(
        model_records
    )
    distinct_streams = sorted(
        {r.stream_id for r in model_records if r.stream_id is not None}
    )
    model_ids = sorted({r.model_id for r in model_records if r.model_id})
    has_stream_id = csv_has_stream_col and observed_stream_id

    return ProfilingDataset(
        source_path=str(path),
        source_format=source_format,
        records=model_records,
        op_summaries=op_summaries,
        short_name_index=short_name_index,
        total_wall_us=wall_us,
        sum_kernel_duration_us=sum_dur_us,
        bubble_us=bubble_us,
        bubble_ratio=bubble_ratio,
        distinct_stream_ids=distinct_streams,
        model_ids=model_ids,
        has_stream_id=has_stream_id,
        op_summaries_by_model=op_summaries_by_model,
        short_name_index_by_model=short_name_index_by_model,
    )


def export_minidag_profiling_csv(
    dataset: ProfilingDataset, output_path: str | Path
) -> Path:
    """Export steady-state per-op profiles in exact ``multistream`` CSV schema.

    Required columns of ``graph-autofusion/multistream/algorithm/profiling.py``:
    ``Op Name,Task Type,Task Duration(us),Block Num,Mix Block Num``.
    """
    out = Path(output_path)
    out.parent.mkdir(parents=True, exist_ok=True)
    with out.open("w", encoding="utf-8", newline="") as handle:
        writer = csv.writer(handle)
        writer.writerow(
            ["Op Name", "Task Type", "Task Duration(us)", "Block Num", "Mix Block Num"]
        )
        for op_name in sorted(dataset.op_summaries.keys()):
            item = dataset.op_summaries[op_name]
            if item.median_duration_us <= 0.0:
                continue
            writer.writerow(
                [
                    item.op_name,
                    item.task_type,
                    f"{item.median_duration_us:.4f}",
                    item.block_num,
                    item.mix_block_num,
                ]
            )
    return out
