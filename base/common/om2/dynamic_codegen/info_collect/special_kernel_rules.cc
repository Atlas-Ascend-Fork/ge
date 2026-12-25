/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "special_kernel_rules.h"

#include <cstddef>
#include <limits>
#include <string_view>

#include "securec.h"
#include "chain_normalizer.h"
#include "exe_graph/lowering/exe_graph_attrs.h"
#include "graph/buffer.h"
#include "graph/fast_graph/fast_node.h"
#include "graph/utils/attr_utils.h"

namespace gert {
namespace om2 {
namespace {
template <typename Binding>
struct PortRule {
  std::string_view kernel_type;
  size_t port;
  Binding binding;
};

constexpr PortRule<SpecialFeedBinding> kFeedRules[] = {
    {"SplitRtStreams", 0U, {ChainBindingKind::kStream, ChainBindingPhase::kLoad}},
    {"GetSpaceRegistry", 0U, {ChainBindingKind::kModelDesc, ChainBindingPhase::kLoad}},
    {"GetSpaceRegistries", 0U, {ChainBindingKind::kModelDesc, ChainBindingPhase::kLoad}},
    {"GetFileConstantWeightDir", 0U, {ChainBindingKind::kModelDesc, ChainBindingPhase::kLoad}},
    {"SplitVariable", 0U, {ChainBindingKind::kRtSession, ChainBindingPhase::kLoad}},
    {"GetSessionId", 0U, {ChainBindingKind::kRtSession, ChainBindingPhase::kLoad}},
    {"GetOrCreateWeightMem", 1U, {ChainBindingKind::kOuterWeightMem, ChainBindingPhase::kLoad}},
    {"SelectL1Allocator", 1U, {ChainBindingKind::kExternalAllocator, ChainBindingPhase::kLoad}},
    {"FxGetExternalAllocators", 0U, {ChainBindingKind::kExternalAllocator, ChainBindingPhase::kLoad}},
    {"CreateNotifies", 0U, {ChainBindingKind::kNotifies, ChainBindingPhase::kRun}},
};

constexpr PortRule<ChainBindingKind> kConstResourceRules[] = {
    {"FindInferShapeFunc", 1U, ChainBindingKind::kSpaceRegistry},
    {"FindInferShapeRangeFunc", 1U, ChainBindingKind::kSpaceRegistry},
    {"FindTilingFunc", 1U, ChainBindingKind::kSpaceRegistry},
    {"TilingParse", 3U, ChainBindingKind::kSpaceRegistry},
    {"FindOpExeFunc", 1U, ChainBindingKind::kSpaceRegistry},
    {"FindOpExe2PhaseFunc", 1U, ChainBindingKind::kSpaceRegistry},
    {"DavinciModelCreate", 16U, ChainBindingKind::kCustomOpRegistry},
    {"FindCustomOp", 1U, ChainBindingKind::kCustomOpRegistry},
    {"FindHostCpuCustomOp", 1U, ChainBindingKind::kCustomOpRegistry},
    {"FindHostCpuFusedCustomOp", 1U, ChainBindingKind::kCustomOpRegistry},
    {"FindCustomShapeInferOp", 1U, ChainBindingKind::kCustomOpRegistry},
    {"SinkFFTSAICoreNodeBin", 0U, ChainBindingKind::kBinary},
    {"SinkMixDyNodeBin", 0U, ChainBindingKind::kBinary},
    {"SinkFFTSStaManualNodeBin", 3U, ChainBindingKind::kBinary},
    {"SinkNodeBinWithHandle", 0U, ChainBindingKind::kBinary},
    {"SinkNodeBinWithoutHandle", 0U, ChainBindingKind::kBinary},
};

// Fixed object ports from the RT2 kernel ABI. Scalar and byte ports use the default path.
constexpr PortRule<ConstObjectKind> kConstObjectRules[] = {
    {"AicpuLaunchCCKernel", 0U, ConstObjectKind::kProcessPointer},
    {"AicpuLaunchCCKernel", 4U, ConstObjectKind::kProcessPointer},
    {"AicpuLaunchCCKernel", 5U, ConstObjectKind::kProcessPointer},
    {"AicpuLaunchTfKernel", 0U, ConstObjectKind::kProcessPointer},
    {"AicpuLaunchTfKernel", 2U, ConstObjectKind::kProcessPointer},
    {"AllocModelOutTensor", 2U, ConstObjectKind::kTensor},
    {"AppendCoreTypeToPlatform", 0U, ConstObjectKind::kProcessPointer},
    {"AppendCoreTypeToPlatform", 4U, ConstObjectKind::kProcessPointer},
    {"BuildDualStageAclnnOpFwkData", 0U, ConstObjectKind::kProcessPointer},
    {"BuildDualStageAclnnOpFwkData", 1U, ConstObjectKind::kProcessPointer},
    {"BuildDualStageAclnnOpFwkData", 2U, ConstObjectKind::kProcessPointer},
    {"BuildDualStageAclnnOpFwkData", 3U, ConstObjectKind::kProcessPointer},
    {"BuildSingleStageAclnnOpFwkData", 0U, ConstObjectKind::kProcessPointer},
    {"BuildRefTensor", 0U, ConstObjectKind::kStorageShape},
    {"BuildRefTensor", 1U, ConstObjectKind::kTensorData},
    {"BuildTensor", 0U, ConstObjectKind::kStorageShape},
    {"BuildTensor", 1U, ConstObjectKind::kTensorData},
    {"CalcDeviceCopySizes", 0U, ConstObjectKind::kTensorData},
    {"CalcDeviceCopySizes", 3U, ConstObjectKind::kStorageShape},
    {"CalcTensorSizeFromShape", 1U, ConstObjectKind::kShape},
    {"CalcTensorSizeFromStorage", 1U, ConstObjectKind::kStorageShape},
    {"CalcUnalignedTensorSizeFromStorage", 1U, ConstObjectKind::kStorageShape},
    {"CompatibleInferShape", 0U, ConstObjectKind::kProcessPointer},
    {"CompatibleInferShape", 1U, ConstObjectKind::kProcessPointer},
    {"CompatibleInferShapeRange", 0U, ConstObjectKind::kProcessPointer},
    {"CompatibleInferShapeRange", 1U, ConstObjectKind::kProcessPointer},
    {"CompatibleTiling", 3U, ConstObjectKind::kProcessPointer},
    {"CompatibleTilingLegacy", 3U, ConstObjectKind::kProcessPointer},
    {"CompatibleTilingParse", 0U, ConstObjectKind::kProcessPointer},
    {"CompatibleTilingParse", 4U, ConstObjectKind::kProcessPointer},
    {"CopyD2D", 0U, ConstObjectKind::kTensorData},
    {"CopyD2D", 1U, ConstObjectKind::kTensorData},
    {"CopyD2H", 0U, ConstObjectKind::kTensorData},
    {"CopyFlowLaunch", 2U, ConstObjectKind::kProcessPointer},
    {"CalcCopyFlowAllocSizes", 1U, ConstObjectKind::kProcessPointer},
    {"PrepareCopyFlowResult", 2U, ConstObjectKind::kProcessPointer},
    {"PrepareCopyFlowResult", 3U, ConstObjectKind::kProcessPointer},
    {"LaunchCopyFlowH2D", 2U, ConstObjectKind::kProcessPointer},
    {"CopyTensorDataH2H", 0U, ConstObjectKind::kTensorData},
    {"CopyTensorDataH2H", 1U, ConstObjectKind::kStorageShape},
    {"CreateMemAssigner", 0U, ConstObjectKind::kTensorData},
    {"DavinciModelCreate", 0U, ConstObjectKind::kProcessPointer},
    {"DavinciModelCreate", 2U, ConstObjectKind::kTensorData},
    {"DavinciModelCreate", 3U, ConstObjectKind::kProcessPointer},
    {"DavinciModelCreate", 5U, ConstObjectKind::kProcessPointer},
    {"DavinciModelCreate", 10U, ConstObjectKind::kTensorData},
    {"DavinciModelCreate", 13U, ConstObjectKind::kTensorData},
    {"DavinciModelExecute", 0U, ConstObjectKind::kProcessPointer},
    {"DavinciModelGetRunAddress", 0U, ConstObjectKind::kProcessPointer},
    {"DavinciModelUpdateWorkspaces", 0U, ConstObjectKind::kProcessPointer},
    {"EnsureTensorAtOutMemory", 0U, ConstObjectKind::kStorageShape},
    {"EnsureTensorAtOutMemory", 1U, ConstObjectKind::kTensorData},
    {"EnsureTensorAtOutMemory", 4U, ConstObjectKind::kTensor},
    {"FallibleCompatibleTiling", 3U, ConstObjectKind::kProcessPointer},
    {"FreeBatchHbm", 0U, ConstObjectKind::kProcessPointer},
    {"FreeBatchHbmHoldAddr", 0U, ConstObjectKind::kProcessPointer},
    {"FreeMemory", 0U, ConstObjectKind::kTensorData},
    {"FreeMemoryHoldAddr", 0U, ConstObjectKind::kTensorData},
    {"FreeTensorMemory", 0U, ConstObjectKind::kTensor},
    {"GenCondForWhile", 0U, ConstObjectKind::kTensorData},
    {"GenCondForWhile", 1U, ConstObjectKind::kStorageShape},
    {"GenIndexForCase", 0U, ConstObjectKind::kTensor},
    {"GenIndexForIf", 0U, ConstObjectKind::kTensor},
    {"GetExtInfoAddrFromArgs", 0U, ConstObjectKind::kProcessPointer},
    {"LaunchH2DCopy", 0U, ConstObjectKind::kTensorData},
    {"LaunchH2DCopy", 2U, ConstObjectKind::kTensorData},
    {"PrepareCacheableTilingFwkData", 0U, ConstObjectKind::kProcessPointer},
    {"PrepareCacheableTilingFwkData", 1U, ConstObjectKind::kProcessPointer},
    {"PrepareTilingFwkData", 0U, ConstObjectKind::kProcessPointer},
    {"PrepareTilingFwkData", 1U, ConstObjectKind::kProcessPointer},
    {"RankKernel", 0U, ConstObjectKind::kShape},
    {"SetOutputShape", 0U, ConstObjectKind::kTensorData},
    {"ShareH2DCopyResult", 0U, ConstObjectKind::kTensorData},
    {"ShareH2DCopyResult", 2U, ConstObjectKind::kTensorData},
    {"SinkWeightData", 0U, ConstObjectKind::kTensorData},
    {"SinkWeightData", 1U, ConstObjectKind::kTensorData},
    {"SizeKernel", 0U, ConstObjectKind::kShape},
    {"SplitConstTensor", 0U, ConstObjectKind::kTensor},
    {"SplitDataTensor", 0U, ConstObjectKind::kTensor},
    {"SplitVariable", 0U, ConstObjectKind::kProcessPointer},
    {"SymbolTilingParse", 0U, ConstObjectKind::kProcessPointer},
    {"SymbolTilingParse", 1U, ConstObjectKind::kProcessPointer},
    {"TilingParse", 1U, ConstObjectKind::kProcessPointer},
    {"UpdateAicpuIoAddr", 0U, ConstObjectKind::kProcessPointer},
    {"UpdateExtShape", 0U, ConstObjectKind::kProcessPointer},
};

template <typename Binding, size_t N>
const Binding *FindPortRule(const PortRule<Binding> (&rules)[N], std::string_view kernel_type, size_t port) {
  for (const auto &rule : rules) {
    if ((rule.kernel_type == kernel_type) && (rule.port == port)) {
      return &rule.binding;
    }
  }
  return nullptr;
}

struct LaunchLayout {
  std::string_view kernel_type;
  size_t prefix;
  size_t tail;
  bool atomic;
  bool v2;
};
constexpr LaunchLayout kLaunchLayouts[] = {
    {"LaunchKernelWithFlag", 11U, 0U, false, false},
    {"LaunchKernelWithHandle", 13U, 0U, false, false},
    {"LaunchMixKernelWithFlag", 11U, 4U, false, false},
    {"LaunchMixKernelWithHandle", 13U, 4U, false, false},
    {"AtomicLaunchKernelWithFlag", 12U, 1U, true, false},
    {"AtomicLaunchKernelWithHandle", 13U, 1U, true, false},
    {"LaunchKernelV2", 12U, 0U, false, true},
    {"LaunchMixKernelV2", 12U, 4U, false, true},
    {"AtomicLaunchKernelV2", 13U, 1U, true, true},
};

const LaunchLayout *FindLaunchLayout(std::string_view type) {
  for (const auto &layout : kLaunchLayouts) {
    if (layout.kernel_type == type) {
      return &layout;
    }
  }
  return nullptr;
}

ConstObjectKind GetLaunchObjectKind(const LaunchLayout &layout, size_t port, size_t count, size_t io_count) {
  using Kind = ConstObjectKind;
  const size_t address = layout.v2 ? 3U : 4U;
  const size_t workspace = layout.v2 ? 2U : 3U;
  constexpr size_t kRtArg = 9U;
  const size_t handle = layout.v2 ? 11U : 1U;
  if (port == address) {
    return Kind::kTensorData;
  }
  if ((layout.kernel_type == "AtomicLaunchKernelV2") && (port == workspace) && (count >= layout.prefix + layout.tail)) {
    return Kind::kTensorDataVector;
  }
  if ((port == workspace) || (port == kRtArg) || (port == handle) || (layout.atomic && port + 1U == count)) {
    return Kind::kProcessPointer;
  }
  if ((port < layout.prefix) || (count < layout.prefix + layout.tail) || (port >= count - layout.tail)) {
    return Kind::kNone;
  }
  if (layout.atomic) {
    return Kind::kTensorData;
  }
  if (io_count <= (count - layout.prefix - layout.tail) / 2U) {
    const auto slot = port - layout.prefix;
    if (slot >= io_count * 2U) {
      return Kind::kNone;
    }
    return slot < io_count ? Kind::kTensorData : Kind::kStorageShape;
  }
  return Kind::kLaunchIo;
}

struct ConstRestoreRule {
  std::string_view kernel_type;
  uint32_t port;
  BuiltinConstRestorer restorer;
};
constexpr uint32_t kLastConstInput = std::numeric_limits<uint32_t>::max();
constexpr ConstRestoreRule kConstRestoreRules[] = {
    {"DavinciModelCreate", 0U, BuiltinConstRestorer::kDavinciModel},
    {"AssignWeightMemory", 0U, BuiltinConstRestorer::kWeightOffset},
    {"AicpuHostExecFunc", kLastConstInput, BuiltinConstRestorer::kAicpuHostFunction},
};
}  // namespace

BuiltinConstRestorer FindBuiltinConstRestorer(std::string_view kernel_type, size_t input_count, size_t &port) {
  for (const auto &rule : kConstRestoreRules) {
    if (rule.kernel_type == kernel_type) {
      port = (rule.port == kLastConstInput && input_count != 0U) ? input_count - 1U : rule.port;
      return rule.restorer;
    }
  }
  return BuiltinConstRestorer::kNone;
}

const SpecialFeedBinding *FindSpecialFeedBinding(std::string_view kernel_type, size_t port) {
  return FindPortRule(kFeedRules, kernel_type, port);
}

ChainBindingKind FindConstResourceBinding(std::string_view kernel_type, size_t port) {
  // The static auto layouts end each repeated group with the binary payload.
  if ((kernel_type == "SinkFFTSStaAutoNodeBin" && port >= 4U && (port - 4U) % 4U == 0U) ||
      (kernel_type == "SinkMixStaticNodeBin" && port >= 6U && (port - 6U) % 5U == 0U)) {
    return ChainBindingKind::kBinary;
  }
  const auto *binding = FindPortRule(kConstResourceRules, kernel_type, port);
  return binding == nullptr ? ChainBindingKind::kNone : *binding;
}

ConstObjectKind FindBuiltinConstObjectKind(std::string_view type, size_t port, size_t input_count, size_t output_count,
                                           bool symbolic) {
  using Kind = ConstObjectKind;
  if (port >= input_count) {
    return Kind::kNone;
  }
  const auto *fixed = FindPortRule(kConstObjectRules, type, port);
  if (fixed != nullptr) {
    return *fixed;
  }
  if (const auto *layout = FindLaunchLayout(type)) {
    return GetLaunchObjectKind(*layout, port, input_count, std::numeric_limits<size_t>::max());
  }
  const size_t from_end = input_count - port;
  if (type == "InferShape") {
    if (from_end == 1U || (symbolic && from_end == 2U)) {
      return Kind::kProcessPointer;
    }
    if (symbolic) {
      return port != 0U && from_end > 3U ? Kind::kTensor : Kind::kNone;
    }
    return Kind::kStorageShape;
  }
  if (type == "InferShapeRange") {
    return from_end == 1U ? Kind::kProcessPointer : Kind::kNone;
  }
  if (type == "Tiling" || type == "FallibleTiling" || type == "CacheableTiling" || type == "CacheableFallibleTiling") {
    if (symbolic && type == "CacheableTiling") {
      if (from_end == 5U || from_end == 4U) {
        return Kind::kProcessPointer;  // cache key function and framework data
      }
      return port != 0U && from_end > 6U ? Kind::kTensor : Kind::kNone;
    }
    if (from_end == 5U || from_end == 4U) {
      return Kind::kProcessPointer;
    }
    return from_end > 6U ? Kind::kStorageShape : Kind::kNone;
  }
  if (type == "TilingLegacy" || type == "TilingAppendDfxInfo") {
    const size_t tail = type == "TilingLegacy" ? 3U : 7U;
    if (from_end > tail) {
      return Kind::kStorageShape;
    }
    return (type == "TilingLegacy" ? from_end < tail : from_end == tail) ? Kind::kProcessPointer : Kind::kNone;
  }
  if (type == "CompatibleTiling" || type == "FallibleCompatibleTiling" || type == "CompatibleTilingLegacy") {
    return port >= 4U ? Kind::kStorageShape : (port == 0U || port == 3U ? Kind::kProcessPointer : Kind::kNone);
  }
  if (type == "AicpuHostExecFunc") {
    return from_end == 1U ? Kind::kNone : (port < (input_count - 1U) / 2U ? Kind::kStorageShape : Kind::kTensorData);
  }
  if (type == "ExecuteCustomOp" || type == "ExecuteCustomOpWithInferShape") {
    const size_t templates = type == "ExecuteCustomOpWithInferShape" && output_count >= 3U ? output_count - 3U : 0U;
    constexpr size_t kDeviceFrameworkInputs = 9U;
    if (from_end <= templates || from_end - templates > kDeviceFrameworkInputs) {
      return Kind::kTensor;
    }
    // The tail is allocator, stream, executor, attached streams, graph ID, node ID and three core counts.
    return (from_end - templates == 7U || from_end - templates == 6U) ? Kind::kProcessPointer : Kind::kNone;
  }
  if (type == "ExecuteHostCustomOp" || type == "ExecuteHostCustomOpAndSplit" ||
      type == "ExecuteHostCustomOpWithInferShape") {
    const size_t templates = type == "ExecuteHostCustomOpWithInferShape" ? output_count : 0U;
    if (from_end <= templates || from_end - templates > 2U) {
      return Kind::kTensor;
    }
    return from_end - templates == 1U ? Kind::kProcessPointer : Kind::kNone;
  }
  if (type == "ExecuteOpPrepare" || type == "ExecuteOpLaunch" || type == "ExecuteOpFunc") {
    const size_t tail = type == "ExecuteOpPrepare" ? 3U : 5U;
    if (from_end > tail) {
      return Kind::kTensor;
    }
    if (type == "ExecuteOpPrepare") {
      return from_end == 2U ? Kind::kProcessPointer : Kind::kNone;
    }
    return (type == "ExecuteOpLaunch" ? (from_end == 1U || from_end == 4U || from_end == 5U)
                                      : (from_end == 1U || from_end == 2U))
               ? Kind::kProcessPointer
               : Kind::kNone;
  }

  struct RepeatedPorts {
    std::string_view kernel_type;
    size_t prefix;
    size_t stride;
    size_t offset;
    Kind kind;
  };
  constexpr RepeatedPorts kRepeatedPorts[] = {
      {"CopyFlowLaunch", 5U, 4U, 0U, Kind::kTensorData},
      {"CopyFlowLaunch", 5U, 4U, 2U, Kind::kStorageShape},
      {"CalcCopyFlowAllocSizes", 2U, 4U, 0U, Kind::kTensorData},
      {"CalcCopyFlowAllocSizes", 2U, 4U, 2U, Kind::kStorageShape},
      {"PrepareCopyFlowResult", 4U, 4U, 0U, Kind::kTensorData},
      {"PrepareCopyFlowResult", 4U, 4U, 2U, Kind::kStorageShape},
      {"LaunchCopyFlowH2D", 3U, 4U, 0U, Kind::kTensorData},
      {"LaunchCopyFlowH2D", 3U, 4U, 2U, Kind::kStorageShape},
      {"MakeSureTensorAtDevice", 2U, 4U, 0U, Kind::kTensorData},
      {"MakeSureTensorAtDevice", 2U, 4U, 2U, Kind::kStorageShape},
      {"CopyH2D", 2U, 4U, 0U, Kind::kTensorData},
      {"CopyH2D", 2U, 4U, 2U, Kind::kStorageShape},
      {"MakeSureTensorAtHost", 2U, 2U, 0U, Kind::kTensorData},
      {"MakeSureTensorAtHostWithoutSync", 2U, 2U, 0U, Kind::kTensorData},
      {"DavinciModelExecute", 4U, 1U, 0U, Kind::kTensorData},
      {"DavinciModelUpdateWorkspaces", 2U, 2U, 1U, Kind::kTensorData},
      {"DavinciModelFinalizer", 0U, 1U, 0U, Kind::kProcessPointer},
      {"CompatibleInferShape", 2U, 1U, 0U, Kind::kStorageShape},
      {"CreateTensorRangesAndShapeRanges", 0U, 1U, 0U, Kind::kTensor},
      {"BuildShapeTensorData", 0U, 1U, 0U, Kind::kStorageShape},
      {"GatherShapesKernel", 0U, 1U, 0U, Kind::kStorageShape},
      {"CheckOutputShapesEmpty", 0U, 1U, 0U, Kind::kStorageShape},
      {"UpdateExtShape", 4U, 1U, 0U, Kind::kStorageShape},
      {"UpdateAicpuIoAddr", 1U, 1U, 0U, Kind::kTensorData},
      {"CheckPcieThrough", 0U, 1U, 0U, Kind::kTensorData},
      {"IdentityShape", 0U, 1U, 0U, Kind::kStorageShape},
      {"IdentityAddr", 0U, 1U, 0U, Kind::kTensorData},
      {"FreeMemHbm", 0U, 1U, 0U, Kind::kTensorData},
      {"FreeMemHbmHoldAddr", 0U, 1U, 0U, Kind::kTensorData},
  };
  for (const auto &rule : kRepeatedPorts) {
    if ((rule.kernel_type == type) && (port >= rule.prefix) && ((port - rule.prefix) % rule.stride == rule.offset)) {
      return rule.kind;
    }
  }
  if (type == "IdentityShapeAndAddr") {
    return port < input_count / 2U ? Kind::kStorageShape : Kind::kTensorData;
  }
  if (type == "GetSymbolTilingCacheKey") {
    return from_end == 2U ? Kind::kProcessPointer : (port != 0U && from_end > 2U ? Kind::kTensor : Kind::kNone);
  }
  return Kind::kNone;
}

void ClassifyBuiltinConstInputs(const ge::FastNode &node, const ChainNormalizer &normalizer,
                                const std::vector<uint32_t> &inputs, KernelProgramInfo &info) {
  const std::string_view type(node.GetTypePtr());
  const auto *layout = FindLaunchLayout(type);
  size_t io_count = std::numeric_limits<size_t>::max();
  constexpr size_t kIoCountPort = 6U;
  if (layout != nullptr && inputs.size() > kIoCountPort) {
    const auto *producer = normalizer.FindConstProducer(inputs[kIoCountPort]);
    ge::Buffer bytes;
    if ((producer != nullptr) && ge::AttrUtils::GetZeroCopyBytes(producer->GetOpDescBarePtr(), kConstValue, bytes) &&
        (bytes.size() == sizeof(io_count))) {
      (void)memcpy_s(&io_count, sizeof(io_count), bytes.data(), sizeof(io_count));
    }
  }
  bool symbolic = false;
  if (type == "InferShape" || type == "CacheableTiling") {
    (void)ge::AttrUtils::GetBool(node.GetOpDescBarePtr(), type == "InferShape" ? kSymbolInferShape : kSymbolTiling,
                                 symbolic);
  }
  for (size_t port = 0U; port < inputs.size(); ++port) {
    if (normalizer.FindConstProducer(inputs[port]) == nullptr) {
      continue;
    }
    const auto kind = layout != nullptr
                          ? GetLaunchObjectKind(*layout, port, inputs.size(), io_count)
                          : FindBuiltinConstObjectKind(type, port, inputs.size(), node.GetDataOutNum(), symbolic);
    if (kind != ConstObjectKind::kNone) {
      info.const_object_inputs.resize(inputs.size(), ConstObjectKind::kNone);
      info.const_object_inputs[port] = kind;
    }
  }
}

}  // namespace om2
}  // namespace gert
