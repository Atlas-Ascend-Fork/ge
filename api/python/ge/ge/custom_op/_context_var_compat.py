#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# -----------------------------------------------------------------------------------------------------------
# Copyright (c) 2026 Huawei Technologies Co., Ltd.
# This program is free software, you can redistribute it and/or modify it under the terms and conditions of
# CANN Open Software License Agreement Version 2.0 (the "License").
# Please refer to the License for details. You may not use this file except in compliance with the License.
# THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
# INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
# See LICENSE in the root of the software repository for the full text of the License.
# -----------------------------------------------------------------------------------------------------------

"""``ContextVar`` compatibility shim for the GE custom-op runtime modules.

Prefer the standard library ``contextvars``.  An embedded or host-trimmed
interpreter may have ``lib-dynload`` missing from ``sys.path``, so
``import contextvars`` fails with ``ImportError`` at import time (no
``_contextvars`` C extension).  ``ge.custom_op._bridge`` imports ``_scope``
and ``context`` at module top level, so that failure would block loading an
OM carrying a ``PYTHON_CUSTOM_OPS`` partition before any embedded source runs.

Fallback semantics: every GE custom-op callback is synchronous and the
load-time restore is serialized on the C++ side, so a ``threading.local``
slot per variable is equivalent to ``ContextVar(default=...)`` -- the thread
that set the binding sees it, other threads see the default.  Only the
surface used by ``_scope`` / ``context`` is provided: ``get`` / ``set`` /
``reset`` with token semantics.  There is no ``copy_context``.
"""

import threading

try:
    from contextvars import ContextVar  # noqa: F401
except ImportError:  # pragma: no cover - depends on the interpreter build
    _MISSING = object()

    class ContextVar:  # type: ignore[no-redef]
        """Minimal ``contextvars.ContextVar`` replacement backed by ``threading.local``."""

        def __init__(self, name, default=None):
            self.name = name
            self._default = default
            self._local = threading.local()

        def __class_getitem__(cls, item):
            # ``_scope.py`` evaluates ``ContextVar[Optional[int]]`` annotations at runtime.
            return cls

        def get(self):
            return getattr(self._local, "value", self._default)

        def set(self, value):
            token = getattr(self._local, "value", _MISSING)
            self._local.value = value
            return token

        def reset(self, token):
            if token is _MISSING:
                self._local.__dict__.pop("value", None)
            else:
                self._local.value = token
