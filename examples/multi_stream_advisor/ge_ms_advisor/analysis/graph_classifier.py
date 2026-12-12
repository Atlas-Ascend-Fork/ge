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

"""Multi-graph discovery, stage selection, and static/dynamic shape classification."""

from __future__ import annotations

from collections import defaultdict
from dataclasses import dataclass, field
from pathlib import Path
from typing import Dict, List, Optional, Sequence, Tuple

from ..parsers.ge_proto_parser import GeGraph, parse_ge_proto_file

# Priority order for picking the primary graph dump stage for static analysis.
_STATIC_STAGE_PRIORITY = (
    "Build",
    "PreRunAfterBuild",
    "AfterAssignResource",
    "AfterAssignLogicalStreams",
    "RunCustomPass_AfterAssignLogicStream",
    "PreRunAfterOptimizeGraphBeforeBuild",
    "PreRunAfterOptimizeSubgraph",
    "PreRunAfterOptimizeOriginalGraph",
)

_DYNAMIC_INDICATOR_STAGES = (
    "ExecuteGraphAfterSplit",
    "ComputeGraphBeforeLowering",
    "ExeGraphBeforeOptimize",
)

_DYNAMIC_OP_TYPES = frozenset(
    {
        "PartitionedCall",
        "DynamicStitch",
        "DynamicBroadcastGradientArgs",
        "InferShape",
        "Tiling",
        "LaunchKernelWithHandle",
        "LaunchKernelWithFlag",
        "AllocMemHbm",
        "FreeMemory",
    }
)


@dataclass
class DiscoveredGraphBundle:
    """All relevant dump stages belonging to one logical GE graph."""

    graph_name: str
    is_dynamic: bool
    dynamic_reasons: List[str] = field(default_factory=list)
    primary_graph: GeGraph = field(default_factory=lambda: GeGraph(name=""))
    subgraphs: List[GeGraph] = field(default_factory=list)
    stage_graphs: Dict[str, GeGraph] = field(default_factory=dict)
    compute_graph_before_lowering: Optional[GeGraph] = None
    execute_graph_after_split: Optional[GeGraph] = None
    dynamic_partition_graph: Optional[GeGraph] = None


def _stage_match_rank(stage_name: str) -> int:
    for idx, prefix in enumerate(_STATIC_STAGE_PRIORITY):
        if stage_name == prefix or stage_name.startswith(prefix):
            return idx
    return len(_STATIC_STAGE_PRIORITY)


def _is_dynamic_stage(stage_name: str) -> bool:
    return any(
        stage_name == marker or stage_name.startswith(marker)
        for marker in _DYNAMIC_INDICATOR_STAGES
    )


def _detect_dynamic_shape(
    stage_graphs: Dict[str, GeGraph], primary: GeGraph
) -> Tuple[bool, List[str]]:
    reasons: List[str] = []

    for stage in stage_graphs:
        if _is_dynamic_stage(stage):
            reasons.append(f"dynamic_stage:{stage}")

    # Align with GE root-graph dynamic flags (graph_compile_summary_impl.cc):
    # is_static = !(GetGraphUnknownFlag() || _dynamic_shape_partitioned)
    dyn_attr_keys = (
        "_graph_unknown_flag",
        "_dynamic_shape_partitioned",
        "_is_unknown_shape",
        "_unknown_shape",
        "_is_dynamic_shape",
    )
    all_graphs = [primary] + [g for g in stage_graphs.values() if g is not primary]
    found_flags: List[str] = []
    for g in all_graphs:
        for key in dyn_attr_keys:
            if g.attrs.get(key) is True and key not in found_flags:
                found_flags.append(key)
    for flag in found_flags:
        reasons.append(f"graph_attr:{flag}")

    dyn_shape_nodes = [
        node.name
        for node in primary.nodes
        if node.op_type not in {"Const", "Constant"} and node.has_dynamic_shape
    ]
    if dyn_shape_nodes:
        reasons.append(f"dynamic_tensor_dims:{len(dyn_shape_nodes)}_nodes")

    rt2_exec_nodes = [
        node.name
        for node in primary.nodes
        if node.op_type
        in {"InferShape", "Tiling", "LaunchKernelWithHandle", "LaunchKernelWithFlag"}
    ]
    if rt2_exec_nodes:
        reasons.append(f"rt2_execute_nodes:{len(rt2_exec_nodes)}")

    return bool(reasons), reasons


def _normalize_graph_group_name(graph: GeGraph) -> str:
    """Normalize graph names that differ only by RT2 lowering suffixes."""
    name = graph.name or Path(graph.source_path).stem
    for suffix in ("_ExecuteGraph", "_Init", "_Main", "_DeInit"):
        if name.endswith(suffix) and len(name) > len(suffix):
            return name[: -len(suffix)]
    return name


def discover_graphs_from_paths(
    proto_paths: Sequence[str | Path],
) -> List[DiscoveredGraphBundle]:
    """Parse one or more ``ge_proto_*.txt`` files and group them into logical graphs."""
    grouped_roots: Dict[str, List[GeGraph]] = defaultdict(list)
    grouped_subs: Dict[str, Dict[str, GeGraph]] = defaultdict(dict)

    for raw_path in sorted(proto_paths, key=lambda p: str(p)):
        path = Path(raw_path)
        if not path.is_file():
            continue
        parsed = parse_ge_proto_file(path)
        if not parsed:
            continue
        root = parsed[0]
        group_name = _normalize_graph_group_name(root)
        grouped_roots[group_name].append(root)
        for sub in parsed[1:]:
            grouped_subs[group_name][sub.name] = sub

    bundles: List[DiscoveredGraphBundle] = []
    for group_name, roots in sorted(grouped_roots.items()):
        stage_graphs: Dict[str, GeGraph] = {}
        for g in sorted(roots, key=lambda x: (x.sequence_num, x.source_path)):
            stage_key = g.stage_name or f"seq_{g.sequence_num}"
            stage_graphs[stage_key] = g

        # Pick special dynamic stages if present
        before_lowering = None
        after_split = None
        dyn_partition = None
        for stage_key, g in stage_graphs.items():
            if stage_key.startswith("ComputeGraphBeforeLowering"):
                before_lowering = g
            elif stage_key.startswith("ExecuteGraphAfterSplit"):
                after_split = g
            elif stage_key.startswith(
                "AfterDynamicShapePartition"
            ) or stage_key.startswith("After_DSP"):
                dyn_partition = g

        # Pick primary compute graph:
        # For dynamic graphs, prefer ComputeGraphBeforeLowering over raw RT2 ExecuteGraph
        # so op-level DAG analysis stays aligned with op_summary.csv.
        non_exec_candidates = [
            g
            for sk, g in stage_graphs.items()
            if not sk.startswith("ExecuteGraphAfterSplit")
            and not sk.startswith("ExeGraph")
        ]
        pool = non_exec_candidates or list(stage_graphs.values())
        if before_lowering is not None:
            primary = before_lowering
        else:
            primary = min(
                pool,
                key=lambda g: (_stage_match_rank(g.stage_name), -g.sequence_num),
            )

        is_dynamic, reasons = _detect_dynamic_shape(stage_graphs, primary)
        bundles.append(
            DiscoveredGraphBundle(
                graph_name=group_name,
                is_dynamic=is_dynamic,
                dynamic_reasons=reasons,
                primary_graph=primary,
                subgraphs=list(grouped_subs[group_name].values()),
                stage_graphs=stage_graphs,
                compute_graph_before_lowering=before_lowering,
                execute_graph_after_split=after_split,
                dynamic_partition_graph=dyn_partition,
            )
        )
    return bundles


def discover_graphs_from_dir(dump_dir: str | Path) -> List[DiscoveredGraphBundle]:
    """Find and group all ``ge_proto*.txt`` files in a dump directory."""
    root = Path(dump_dir)
    if root.is_file():
        return discover_graphs_from_paths([root])
    paths = sorted(root.rglob("ge_proto*.txt"))
    return discover_graphs_from_paths(paths)
