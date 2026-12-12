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

"""v2 Cross-machine offline collector interface skeleton.

Follows the same two-stage contract as ``ge/examples/multi_stream_autotune/ge_ms_autotune.py``:
1. Compile machine runs ``--compile-command`` with ``DUMP_GE_GRAPH=2`` + ``ge_proto``
   to obtain both ``ge_proto_*.txt`` and baseline ``.om``.
2. Target NPU machine receives the baseline ``.om`` via SCP, runs ``msprof`` over
   ``target.run_command`` via SSH, and returns ``op_summary*.csv``.
"""

from __future__ import annotations

from pathlib import Path
from typing import Dict, Optional

from .base import BaselineCollector, CollectionArtifact


class RemoteOfflineCollector(BaselineCollector):
    """Reserved v2 collector for cross-machine offline compile + target NPU execution."""

    def __init__(
        self,
        compile_command: str,
        target_json: Path,
        *,
        aic_metrics: str = "PipeUtilization",
    ) -> None:
        self.compile_command = compile_command
        self.target_json = target_json
        self.aic_metrics = aic_metrics

    def collect(
        self,
        output_dir: Path,
        *,
        extra_env: Optional[Dict[str, str]] = None,
        timeout: int = 1800,
    ) -> CollectionArtifact:
        raise NotImplementedError(
            "Cross-machine offline collection (v2) is reserved on this interface. "
            "In v1, either run on the single NPU host via LocalCollector, or collect "
            "ge_proto_*.txt and op_summary*.csv and pass them to `ge-ms-advisor analyze`."
        )
