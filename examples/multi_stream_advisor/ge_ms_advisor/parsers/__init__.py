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

"""Parsers for GE dump graphs, profiling CSVs, and Ascend SoC specs."""

__all__ = [
    "GeEdge",
    "GeGraph",
    "GeNode",
    "GeTensorDesc",
    "parse_ge_proto_file",
    "parse_ge_proto_text",
    "OpProfileSummary",
    "ProfilingDataset",
    "RawKernelRecord",
    "export_minidag_profiling_csv",
    "parse_profiling_csv",
    "SocSpec",
    "detect_soc_spec",
]

from .ge_proto_parser import (
    GeEdge,
    GeGraph,
    GeNode,
    GeTensorDesc,
    parse_ge_proto_file,
    parse_ge_proto_text,
)
from .profiling_parser import (
    OpProfileSummary,
    ProfilingDataset,
    RawKernelRecord,
    export_minidag_profiling_csv,
    parse_profiling_csv,
)
from .soc_detector import SocSpec, detect_soc_spec
