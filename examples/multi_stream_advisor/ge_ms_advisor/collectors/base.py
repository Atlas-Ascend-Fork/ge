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

"""Abstract collector contract shared by v1 single-machine and v2 cross-machine modes."""

from __future__ import annotations

from abc import ABC, abstractmethod
from dataclasses import dataclass, field
from pathlib import Path
from typing import Dict, List, Optional


@dataclass
class CollectionArtifact:
    mode: str  # "local" | "remote_offline"
    command: str
    dump_dir: Path
    prof_dir: Path
    proto_files: List[Path] = field(default_factory=list)
    profiling_csv: Optional[Path] = None
    stdout_log: Optional[Path] = None
    exit_code: int = 0
    wall_seconds: float = 0.0
    extra_env: Dict[str, str] = field(default_factory=dict)
    warnings: List[str] = field(default_factory=list)

    def to_dict(self) -> Dict[str, object]:
        return {
            "mode": self.mode,
            "command": self.command,
            "dump_dir": str(self.dump_dir),
            "prof_dir": str(self.prof_dir),
            "proto_files": [str(p) for p in self.proto_files],
            "profiling_csv": str(self.profiling_csv) if self.profiling_csv else None,
            "stdout_log": str(self.stdout_log) if self.stdout_log else None,
            "exit_code": self.exit_code,
            "wall_seconds": round(self.wall_seconds, 2),
            "warnings": self.warnings,
        }


class BaselineCollector(ABC):
    """Interface for collecting GE ``ge_proto`` dumps and profiling data."""

    @abstractmethod
    def collect(
        self,
        output_dir: Path,
        *,
        extra_env: Optional[Dict[str, str]] = None,
        timeout: int = 1800,
    ) -> CollectionArtifact:
        """Execute one collection pass and return discovered dump & profiling paths."""
