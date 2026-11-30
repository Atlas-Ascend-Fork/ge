/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software; you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include <gtest/gtest.h>

#include <cstdint>
#include <new>
#include <string>

#include "graph/custom_op/cast.h"
#include "graph/custom_op_factory.h"
#include "runtime/custom_op/python_custom_op_adapter.h"
#include "runtime/custom_op/python_custom_op_bridge_c_api.h"

namespace ge {
namespace custom_op {
namespace {
// 记录 DeclareResourceUsage 是否被转发到 bridge 回调，以及收到的 holder 与 context 指针
int g_declare_resource_usage_call_count = 0;
const void *g_declare_resource_usage_holder = nullptr;
gert::ResourceUsageContext *g_declare_resource_usage_ctx = nullptr;
graphStatus g_declare_resource_usage_return_value = GRAPH_SUCCESS;

graphStatus FakeDeclareResourceUsage(const void *holder, gert::ResourceUsageContext *ctx) {
  ++g_declare_resource_usage_call_count;
  g_declare_resource_usage_holder = holder;
  g_declare_resource_usage_ctx = ctx;
  return g_declare_resource_usage_return_value;
}

// PythonCustomOpAdapterCallbacks 的最小合法组合：create/destroy + device execute
PythonCustomOpAdapterCallbacks MakeBaseCallbacks() {
  PythonCustomOpAdapterCallbacks callbacks;
  callbacks.create_impl_holder = [](const PythonCustomOpAdapterDescriptorView *) -> void * { return new int(1); };
  callbacks.destroy_impl_holder = [](void *holder) { delete static_cast<int *>(holder); };
  callbacks.execute = [](const void *, gert::EagerOpExecutionContext *) -> graphStatus { return GRAPH_SUCCESS; };
  return callbacks;
}

CustomOpCapabilityMask EagerWithResourceReporting() {
  auto capabilities = static_cast<CustomOpCapabilityMask>(CustomOpCapability::kEagerExecute);
  AddCustomOpCapability(capabilities, CustomOpCapability::kResourceReporting);
  return capabilities;
}

class PythonCustomOpResourceUsageTest : public testing::Test {
 protected:
  void SetUp() override {
    g_declare_resource_usage_call_count = 0;
    g_declare_resource_usage_holder = nullptr;
    g_declare_resource_usage_ctx = nullptr;
    g_declare_resource_usage_return_value = GRAPH_SUCCESS;
  }

  void TearDown() override {
    PythonCustomOpImplRuntimeRegistry::Clear();
  }
};

// callbacks POD 校验：置位 kResourceReporting 但回调为空必须拒绝，否则运行期才暴露空指针
TEST_F(PythonCustomOpResourceUsageTest, callbacks_reject_resource_reporting_without_callback) {
  const auto callbacks = MakeBaseCallbacks();
  EXPECT_FALSE(callbacks.IsValid(EagerWithResourceReporting()));
}

// 资源申报统计的是 Eager 运行期辅流：只申报不执行的算子其统计值永不兑现，属误用，注册期即拒绝
TEST_F(PythonCustomOpResourceUsageTest, callbacks_reject_resource_reporting_without_eager_execute) {
  auto callbacks = MakeBaseCallbacks();
  callbacks.declare_resource_usage = &FakeDeclareResourceUsage;
  callbacks.execute = nullptr;
  auto capabilities = static_cast<CustomOpCapabilityMask>(CustomOpCapability::kResourceReporting);
  EXPECT_FALSE(callbacks.IsValid(capabilities));
}

TEST_F(PythonCustomOpResourceUsageTest, callbacks_accept_resource_reporting_with_eager_execute) {
  auto callbacks = MakeBaseCallbacks();
  callbacks.declare_resource_usage = &FakeDeclareResourceUsage;
  EXPECT_TRUE(callbacks.IsValid(EagerWithResourceReporting()));
}

// 回归：既有能力组合不因新增回调而改变判定结果
TEST_F(PythonCustomOpResourceUsageTest, callbacks_keep_existing_capability_rules) {
  const auto callbacks = MakeBaseCallbacks();
  EXPECT_TRUE(callbacks.IsValid(static_cast<CustomOpCapabilityMask>(CustomOpCapability::kEagerExecute)));
  // 未支持的能力位仍然被拒绝
  auto unsupported = static_cast<CustomOpCapabilityMask>(CustomOpCapability::kEagerExecute);
  AddCustomOpCapability(unsupported, CustomOpCapability::kPortable);
  EXPECT_FALSE(callbacks.IsValid(unsupported));
  // 空能力位仍然被拒绝
  EXPECT_FALSE(callbacks.IsValid(0U));
}

// adapter 继承 ResourceUsageReporter，且 CustomOpCast 由能力位门控（未置位时返回空指针）
TEST_F(PythonCustomOpResourceUsageTest, adapter_cast_is_capability_gated) {
  PythonCustomOpAdapterDescriptor with_capability;
  with_capability.op_type = "PythonResourceUsageUt";
  with_capability.impl_descriptor_key = "ut:python_resource_usage_with";
  with_capability.capabilities = EagerWithResourceReporting();

  auto callbacks = MakeBaseCallbacks();
  callbacks.declare_resource_usage = &FakeDeclareResourceUsage;
  ASSERT_TRUE(callbacks.IsValid(with_capability.capabilities));
  ASSERT_TRUE(PythonCustomOpImplRuntimeRegistry::Register(with_capability, callbacks));

  PythonCustomOpAdapter reporter_adapter(with_capability);
  ASSERT_TRUE(reporter_adapter.IsValid());
  EXPECT_TRUE(reporter_adapter.HasCapability(CustomOpCapability::kResourceReporting));
  // 虚继承 + 能力位同时满足时 dynamic_cast 命中
  EXPECT_NE(dynamic_cast<ResourceUsageReporter *>(&reporter_adapter), nullptr);
  EXPECT_NE(CustomOpCast<ResourceUsageReporter>(&reporter_adapter), nullptr);

  PythonCustomOpAdapterDescriptor without_capability;
  without_capability.op_type = "PythonNoResourceUsageUt";
  without_capability.impl_descriptor_key = "ut:python_resource_usage_without";
  AddCustomOpCapability(without_capability.capabilities, CustomOpCapability::kEagerExecute);
  ASSERT_TRUE(PythonCustomOpImplRuntimeRegistry::Register(without_capability, MakeBaseCallbacks()));

  PythonCustomOpAdapter plain_adapter(without_capability);
  ASSERT_TRUE(plain_adapter.IsValid());
  EXPECT_FALSE(plain_adapter.HasCapability(CustomOpCapability::kResourceReporting));
  // 类型上可 cast，但能力位门控使其返回空指针，编译器据此跳过该节点
  EXPECT_NE(dynamic_cast<ResourceUsageReporter *>(&plain_adapter), nullptr);
  EXPECT_EQ(CustomOpCast<ResourceUsageReporter>(&plain_adapter), nullptr);

  PythonCustomOpImplRuntimeRegistry::Unregister(with_capability.impl_descriptor_key);
  PythonCustomOpImplRuntimeRegistry::Unregister(without_capability.impl_descriptor_key);
}

// 能力未置位时走 ReportUnsupported，且在触碰 context 之前返回，不会解引用无效视图
TEST_F(PythonCustomOpResourceUsageTest, declare_resource_usage_without_capability_fails_early) {
  PythonCustomOpAdapterDescriptor desc;
  desc.op_type = "PythonResourceUsageUnsupportedUt";
  desc.impl_descriptor_key = "ut:python_resource_usage_unsupported";
  AddCustomOpCapability(desc.capabilities, CustomOpCapability::kEagerExecute);
  ASSERT_TRUE(PythonCustomOpImplRuntimeRegistry::Register(desc, MakeBaseCallbacks()));

  PythonCustomOpAdapter adapter(desc);
  ASSERT_TRUE(adapter.IsValid());
  ASSERT_EQ(CustomOpCast<ResourceUsageReporter>(&adapter), nullptr);

  // 传一个不被解引用的视图地址即可验证早退：能力检查位于任何 context 访问与回调转发之前。
  // 不得用空指针构造引用（形成引用本身即 UB，ASan/UBSan 会报）。
  auto *reporter = dynamic_cast<ResourceUsageReporter *>(&adapter);
  ASSERT_NE(reporter, nullptr);
  alignas(gert::ResourceUsageContext) uint8_t ctx_storage[sizeof(gert::ResourceUsageContext)] = {0};
  EXPECT_EQ(reporter->DeclareResourceUsage(*reinterpret_cast<gert::ResourceUsageContext *>(ctx_storage)), GRAPH_FAILED);
  EXPECT_EQ(g_declare_resource_usage_call_count, 0);

  PythonCustomOpImplRuntimeRegistry::Unregister(desc.impl_descriptor_key);
}

// 能力置位时 DeclareResourceUsage 转发到 bridge 回调，并原样传递 holder 与 context 取址结果
TEST_F(PythonCustomOpResourceUsageTest, declare_resource_usage_forwards_to_bridge_callback) {
  PythonCustomOpAdapterDescriptor desc;
  desc.op_type = "PythonResourceUsageForwardUt";
  desc.impl_descriptor_key = "ut:python_resource_usage_forward";
  desc.capabilities = EagerWithResourceReporting();

  auto callbacks = MakeBaseCallbacks();
  callbacks.declare_resource_usage = &FakeDeclareResourceUsage;
  ASSERT_TRUE(PythonCustomOpImplRuntimeRegistry::Register(desc, callbacks));

  PythonCustomOpAdapter adapter(desc);
  ASSERT_TRUE(adapter.IsValid());
  auto *reporter = CustomOpCast<ResourceUsageReporter>(&adapter);
  ASSERT_NE(reporter, nullptr);

  // ResourceUsageContext 是零成员 standard-layout 视图类，生产路径由框架侧 PtrToPtr 从 KernelContext
  // 转换得到；此处只需要一个稳定地址来验证"引用取址后原样传给回调"，回调不解引用该视图。
  alignas(gert::ResourceUsageContext) uint8_t ctx_storage[sizeof(gert::ResourceUsageContext)] = {0};
  auto *ctx = reinterpret_cast<gert::ResourceUsageContext *>(ctx_storage);

  g_declare_resource_usage_return_value = GRAPH_SUCCESS;
  EXPECT_EQ(reporter->DeclareResourceUsage(*ctx), GRAPH_SUCCESS);
  EXPECT_EQ(g_declare_resource_usage_call_count, 1);
  EXPECT_EQ(g_declare_resource_usage_ctx, ctx);
  EXPECT_NE(g_declare_resource_usage_holder, nullptr);

  // 回调返回的错误码必须原样透传，由 ModelBuilder 的粘滞复核决定是否编译失败
  g_declare_resource_usage_return_value = GRAPH_FAILED;
  EXPECT_EQ(reporter->DeclareResourceUsage(*ctx), GRAPH_FAILED);
  EXPECT_EQ(g_declare_resource_usage_call_count, 2);

  PythonCustomOpImplRuntimeRegistry::Unregister(desc.impl_descriptor_key);
}

// bridge C ABI 版本是商发版本之间的兼容标志：v2 尚未商发，故本版本内在 callbacks 末尾新增
// declare_resource_usage 仍属 v2 世代，不递增计数。三处常量必须一致，Python 侧由 pyge 用例
// test_python_artifact_uses_bridge_abi_v2 保证，CMake 侧由构建期 manifest 写入保证。
TEST_F(PythonCustomOpResourceUsageTest, bridge_abi_version_stays_v2_within_unreleased_generation) {
  EXPECT_EQ(kPythonCustomOpBridgeAbiVersion, 2U);
}

// declare_resource_usage 字段必须位于 callbacks 末尾：在其之后不得再有其它函数指针，
// 否则"只允许末尾追加"的 ABI 演进规则被破坏。
TEST_F(PythonCustomOpResourceUsageTest, declare_resource_usage_is_last_callback_field) {
  PythonCustomOpAdapterCallbacks callbacks;
  const auto base = reinterpret_cast<uintptr_t>(&callbacks);
  const auto last = reinterpret_cast<uintptr_t>(&callbacks.declare_resource_usage);
  EXPECT_EQ(last + sizeof(callbacks.declare_resource_usage), base + sizeof(callbacks));
}
}  // namespace
}  // namespace custom_op
}  // namespace ge
