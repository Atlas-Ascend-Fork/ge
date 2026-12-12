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

"""Core analysis modules for GE Multi-Stream Advisor."""

__all__ = [
    "BottleneckFinding",
    "diagnose_graph_bottlenecks",
    "DagMetrics",
    "EnrichedNode",
    "compute_dag_metrics",
    "DiscoveredGraphBundle",
    "discover_graphs_from_dir",
    "discover_graphs_from_paths",
    "MismatchDiagnosis",
    "NoBenefitReason",
    "analyze_pre_run_no_benefit",
    "compute_real_overlap_pct",
    "diagnose_post_verify_mismatch",
    "GlobalRecommendation",
    "GraphRecommendation",
    "recommend_for_static_graph",
    "recommend_global_config",
    "CandidateConfig",
    "SimulationResult",
    "parse_candidate_config",
    "simulate_candidate",
]

from .bottleneck_diagnoser import BottleneckFinding, diagnose_graph_bottlenecks
from .dag_metrics import DagMetrics, EnrichedNode, compute_dag_metrics
from .graph_classifier import (
    DiscoveredGraphBundle,
    discover_graphs_from_dir,
    discover_graphs_from_paths,
)
from .no_benefit_analyzer import (
    MismatchDiagnosis,
    NoBenefitReason,
    analyze_pre_run_no_benefit,
    compute_real_overlap_pct,
    diagnose_post_verify_mismatch,
)
from .recommender import (
    GlobalRecommendation,
    GraphRecommendation,
    recommend_for_static_graph,
    recommend_global_config,
)
from .simulator import (
    CandidateConfig,
    SimulationResult,
    parse_candidate_config,
    simulate_candidate,
)
