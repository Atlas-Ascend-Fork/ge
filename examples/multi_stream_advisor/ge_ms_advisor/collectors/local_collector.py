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

"""v1 Single-machine collector using GE dump env vars + msprof."""

from __future__ import annotations

import os
import shlex
import shutil
import subprocess
import time
from pathlib import Path
from typing import Dict, List, Optional, Tuple

from .base import BaselineCollector, CollectionArtifact

DEFAULT_DUMP_LEVEL = (
    "AfterAssignLogicalStreams|Build|AfterDynamicShapePartition|"
    "ComputeGraphBeforeLowering|ExecuteGraphAfterSplit"
)


def _find_latest_profiling_csv(prof_dir: Path) -> Optional[Path]:
    """Locate ``op_summary*.csv`` (preferred) or ``kernel_details.csv`` under ``prof_dir``."""
    op_summaries = sorted(
        prof_dir.rglob("op_summary*.csv"),
        key=lambda p: p.stat().st_mtime,
        reverse=True,
    )
    if op_summaries:
        return op_summaries[0]
    kernels = sorted(
        prof_dir.rglob("kernel_details.csv"),
        key=lambda p: p.stat().st_mtime,
        reverse=True,
    )
    if kernels:
        return kernels[0]
    return None


class LocalCollector(BaselineCollector):
    """Run a user script locally once with GE proto dump + optional msprof profiling."""

    def __init__(
        self,
        command: str,
        *,
        use_msprof: bool = True,
        msprof_bin: str = "msprof",
        aic_metrics: str = "PipeUtilization",
        dump_level: str = DEFAULT_DUMP_LEVEL,
        working_dir: Optional[Path] = None,
    ) -> None:
        self.command = command
        self.use_msprof = use_msprof
        self.msprof_bin = msprof_bin
        self.aic_metrics = aic_metrics
        self.dump_level = dump_level
        self.working_dir = working_dir

    def build_env(
        self, dump_dir: Path, extra_env: Optional[Dict[str, str]] = None
    ) -> Dict[str, str]:
        env = os.environ.copy()
        # Isolate baseline capture from stale multi-stream tuning environment variables.
        for stale_key in (
            "GE_AUTO_MULTISTREAM_PARALLEL_MODE",
            "MINIDAG_PROFILING_PATH",
            "NPU_COLLECT_PATH",
        ):
            env.pop(stale_key, None)
        env["DUMP_GE_GRAPH"] = "2"
        env["DUMP_GRAPH_FORMAT"] = "ge_proto"
        env["DUMP_GRAPH_PATH"] = str(dump_dir)
        env["DUMP_GRAPH_LEVEL"] = self.dump_level
        if extra_env:
            env.update(extra_env)
        return env

    def build_argv(self, prof_dir: Path) -> Tuple[List[str], List[str]]:
        warnings: List[str] = []
        if self.use_msprof:
            msprof_path = shutil.which(self.msprof_bin)
            if msprof_path is not None:
                argv = [
                    msprof_path,
                    f"--output={prof_dir}",
                    f"--application={self.command}",
                    f"--aic-metrics={self.aic_metrics}",
                    "--task-time=on",
                ]
                return argv, warnings
            warnings.append(
                f"{self.msprof_bin} not found in PATH; running user command without msprof wrapper."
            )
        return shlex.split(self.command), warnings

    def collect(
        self,
        output_dir: Path,
        *,
        extra_env: Optional[Dict[str, str]] = None,
        timeout: int = 1800,
    ) -> CollectionArtifact:
        dump_dir = output_dir / "dump_graphs"
        prof_dir = output_dir / "prof"
        dump_dir.mkdir(parents=True, exist_ok=True)
        prof_dir.mkdir(parents=True, exist_ok=True)
        stdout_log = output_dir / "collect_stdout.log"

        env = self.build_env(dump_dir, extra_env)
        argv, warnings = self.build_argv(prof_dir)

        started = time.monotonic()
        try:
            with stdout_log.open("w", encoding="utf-8") as log_handle:
                proc = subprocess.run(
                    argv,
                    cwd=str(self.working_dir) if self.working_dir else None,
                    env=env,
                    stdout=log_handle,
                    stderr=subprocess.STDOUT,
                    timeout=None if timeout <= 0 else timeout,
                    check=False,
                )
            exit_code = proc.returncode
        except subprocess.TimeoutExpired:
            exit_code = 124
            warnings.append(f"Baseline collection timed out after {timeout}s.")
        except OSError as exc:
            exit_code = 127
            warnings.append(f"Failed to launch collection command: {exc}")
        wall = time.monotonic() - started

        # Some older msprof versions require an explicit --export=on pass if CSV wasn't emitted
        prof_csv = _find_latest_profiling_csv(prof_dir)
        if prof_csv is None and self.use_msprof and shutil.which(self.msprof_bin):
            prof_subdirs = sorted(prof_dir.glob("PROF_*"))
            for sub in prof_subdirs:
                subprocess.run(
                    [self.msprof_bin, "--export=on", f"--output={sub}"],
                    stdout=subprocess.DEVNULL,
                    stderr=subprocess.DEVNULL,
                    timeout=300,
                    check=False,
                )
            prof_csv = _find_latest_profiling_csv(prof_dir)

        proto_files = sorted(dump_dir.rglob("ge_proto*.txt"))
        if not proto_files:
            warnings.append(
                f"No ge_proto*.txt files were produced under {dump_dir}. "
                "Verify that the script actually compiles GE graphs (no stale model cache)."
            )
        if prof_csv is None:
            warnings.append(
                f"No op_summary*.csv or kernel_details.csv found under {prof_dir}; "
                "analysis will fall back to topology-only duration estimates."
            )

        return CollectionArtifact(
            mode="local",
            command=self.command,
            dump_dir=dump_dir,
            prof_dir=prof_dir,
            proto_files=proto_files,
            profiling_csv=prof_csv,
            stdout_log=stdout_log,
            exit_code=exit_code,
            wall_seconds=wall,
            extra_env=extra_env or {},
            warnings=warnings,
        )
