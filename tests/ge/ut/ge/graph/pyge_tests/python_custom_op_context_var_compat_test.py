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

"""Pytest coverage for ``ge.custom_op._context_var_compat``.

``_scope`` and ``context`` are imported at the top level of
``ge.custom_op._bridge`` when an OM carrying a ``PYTHON_CUSTOM_OPS`` partition
is restored.  A trimmed embedded interpreter (``lib-dynload`` missing from
``sys.path``) can not import ``contextvars``, so both modules must obtain
``ContextVar`` through the shim and keep working on the ``threading.local``
fallback.

``sys.modules["contextvars"] = None`` is used to force ``import contextvars``
to raise ``ImportError``: on some interpreters ``_contextvars`` is statically
linked, so trimming ``sys.path`` alone does not reproduce the failure.
"""

import importlib
import importlib.util
import json
import os
import subprocess
import sys
import threading
from pathlib import Path

import pytest

try:
    custom_op = importlib.import_module("ge.custom_op")
    compat_mod = importlib.import_module("ge.custom_op._context_var_compat")
    scope_mod = importlib.import_module("ge.custom_op._scope")
except ImportError as exc:  # pragma: no cover - environment without the package
    pytest.skip(f"无法导入 Python custom op 相关模块: {exc}", allow_module_level=True)

# ``context`` 依赖 native artifact；无构建产物时只做源码级检查。
try:
    context_mod = importlib.import_module("ge.custom_op.context")
except ImportError:  # pragma: no cover - environment without the native artifact
    context_mod = None

CUSTOM_OP_PKG_DIR = Path(custom_op.__file__).resolve().parent
SHIM_PATH = CUSTOM_OP_PKG_DIR / "_context_var_compat.py"
GE_PKG_PARENT = CUSTOM_OP_PKG_DIR.parent.parent


def _load_shim_standalone(module_name):
    spec = importlib.util.spec_from_file_location(module_name, SHIM_PATH)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def test_shim_prefers_standard_library_contextvar():
    import contextvars

    assert compat_mod.ContextVar is contextvars.ContextVar
    assert scope_mod.ContextVar is contextvars.ContextVar
    if context_mod is not None:
        assert context_mod.ContextVar is contextvars.ContextVar


def test_scope_and_context_import_context_var_through_shim():
    for name in ("_scope", "context"):
        source = (CUSTOM_OP_PKG_DIR / f"{name}.py").read_text(encoding="utf-8")
        assert "from contextvars import" not in source, name
        assert "from ._context_var_compat import ContextVar" in source, name


def test_fallback_context_var_matches_stdlib_token_semantics(monkeypatch):
    import contextvars

    std_var = contextvars.ContextVar("ge_custom_op_test", default=None)

    monkeypatch.setitem(sys.modules, "contextvars", None)
    with pytest.raises(ImportError):
        import contextvars  # noqa: F401

    fallback_shim = _load_shim_standalone("_context_var_compat_fallback_for_test")
    fallback_cls = fallback_shim.ContextVar
    assert fallback_cls is not std_var.__class__
    assert fallback_cls.__module__ != "contextvars"
    # ``_scope.py`` evaluates ``ContextVar[Optional[int]]`` at runtime.
    assert fallback_cls[int] is fallback_cls

    for var in (std_var, fallback_cls("ge_custom_op_test", default=None)):
        assert var.get() is None

        token = var.set(1)
        assert var.get() == 1
        var.reset(token)
        assert var.get() is None

        outer = var.set("outer")
        inner = var.set("inner")
        assert var.get() == "inner"
        var.reset(inner)
        assert var.get() == "outer"
        var.reset(outer)
        assert var.get() is None


def test_fallback_context_var_is_thread_local(monkeypatch):
    monkeypatch.setitem(sys.modules, "contextvars", None)
    fallback_cls = _load_shim_standalone(
        "_context_var_compat_thread_for_test"
    ).ContextVar

    var = fallback_cls("ge_custom_op_test_thread", default="main")
    seen = {}

    def worker():
        var.set("worker")
        seen["worker"] = var.get()

    thread = threading.Thread(target=worker)
    thread.start()
    thread.join()

    assert seen["worker"] == "worker"
    assert var.get() == "main"


def test_scope_imports_when_contextvars_is_unavailable():
    # 子进程：裁掉 lib-dynload，并阻断 contextvars；``_scope`` 必须仍可导入并落到 fallback。
    script = "\n".join(
        [
            "import json, sys",
            "sys.path[:] = [p for p in sys.path if 'lib-dynload' not in p]",
            "sys.modules['contextvars'] = None",
            "try:",
            "    import contextvars",
            "    blocked = False",
            "except ImportError:",
            "    blocked = True",
            "import ge.custom_op._scope",
            "import ge.custom_op._context_var_compat as compat",
            "print(json.dumps({'contextvars_blocked': blocked, 'contextvar_module': compat.ContextVar.__module__,",
            "                  'scope_uses_fallback': ge.custom_op._scope.ContextVar is compat.ContextVar}))",
        ]
    )
    env = dict(os.environ, PYTHONPATH=str(GE_PKG_PARENT))
    result = subprocess.run(
        [sys.executable, "-c", script],
        env=env,
        capture_output=True,
        text=True,
        check=False,
    )
    assert result.returncode == 0, result.stderr
    payload = json.loads(result.stdout.strip().splitlines()[-1])
    assert payload["contextvars_blocked"] is True
    assert payload["contextvar_module"] == "ge.custom_op._context_var_compat"
    assert payload["scope_uses_fallback"] is True
