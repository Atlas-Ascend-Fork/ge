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

"""Lightweight on-board verification bridging to GE's ``ge_ms_autotune.py``."""

__all__ = [
    "DEFAULT_AUTOTUNE_SCRIPT",
    "DEFAULT_EARLY_STOP_MIN_SPEEDUP",
    "DEFAULT_EARLY_STOP_RATIO",
    "VerificationCandidate",
    "VerificationEntry",
    "VerificationReport",
    "build_verification_candidates",
    "run_board_verification",
]

from .board_verifier import (
    DEFAULT_AUTOTUNE_SCRIPT,
    DEFAULT_EARLY_STOP_MIN_SPEEDUP,
    DEFAULT_EARLY_STOP_RATIO,
    VerificationCandidate,
    VerificationEntry,
    VerificationReport,
    build_verification_candidates,
    run_board_verification,
)
