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

"""Pytest coverage for schema-bound Python declare_resource_usage callbacks.

覆盖辅流资源编译期统计的 Python 化：接口反射与严格发现、schema-bound 签名校验、
实参组装与作用域、返回值与失效语义，以及 native borrowed view 的公开面与参数契约。
统计本身（union 去重、粘滞错误复核、模型属性写入、根/子模型聚合）全部在 C++ 侧，
由 model_builder / graph_builder 的既有 UT 覆盖，本文件不重复。
"""

import contextvars
import ctypes
import importlib
from pathlib import Path
from typing import List, Optional

import pytest

from ge.runtime import Tensor

# GE 的 pyge 测试目标安装 native wheel；导入失败应当直接暴露，而不是跳过测试。
bridge = importlib.import_module("ge.custom_op._bridge")
context = importlib.import_module("ge.custom_op.context")
custom_op = importlib.import_module("ge.custom_op")
registry = importlib.import_module("ge.custom_op.registry")


@pytest.fixture(autouse=True)
def clear_python_custom_op_runtime():
    custom_op.clear_registered_op_impls()
    bridge.clear_op_impl_holders()
    yield
    bridge.clear_op_impl_holders()
    custom_op.clear_registered_op_impls()


class _FakeRuntimeAttrs:
    def __init__(self):
        self.calls = []

    def __getattr__(self, name):
        if not name.startswith("get_"):
            raise AttributeError(name)

        def getter(index):
            self.calls.append((name, index))
            return (name, index)

        return getter


class _FakeResourceUsageContext:
    """按 native BorrowedResourceUsageContext 的 _get_* 契约构造的替身。"""

    def __init__(self):
        self.invalidated = False
        self.attrs = _FakeRuntimeAttrs()
        self.attrs_requested = False
        self.calls = []
        self.reported = []

    def _get_required_input_tensor(self, ir_index):
        self.calls.append(("required_input", ir_index))
        return ("required_input", ir_index)

    def _get_optional_input_tensor(self, ir_index):
        self.calls.append(("optional_input", ir_index))
        return None

    def _get_dynamic_input_num(self, ir_index):
        self.calls.append(("dynamic_input_num", ir_index))
        return 2

    def _get_dynamic_input_tensor(self, ir_index, relative_index):
        self.calls.append(("dynamic_input", ir_index, relative_index))
        return ("dynamic_input", ir_index, relative_index)

    def _get_required_output_tensor(self, ir_index):
        self.calls.append(("required_output", ir_index))
        return ("required_output", ir_index)

    def _get_dynamic_output_num(self, ir_index):
        self.calls.append(("dynamic_output_num", ir_index))
        return 2

    def _get_dynamic_output_tensor(self, ir_index, relative_index):
        self.calls.append(("dynamic_output", ir_index, relative_index))
        return ("dynamic_output", ir_index, relative_index)

    def _get_attrs(self):
        self.attrs_requested = True
        return self.attrs

    def report_attached_stream(self, keys):
        self.reported.append(list(keys))

    def _invalidate(self):
        self.invalidated = True


def _full_ir_meta(op_type: str) -> dict:
    return {
        "op_type": op_type,
        "inputs": [
            {"name": "first", "kind": 0},
            {"name": "maybe", "kind": 1},
            {"name": "many", "kind": 2},
        ],
        "attrs": [{"name": "alpha", "type": "VT_INT"}],
        "outputs": [
            {"name": "result", "kind": 0},
            {"name": "result_many", "kind": 1},
        ],
    }


def _minimal_ir_meta(op_type: str) -> dict:
    """只含 1 个 required 输入与 1 个 required 输出的最小 canonical IR。"""

    return {
        "op_type": op_type,
        "inputs": [{"name": "first", "kind": 0}],
        "attrs": [],
        "outputs": [{"name": "result", "kind": 0}],
    }


def _create_holder(instance_id: str, op_type: str) -> None:
    descriptors = {}
    for item in bridge.load_and_get_op_impl_descriptors():
        descriptors[item["op_type"]] = item
    assert bridge.create_op_impl_holder(
        instance_id, descriptors[op_type]["descriptor_key"]
    )


def test_resource_usage_interface_constant_matches_cpp_side():
    # 字符串必须与 runtime/custom_op/python_custom_op_bridge_descriptors.cc 的
    # kInterfaceResourceUsage 逐字一致，两侧任一方改动都会导致注册失败。
    assert registry.INTERFACE_RESOURCE_USAGE == "resource_usage"
    assert (
        registry.INTERFACE_RESOURCE_USAGE,
        "declare_resource_usage",
    ) in registry._METHOD_INTERFACES


def test_declare_resource_usage_is_reflected_as_interface():
    @custom_op.register_op_impl(op_type="ReportOnlyOp")
    class ReportOnlyOp:
        def execute(self, first: Tensor) -> None:
            pass

        def declare_resource_usage(self, first: Tensor, result: Tensor) -> None:
            pass

    descriptor = ReportOnlyOp.__ge_op_impl_descriptor__
    assert registry.INTERFACE_RESOURCE_USAGE in descriptor.interfaces
    assert registry.INTERFACE_EAGER_EXECUTE in descriptor.interfaces
    assert (
        registry.INTERFACE_RESOURCE_USAGE in descriptor.to_bridge_dict()["interfaces"]
    )
    # descriptor key 可反查，保证 bridge 注册与 holder 创建链路一致
    assert (
        custom_op.get_registered_op_impl_by_descriptor_key(descriptor.descriptor_key)
        is descriptor
    )


def test_absent_declare_resource_usage_is_not_reflected():
    @custom_op.register_op_impl(op_type="PlainEagerOp")
    class PlainEagerOp:
        def execute(self, first: Tensor) -> None:
            pass

    descriptor = PlainEagerOp.__ge_op_impl_descriptor__
    assert registry.INTERFACE_RESOURCE_USAGE not in descriptor.interfaces


def test_non_callable_declare_resource_usage_is_rejected_at_registration():
    # 严格发现（O-3）：显式声明了同名属性但不可调用时必须在注册期报错，
    # 否则资源申报会被静默漏计且没有任何提示。
    with pytest.raises(TypeError, match="declare_resource_usage must be callable"):

        @custom_op.register_op_impl(op_type="BadReportOp")
        class BadReportOp:
            def execute(self, first: Tensor) -> None:
                pass

            declare_resource_usage = 1


def test_non_callable_declare_launch_args_keeps_legacy_lenient_discovery():
    # 回归：declare_launch_args 保留 legacy 宽松发现，不因新增严格接口而改变既有行为。
    @custom_op.register_op_impl(op_type="LenientAnnotatedOp")
    class LenientAnnotatedOp:
        def execute(self, first: Tensor) -> None:
            pass

        declare_launch_args = 1

    descriptor = LenientAnnotatedOp.__ge_op_impl_descriptor__
    assert registry.INTERFACE_ANNOTATED_ARGS not in descriptor.interfaces
    assert registry.INTERFACE_EAGER_EXECUTE in descriptor.interfaces


def test_staticmethod_declare_resource_usage_is_reflected():
    @custom_op.register_op_impl(op_type="StaticReportOp")
    class StaticReportOp:
        def execute(self, first: Tensor) -> None:
            pass

        @staticmethod
        def declare_resource_usage(first: Tensor, result: Tensor) -> None:
            pass

    descriptor = StaticReportOp.__ge_op_impl_descriptor__
    assert registry.INTERFACE_RESOURCE_USAGE in descriptor.interfaces


def test_declare_resource_usage_without_eager_execute_is_rejected():
    # P-27b：声明式算子申报资源在 C++ 侧被 GetResourceUsageReporter 显式跳过（防双计），
    # 而 C++ IsValid 判该能力组合非法并会让整批 Python 算子注册中止。
    # 故在注册前按类名单点报错，把影响面限制在写错的这个类。
    with pytest.raises(TypeError, match="without an Eager execute method"):

        @custom_op.register_op_impl(op_type="AnnotatedReportOp")
        class AnnotatedReportOp:
            def declare_launch_args(self, ctx) -> None:
                pass

            def declare_resource_usage(self, first: Tensor, result: Tensor) -> None:
                pass


def test_declare_resource_usage_with_compile_only_is_rejected():
    # compilable 同样不是 eager：kCompilable 不满足 C++ IsValid 要求的 kEagerExecute。
    with pytest.raises(TypeError, match="without an Eager execute method"):

        @custom_op.register_op_impl(op_type="CompilableReportOp")
        class CompilableReportOp:
            def compile(self, ctx) -> None:
                pass

            def declare_resource_usage(self, first: Tensor, result: Tensor) -> None:
                pass


def test_declare_resource_usage_with_host_cpu_execute_only_is_rejected():
    # host_cpu_execute 不是 eager_execute：无 eager 执行则申报值永不兑现（P-27a 虚计场景）。
    with pytest.raises(TypeError, match="without an Eager execute method"):

        @custom_op.register_op_impl(op_type="HostReportOp")
        class HostReportOp:
            @custom_op.register_kernel(backend=custom_op.OpBackend.HOST)
            def execute(self, first: Tensor) -> None:
                pass

            def declare_resource_usage(self, first: Tensor, result: Tensor) -> None:
                pass


def test_declare_resource_usage_with_eager_execute_is_accepted():
    @custom_op.register_op_impl(op_type="EagerReportOp")
    class EagerReportOp:
        def execute(self, first: Tensor) -> None:
            pass

        def declare_resource_usage(self, first: Tensor, result: Tensor) -> None:
            pass

    descriptor = EagerReportOp.__ge_op_impl_descriptor__
    assert registry.INTERFACE_EAGER_EXECUTE in descriptor.interfaces
    assert registry.INTERFACE_RESOURCE_USAGE in descriptor.interfaces


def test_device_kernel_binding_counts_as_eager_for_resource_usage():
    # register_kernel(DEVICE) 形式的 eager 同样满足共存要求，不能只认 legacy execute。
    @custom_op.register_op_impl(op_type="KernelReportOp")
    class KernelReportOp:
        @custom_op.register_kernel(backend=custom_op.OpBackend.DEVICE)
        def execute(self, first: Tensor) -> None:
            pass

        def declare_resource_usage(self, first: Tensor, result: Tensor) -> None:
            pass

    descriptor = KernelReportOp.__ge_op_impl_descriptor__
    assert registry.INTERFACE_EAGER_EXECUTE in descriptor.interfaces
    assert registry.INTERFACE_RESOURCE_USAGE in descriptor.interfaces


def test_annotated_args_op_without_resource_usage_is_unaffected():
    # 回归：P-27b 的校验只针对 declare_resource_usage，不得影响纯声明式算子注册。
    @custom_op.register_op_impl(op_type="PlainAnnotatedOp")
    class PlainAnnotatedOp:
        def declare_launch_args(self, ctx) -> None:
            pass

    descriptor = PlainAnnotatedOp.__ge_op_impl_descriptor__
    assert registry.INTERFACE_ANNOTATED_ARGS in descriptor.interfaces
    assert registry.INTERFACE_RESOURCE_USAGE not in descriptor.interfaces
    assert registry.INTERFACE_EAGER_EXECUTE not in descriptor.interfaces


def test_compile_only_op_without_resource_usage_is_unaffected():
    # 回归：纯 compilable 算子（无 execute）仍合法，新校验不得误伤。
    @custom_op.register_op_impl(op_type="PlainCompilableOp")
    class PlainCompilableOp:
        def compile(self, ctx) -> None:
            pass

    descriptor = PlainCompilableOp.__ge_op_impl_descriptor__
    assert registry.INTERFACE_COMPILABLE in descriptor.interfaces
    assert registry.INTERFACE_RESOURCE_USAGE not in descriptor.interfaces


def test_get_resource_usage_ctx_is_unavailable_outside_callback():
    with pytest.raises(
        RuntimeError, match="only available inside declare_resource_usage"
    ):
        custom_op.get_resource_usage_ctx()


def test_resource_usage_context_scope_is_nested_and_invalidated():
    outer = object()
    inner = object()
    copied_contexts = []

    with context._resource_usage_ctx_scope(outer):
        assert custom_op.get_resource_usage_ctx() is outer
        with context._resource_usage_ctx_scope(inner):
            assert custom_op.get_resource_usage_ctx() is inner
            copied_contexts.append(contextvars.copy_context())
        assert custom_op.get_resource_usage_ctx() is outer

    with pytest.raises(
        RuntimeError, match="only available inside declare_resource_usage"
    ):
        custom_op.get_resource_usage_ctx()
    # ContextVar 作用域不得跨线程/跨 copy_context 泄漏
    with pytest.raises(
        RuntimeError, match="only available inside declare_resource_usage"
    ):
        copied_contexts[0].run(custom_op.get_resource_usage_ctx)


def test_resource_usage_scope_does_not_leak_into_other_callback_scopes():
    resource_ctx = _FakeResourceUsageContext()
    with context._resource_usage_ctx_scope(resource_ctx):
        assert custom_op.get_resource_usage_ctx() is resource_ctx
        with pytest.raises(
            RuntimeError, match="only available inside declare_launch_args"
        ):
            custom_op.get_declare_launch_args_ctx()


def test_call_declare_resource_usage_binds_inputs_outputs_attrs_and_context():
    seen = []

    @custom_op.register_op_impl(op_type="SchemaReportOp")
    class SchemaReportOp:
        # P-27b：资源申报只对 Eager 算子生效，故本文件所有实现
        # declare_resource_usage 的用例类都必须带 execute，否则注册期即报 TypeError。
        def execute(
            self,
            first: Tensor,
            maybe: Optional[Tensor],
            many: List[Tensor],
        ) -> None:
            pass

        def declare_resource_usage(
            self,
            first: Tensor,
            maybe: Optional[Tensor],
            many: List[Tensor],
            result: Tensor,
            result_many: List[Tensor],
            *,
            alpha: int,
        ) -> None:
            ctx = custom_op.get_resource_usage_ctx()
            seen.append((first, maybe, many, result, result_many, alpha, ctx))
            ctx.report_attached_stream(["aux-a", "aux-b"])

    _create_holder("report-1", "SchemaReportOp")
    ir_meta = _full_ir_meta("SchemaReportOp")
    ctx = _FakeResourceUsageContext()

    bridge.call_declare_resource_usage("report-1", ir_meta, ctx)

    assert len(seen) == 1
    first, maybe, many, result, result_many, alpha, captured = seen[0]
    assert first == ("required_input", 0)
    assert maybe is None
    assert many == [("dynamic_input", 2, 0), ("dynamic_input", 2, 1)]
    assert result == ("required_output", 0)
    assert result_many == [("dynamic_output", 1, 0), ("dynamic_output", 1, 1)]
    assert alpha == ("get_int", 0)
    assert captured is ctx
    # 上报透传到 context，Python 侧不做任何去重或缓存
    assert ctx.reported == [["aux-a", "aux-b"]]
    assert ctx.invalidated is True


def test_call_declare_resource_usage_rejects_non_none_return():
    @custom_op.register_op_impl(op_type="ReturningReportOp")
    class ReturningReportOp:
        def execute(self, first: Tensor) -> None:
            pass

        def declare_resource_usage(self, first: Tensor, result: Tensor) -> None:
            return 0

    _create_holder("report-2", "ReturningReportOp")
    ctx = _FakeResourceUsageContext()

    with pytest.raises(TypeError, match="declare_resource_usage must return None"):
        bridge.call_declare_resource_usage(
            "report-2", _minimal_ir_meta("ReturningReportOp"), ctx
        )
    # 失败路径同样必须失效 context，避免回调外继续访问
    assert ctx.invalidated is True


def test_call_declare_resource_usage_invalidates_context_when_callback_raises():
    @custom_op.register_op_impl(op_type="RaisingReportOp")
    class RaisingReportOp:
        def execute(self, first: Tensor) -> None:
            pass

        def declare_resource_usage(self, first: Tensor, result: Tensor) -> None:
            raise ValueError("boom")

    _create_holder("report-3", "RaisingReportOp")
    ctx = _FakeResourceUsageContext()

    with pytest.raises(ValueError, match="boom"):
        bridge.call_declare_resource_usage(
            "report-3", _minimal_ir_meta("RaisingReportOp"), ctx
        )
    assert ctx.invalidated is True


def test_call_declare_resource_usage_requires_canonical_ir():
    @custom_op.register_op_impl(op_type="NoIrReportOp")
    class NoIrReportOp:
        def execute(self, first: Tensor) -> None:
            pass

        def declare_resource_usage(self, first: Tensor, result: Tensor) -> None:
            pass

    _create_holder("report-4", "NoIrReportOp")
    ctx = _FakeResourceUsageContext()

    with pytest.raises(RuntimeError, match="canonical IR not found"):
        bridge.call_declare_resource_usage("report-4", None, ctx)
    assert ctx.invalidated is True


def test_call_declare_resource_usage_rejects_missing_method():
    @custom_op.register_op_impl(op_type="ExecuteOnlyOp")
    class ExecuteOnlyOp:
        def execute(self, first: Tensor) -> None:
            pass

    _create_holder("report-5", "ExecuteOnlyOp")
    ctx = _FakeResourceUsageContext()

    with pytest.raises(TypeError, match="does not implement declare_resource_usage"):
        bridge.call_declare_resource_usage(
            "report-5", _minimal_ir_meta("ExecuteOnlyOp"), ctx
        )


def test_validate_descriptor_checks_declare_resource_usage_signature():
    @custom_op.register_op_impl(op_type="BadSigReportOp")
    class BadSigReportOp:
        def execute(
            self,
            first: Tensor,
            maybe: Optional[Tensor],
            many: List[Tensor],
            *,
            alpha: int,
        ) -> None:
            pass

        # 缺少输出参数与 -> None 注解
        def declare_resource_usage(self, first: Tensor):
            pass

    descriptor_key = BadSigReportOp.__ge_op_impl_descriptor__.descriptor_key
    with pytest.raises(TypeError, match="declare_resource_usage"):
        bridge.validate_op_impl_descriptor(
            descriptor_key, _full_ir_meta("BadSigReportOp")
        )


def test_validate_descriptor_accepts_matching_declare_resource_usage_signature():
    @custom_op.register_op_impl(op_type="GoodSigReportOp")
    class GoodSigReportOp:
        def execute(
            self,
            first: Tensor,
            maybe: Optional[Tensor],
            many: List[Tensor],
            *,
            alpha: int,
        ) -> None:
            pass

        def declare_resource_usage(
            self,
            first: Tensor,
            maybe: Optional[Tensor],
            many: List[Tensor],
            result: Tensor,
            result_many: List[Tensor],
            *,
            alpha: int,
        ) -> None:
            pass

    descriptor_key = GoodSigReportOp.__ge_op_impl_descriptor__.descriptor_key
    assert bridge.validate_op_impl_descriptor(
        descriptor_key, _full_ir_meta("GoodSigReportOp")
    )


def test_native_module_exposes_resource_usage_context():
    native_module = getattr(importlib.import_module("ge.custom_op._native"), "_native")
    assert hasattr(native_module, "ResourceUsageContext")
    assert hasattr(native_module.ResourceUsageContext, "report_attached_stream")
    assert hasattr(native_module, "_borrow_resource_usage_context")
    # 输入/输出/属性由 bridge 组装为 schema-bound 实参，查询接口一律内部化
    for internal in (
        "_get_required_input_tensor",
        "_get_optional_input_tensor",
        "_get_dynamic_input_num",
        "_get_dynamic_input_tensor",
        "_get_required_output_tensor",
        "_get_dynamic_output_num",
        "_get_dynamic_output_tensor",
        "_get_attrs",
        "_invalidate",
    ):
        assert hasattr(native_module.ResourceUsageContext, internal)
    with pytest.raises(TypeError):
        native_module.ResourceUsageContext()


def test_resource_usage_public_stub_hides_bridge_private_readers():
    stub_text = (
        Path(custom_op.__file__)
        .with_name("_ge_custom_op_native.pyi")
        .read_text(encoding="utf-8")
    )
    assert "class ResourceUsageContext" in stub_text
    resource_stub = " ".join(
        stub_text.split("class ResourceUsageContext:", 1)[1].split()
    )
    assert (
        "def report_attached_stream(self, keys: Sequence[str]) -> None" in resource_stub
    )
    for hidden in ("def _get_attrs", "def get_attrs", "def _get_required_input_tensor"):
        assert hidden not in resource_stub
    # 公开导出面：context 类与 getter 均可从 ge.custom_op 取到
    assert "ResourceUsageContext" in custom_op.__all__
    assert "get_resource_usage_ctx" in custom_op.__all__
    assert custom_op.ResourceUsageContext is not None
    assert custom_op.get_resource_usage_ctx is not None


def test_borrow_resource_usage_context_rejects_foreign_capsule():
    """非 gert::ResourceUsageContext 的入参必须被拒绝。"""

    native_module = getattr(importlib.import_module("ge.custom_op._native"), "_native")
    borrow = native_module._borrow_resource_usage_context
    with pytest.raises((ValueError, TypeError)):
        borrow(None)


def test_reporting_empty_key_checks_native_context_lifetime_first():
    native_module = getattr(importlib.import_module("ge.custom_op._native"), "_native")
    new_capsule = ctypes.pythonapi.PyCapsule_New
    new_capsule.argtypes = (ctypes.c_void_p, ctypes.c_char_p, ctypes.c_void_p)
    new_capsule.restype = ctypes.py_object
    # 只测试失效检查：此地址不是真实的 C++ context，不能被解引用。
    placeholder = ctypes.c_byte()
    capsule_name = b"gert::ResourceUsageContext"
    capsule = new_capsule(ctypes.addressof(placeholder), capsule_name, None)
    ctx = native_module._borrow_resource_usage_context(capsule)
    ctx._invalidate()

    with pytest.raises(RuntimeError, match="Borrowed native object has expired"):
        ctx.report_attached_stream([""])
