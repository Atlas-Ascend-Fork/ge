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

"""Ascend SoC hardware specification detector (AIC / AIV core counts & L2 size).

Reads hardware capabilities strictly from explicit CLI overrides, CANN platform
configuration INI files (``SoCInfo``), or the public ``libruntime`` C API
(``rtGetSocSpec``) without hardcoding product-specific chip lookup tables.
"""

from __future__ import annotations

import configparser
import ctypes
import os
import re
import subprocess
from dataclasses import dataclass
from pathlib import Path
from typing import Dict, Optional, Tuple

_BYTES_PER_MIB = 1024.0 * 1024.0


@dataclass(frozen=True)
class SocSpec:
    soc_version: str
    ai_core_cnt: int
    vector_core_cnt: int
    source: str
    l2_cache_mb: Optional[float] = None

    def to_dict(self) -> Dict[str, object]:
        return {
            "soc_version": self.soc_version,
            "ai_core_cnt": self.ai_core_cnt,
            "vector_core_cnt": self.vector_core_cnt,
            "l2_cache_mb": round(self.l2_cache_mb, 2)
            if self.l2_cache_mb is not None
            else None,
            "source": self.source,
        }


def _parse_l2_bytes_to_mb(raw: Optional[str]) -> Optional[float]:
    if not raw:
        return None
    text = raw.strip()
    try:
        val = int(text, 0)
    except ValueError:
        try:
            val = int(float(text))
        except ValueError:
            return None
    if val <= 0:
        return None
    # Platform INI & rtGetSocSpec report l2_size in bytes (e.g. 100663296 = 96 MiB).
    if val >= 65536:
        return val / _BYTES_PER_MIB
    return float(val)


def _query_runtime_soc_spec() -> Optional[Tuple[int, int, Optional[float]]]:
    try:
        lib = ctypes.CDLL("libruntime.so")
        fn = lib.rtGetSocSpec
        fn.restype = ctypes.c_int32
        fn.argtypes = (
            ctypes.c_char_p,
            ctypes.c_char_p,
            ctypes.c_char_p,
            ctypes.c_uint32,
        )
    except (OSError, AttributeError):
        return None

    def _read_str(section: bytes, key: str) -> Optional[str]:
        buf = ctypes.create_string_buffer(128)
        rc = fn(section, key.encode("utf-8"), buf, 128)
        if rc != 0:
            return None
        return buf.value.decode("utf-8", errors="replace").strip()

    def _read_int(key: str) -> Optional[int]:
        raw = _read_str(b"SoCInfo", key)
        if raw is None:
            return None
        try:
            return int(raw)
        except ValueError:
            return None

    aic = _read_int("ai_core_cnt")
    aiv = _read_int("vector_core_cnt")
    l2_mb = _parse_l2_bytes_to_mb(_read_str(b"SoCInfo", "l2_size"))
    if aic is not None and aic > 0 and aiv is not None and aiv >= 0:
        return aic, aiv, l2_mb
    return None


def _query_cann_platform_ini(
    soc_version: str,
) -> Optional[Tuple[int, int, Optional[float], Path]]:
    roots = []
    for env_key in ("ASCEND_HOME_PATH", "ASCEND_TOOLKIT_HOME", "ASCEND_AICPU_PATH"):
        val = os.environ.get(env_key)
        if val:
            roots.append(Path(val))
    roots.append(Path("/usr/local/Ascend/ascend-toolkit/latest"))

    for root in roots:
        if not root.exists():
            continue
        ini_paths = sorted(
            set(root.glob(f"**/data/platform_config/{soc_version}.ini"))
            | set(root.glob(f"**/data/platform_config/**/{soc_version}.ini"))
        )
        for ini in ini_paths:
            parser = configparser.ConfigParser()
            try:
                parser.read(ini, encoding="utf-8")
            except Exception:
                continue
            if "SoCInfo" not in parser:
                continue
            sec = parser["SoCInfo"]
            try:
                aic = int(sec.get("ai_core_cnt", "0").strip())
                aiv = int(sec.get("vector_core_cnt", "0").strip())
            except ValueError:
                continue
            if aic <= 0:
                continue
            l2_raw = sec.get("l2_size")
            if not l2_raw and "Memory" in parser:
                l2_raw = parser["Memory"].get("l2_size")
            l2_mb = _parse_l2_bytes_to_mb(l2_raw)
            return aic, aiv, l2_mb, ini
    return None


_NPU_SMI_SOC_RE = re.compile(r"\|\s*\d+\s+([A-Za-z0-9_]+)\s+\|")


def _probe_npu_smi_soc() -> Optional[str]:
    try:
        proc = subprocess.run(
            ["npu-smi", "info"],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            timeout=5,
            check=False,
        )
    except (OSError, subprocess.SubprocessError):
        return None
    if proc.returncode != 0:
        return None
    for line in proc.stdout.splitlines():
        matched = _NPU_SMI_SOC_RE.search(line)
        if matched:
            token = matched.group(1).strip()
            if token.lower().startswith("ascend"):
                return token
            return f"Ascend{token}"
    return None


def detect_soc_spec(
    *,
    soc_version: Optional[str] = None,
    ai_core_cnt: Optional[int] = None,
    vector_core_cnt: Optional[int] = None,
    l2_cache_mb: Optional[float] = None,
) -> SocSpec:
    """Resolve target SoC core counts & L2 cache size from INI/Runtime/CLI."""
    if ai_core_cnt is not None and ai_core_cnt > 0:
        aiv = (
            vector_core_cnt
            if (vector_core_cnt is not None and vector_core_cnt >= 0)
            else 0
        )
        name = soc_version or "CustomSoC"
        resolved_l2 = l2_cache_mb
        if resolved_l2 is None and soc_version:
            ini_hit = _query_cann_platform_ini(soc_version)
            if ini_hit is not None:
                resolved_l2 = ini_hit[2]
        return SocSpec(
            soc_version=name,
            ai_core_cnt=ai_core_cnt,
            vector_core_cnt=aiv,
            source="cli_override",
            l2_cache_mb=resolved_l2,
        )

    if soc_version:
        ini_hit = _query_cann_platform_ini(soc_version)
        if ini_hit is not None:
            return SocSpec(
                soc_version=soc_version,
                ai_core_cnt=ini_hit[0],
                vector_core_cnt=ini_hit[1],
                source=f"platform_ini:{ini_hit[3]}",
                l2_cache_mb=l2_cache_mb if l2_cache_mb is not None else ini_hit[2],
            )

    rt_hit = _query_runtime_soc_spec()
    if rt_hit is not None:
        name = soc_version or "RuntimeDetected"
        resolved_l2 = l2_cache_mb if l2_cache_mb is not None else rt_hit[2]
        if resolved_l2 is None:
            smi_soc = soc_version or _probe_npu_smi_soc()
            if smi_soc:
                ini_hit = _query_cann_platform_ini(smi_soc)
                if ini_hit is not None:
                    resolved_l2 = ini_hit[2]
        return SocSpec(
            soc_version=name,
            ai_core_cnt=rt_hit[0],
            vector_core_cnt=rt_hit[1],
            source="libruntime_rtGetSocSpec",
            l2_cache_mb=resolved_l2,
        )

    smi_soc = _probe_npu_smi_soc()
    if smi_soc:
        ini_hit = _query_cann_platform_ini(smi_soc)
        if ini_hit is not None:
            return SocSpec(
                soc_version=smi_soc,
                ai_core_cnt=ini_hit[0],
                vector_core_cnt=ini_hit[1],
                source=f"npu_smi+ini:{ini_hit[3]}",
                l2_cache_mb=l2_cache_mb if l2_cache_mb is not None else ini_hit[2],
            )

    name = soc_version or "UnknownSoC(offline_default)"
    return SocSpec(
        soc_version=name,
        ai_core_cnt=24,
        vector_core_cnt=48,
        source="offline_default_unknown",
        l2_cache_mb=l2_cache_mb,
    )
