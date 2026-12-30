/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "common/om2/dynamic_codegen/multithread_schedule_desc.h"

#include <algorithm>
#include <array>
#include <set>
#include <tuple>
#include "common/checker.h"
#include "core/builder/node_types.h"
#include "core/executor/multi_thread_topological/executor/schedule/producer/producers/kernel_tags/kernel_tags.h"

namespace gert {
namespace om2 {
namespace {
using namespace ::om2::multithread;
enum class FreeKind : uint8_t { kNone, kMemory, kMemHbm, kBatchHbm };
enum KernelFlag : uint8_t {
  kCustom = 2U,
  kHostPrepare = 4U,
  kAllocHost = 8U,
  kAccessCrossStream = 16U,
  kAllocHbm = 32U,
  kAlreadyHold = 64U
};
struct KernelFact {
  FreeKind free_kind = FreeKind::kNone;
  uint8_t flags = 0U;
  bool Has(KernelFlag flag) const {
    return (flags & flag) != 0U;
  }
};

using Pair = std::pair<uint32_t, uint32_t>;
constexpr uint32_t kMissing = UINT32_MAX;

bool RejectInput(const char *reason, uint32_t index = kMissing) {
  GELOGE(ge::GRAPH_FAILED, "Invalid MT scheduling input: %s, index=%u", reason, index);
  return false;
}

template <typename T>
ArrayView<T> Borrow(const std::vector<T> &items) {
  return {items.data(), items.size()};
}
bool IsHostPrepare(const std::string &type) {
  static constexpr const char *types[] = {"CalcTensorSizeFromShape",
                                          "CalcTensorSizeFromStorage",
                                          "CalcUnalignedTensorSizeFromStorage",
                                          "CheckOutputShapesEmpty",
                                          "InferShape",
                                          "CompatibleInferShape",
                                          "InferShapeRange",
                                          "CompatibleInferShapeRange",
                                          "GatherShapesKernel",
                                          "Tiling",
                                          "CacheableTiling",
                                          "CompatibleTiling",
                                          "TilingAppendDfxInfo",
                                          "TilingAppendWorkspace",
                                          "PrepareTilingFwkData",
                                          "PrepareCacheableTilingFwkData",
                                          "GetSymbolTilingCacheKey",
                                          "AppendCoreTypeToPlatform",
                                          "ResolveKernelFuncHandle",
                                          "GenIndexForIf",
                                          "GenIndexForCase",
                                          "NoOp",
                                          "IdentityShape",
                                          "IdentityAddr",
                                          "IdentityShapeAndAddr",
                                          "BuildShapeTensorData"};
  return std::find(std::begin(types), std::end(types), type) != std::end(types);
}

void CollectBuiltinInputFact(const std::string &type, KernelFact &fact) {
  if (IsHostPrepare(type)) {
    fact.flags |= kHostPrepare;
  }
  if (IsAllocHostNode(type.c_str())) {
    fact.flags |= kAllocHost;
  }
  if (type == "AccessMemCrossStream") {
    fact.flags |= kAccessCrossStream;
  }
  if (type == "AllocMemHbm" || type == "AllocBatchHbm") {
    fact.flags |= kAllocHbm;
  }
  static const std::array<std::string, 3U> frees = {"FreeMemory", "FreeMemHbm", "FreeBatchHbm"};
  for (size_t i = 0U; i < frees.size(); ++i) {
    if (type == frees[i] || type == frees[i] + "HoldAddr") {
      fact.free_kind = static_cast<FreeKind>(i + 1U);
      if (type != frees[i]) {
        fact.flags |= kAlreadyHold;
      }
    }
  }
}

bool ClassifyInput(const KernelProgramInfo &kernel, KernelFact &fact, InputRole &role) {
  const auto &name = kernel.is_custom_kernel ? kernel.execution_node_name : kernel.kernel_type;
  const auto two = ClassifyKernelTask(name.c_str(), 2U);
  const auto three = ClassifyKernelTask(name.c_str(), 3U);
  const auto four = ClassifyKernelTask(name.c_str(), 4U);
  if (two > ExecTaskType::LAUNCH || three > ExecTaskType::LAUNCH || four > ExecTaskType::LAUNCH || four != two ||
      (two != three && (two != ExecTaskType::MEMORY || three != ExecTaskType::NORMAL))) {
    return RejectInput("unrepresentable registered role tuple");
  }
  role = two == three ? static_cast<InputRole>(static_cast<uint8_t>(two)) : InputRole::kMemoryExceptAt3;
  if (kernel.is_custom_kernel) {
    fact.flags |= kCustom;
    return true;
  }
  CollectBuiltinInputFact(kernel.kernel_type, fact);
  return true;
}

struct InputLocation {
  uint32_t root = kMissing;
  uint32_t branch = kMissing;
  uint32_t order = kMissing;
};
struct SemanticEdge {
  uint32_t predecessor;
  uint32_t successor;
  InputGroup group;
};
bool SameInputPolicy(const InputGroup &a, const InputGroup &b) {
  return std::tie(a.action, a.modes, a.source_kind, a.target_kind) ==
         std::tie(b.action, b.modes, b.source_kind, b.target_kind);
}
struct InputAnalysis {
  const ProgramBlock &program;
  MultiThreadScheduleDescStorage result;
  std::vector<KernelFact> facts;
  std::vector<InputLocation> locations;
  std::vector<Pair> producers;
  std::vector<std::vector<Pair>> local_restored;
  std::vector<std::vector<uint32_t>> incoming;
  std::vector<Pair> restored;
  std::vector<SemanticEdge> edges;
  std::array<std::vector<uint32_t>, 2U> upgrades;
  explicit InputAnalysis(const ProgramBlock &source)
      : program(source), facts(source.kernels.size()), locations(source.kernels.size()) {}
  WorkerType Role(uint32_t kernel, uint32_t mode) const {
    return InputWorkerRole(result.roles[kernel], mode == 2U);
  }
  const ProgramRegion &Root() const {
    return program.regions[program.root_region_index];
  }
  uint32_t IfIndex(uint32_t root) const {
    return result.order[root] & ~kInputControlBit;
  }
  uint32_t DispatchModes(uint32_t root) const {
    return (result.order[root] & kInputControlBit) == 0U ? 0U : result.ifs[IfIndex(root)].dispatch_modes;
  }
  void NormalizeEndpoint(uint32_t &index, InputEndpoint &kind) const {
    if (kind != InputEndpoint::kKernel && kind != InputEndpoint::kRootKernel) {
      return;
    }
    const auto &location = locations[index];
    if (location.root != kMissing && (result.order[location.root] & kInputControlBit) != 0U &&
        (location.branch == kMissing || DispatchModes(location.root) == 0U)) {
      index = location.root;
      kind = InputEndpoint::kRoot;
    }
  }
  void Edge(uint32_t source, uint32_t target, InputAction action, uint32_t modes,
            InputEndpoint source_kind = InputEndpoint::kKernel, InputEndpoint target_kind = InputEndpoint::kKernel) {
    if (modes != 0U) {
      NormalizeEndpoint(source, source_kind);
      NormalizeEndpoint(target, target_kind);
      edges.push_back({source,
                       target,
                       {0U, static_cast<uint8_t>(action), static_cast<uint8_t>(modes),
                        static_cast<uint8_t>(source_kind), static_cast<uint8_t>(target_kind)}});
    }
  }
};

bool CheckInputProgram(const InputAnalysis &ctx) {
  for (const auto &region : ctx.program.regions) {
    for (const auto &step : region.steps) {
      if (step.kind == ProgramStepKind::kWhile) {
        return RejectInput("while regions are unsupported");
      }
    }
  }
  return true;
}

void PlaceRegion(InputAnalysis &ctx, uint32_t region, uint32_t root, uint32_t branch) {
  std::vector<uint32_t> pending{region};
  while (!pending.empty()) {
    const auto index = pending.back();
    pending.pop_back();
    const auto &steps = ctx.program.regions[index].steps;
    for (uint32_t i = 0U; i < steps.size(); ++i) {
      const auto &step = steps[i];
      if (step.kind == ProgramStepKind::kKernel) {
        auto &location = ctx.locations[step.kernel_index];
        location = {root, branch, i};
        continue;
      }
      const auto condition = step.condition_region_index != kInvalidProgramIndex ? step.condition_region_index
                                                                                 : step.if_info.condition_region_index;
      if (condition != kMissing) {
        pending.push_back(condition);
      }
      for (const auto &arm : step.if_info.branches) {
        pending.push_back(arm.region_index);
      }
    }
  }
}

bool FlatRegion(const InputAnalysis &ctx, uint32_t region) {
  const auto &steps = ctx.program.regions[region].steps;
  return std::all_of(steps.begin(), steps.end(),
                     [](const ProgramStep &step) { return step.kind == ProgramStepKind::kKernel; });
}

bool AuthorizedRestoredPair(const InputAnalysis &ctx, uint32_t source, uint32_t target) {
  if (ctx.facts[source].Has(kCustom) || ctx.facts[target].Has(kCustom) || !ctx.facts[target].Has(kAlreadyHold) ||
      ctx.facts[target].free_kind == FreeKind::kNone ||
      ctx.program.kernels[target].impl_type != KernelImplType::kRunFuncImpl ||
      ctx.Role(source, 1U) != WorkerType::LAUNCH || ctx.Role(target, 1U) != WorkerType::MEMORY) {
    return false;
  }
  const auto &a = ctx.locations[source];
  const auto &b = ctx.locations[target];
  if (a.root == kMissing || b.root == kMissing || a.root > b.root ||
      (a.root == b.root && (a.branch == kMissing || a.branch != b.branch || a.order >= b.order))) {
    return false;
  }
  if (a.root != b.root && ((ctx.result.order[a.root] | ctx.result.order[b.root]) & kInputControlBit) != 0U) {
    return false;
  }
  for (const auto &output : ctx.program.kernels[source].outputs) {
    for (const auto &input : ctx.program.kernels[target].inputs) {
      if (output.chain_index == input.chain_index) {
        return false;
      }
    }
  }
  return true;
}

void IndexRestoredPairs(InputAnalysis &ctx) {
  for (const auto &edge : ctx.program.restored_launch_free_edges) {
    ctx.restored.emplace_back(edge.predecessor, edge.successor);
  }
  std::sort(ctx.restored.begin(), ctx.restored.end());
  ctx.restored.erase(std::unique(ctx.restored.begin(), ctx.restored.end()), ctx.restored.end());
  ctx.restored.erase(
      std::remove_if(ctx.restored.begin(), ctx.restored.end(),
                     [&ctx](const Pair &pair) { return !AuthorizedRestoredPair(ctx, pair.first, pair.second); }),
      ctx.restored.end());
}

bool MaySubmit(const InputAnalysis &ctx, uint32_t source, uint32_t target, uint32_t mode) {
  const Pair pair{source, target};
  return std::binary_search(ctx.restored.begin(), ctx.restored.end(), pair) &&
         ctx.Role(source, mode) == WorkerType::LAUNCH && ctx.Role(target, mode) == WorkerType::MEMORY;
}

uint32_t FindDispatchModes(const InputAnalysis &ctx, uint32_t root, const ProgramStep &step) {
  if (step.if_info.has_inner_data_control_edges) {
    return 0U;
  }
  const auto &info = ctx.result.ifs[ctx.IfIndex(root)];
  if (info.condition_region != kMissing && !FlatRegion(ctx, info.condition_region)) {
    return 0U;
  }
  for (const auto &branch : step.if_info.branches) {
    if (!FlatRegion(ctx, branch.region_index)) {
      return 0U;
    }
  }
  uint32_t mask = 0U;
  for (const uint32_t mode : {1U, 2U, 4U}) {
    bool normal = true;
    if (info.condition_region != kMissing) {
      for (const auto &condition : ctx.program.regions[info.condition_region].steps) {
        normal = normal && ctx.Role(condition.kernel_index, mode) == WorkerType::NORMAL;
      }
    }
    if (!normal) {
      continue;
    }
    for (const auto &edge : ctx.local_restored[root]) {
      if (MaySubmit(ctx, edge.first, edge.second, mode)) {
        mask |= mode;
        break;
      }
    }
  }
  return mask;
}

void IndexInputGraph(InputAnalysis &ctx) {
  const auto &steps = ctx.Root().steps;
  for (uint32_t i = 0U; i < ctx.locations.size(); ++i) {
    if (ctx.locations[i].root != kMissing && !ctx.result.ifs.empty()) {
      for (const auto &output : ctx.program.kernels[i].outputs) {
        ctx.producers.emplace_back(output.chain_index, i);
      }
    }
  }
  if (ctx.result.ifs.empty()) {
    return;
  }
  std::stable_sort(ctx.producers.begin(), ctx.producers.end(),
                   [](const Pair &a, const Pair &b) { return a.first < b.first; });
  ctx.local_restored.resize(steps.size());
  ctx.incoming.resize(ctx.program.kernels.size());
  for (const auto &edge : ctx.program.kernel_dependencies) {
    ctx.incoming[edge.successor].push_back(edge.predecessor);
  }
  for (const auto &edge : ctx.program.restored_launch_free_edges) {
    const auto root = ctx.locations[edge.predecessor].root;
    if (root != kMissing && root == ctx.locations[edge.successor].root) {
      ctx.local_restored[root].emplace_back(edge.predecessor, edge.successor);
    }
  }
}

void BuildInputOrder(InputAnalysis &ctx) {
  const auto &steps = ctx.Root().steps;
  ctx.result.root_count = static_cast<uint32_t>(steps.size());
  for (uint32_t root = 0U; root < steps.size(); ++root) {
    const auto &step = steps[root];
    if (step.kind == ProgramStepKind::kKernel) {
      auto &location = ctx.locations[step.kernel_index];
      location = {root, kMissing, 0U};
      ctx.result.order.push_back(step.kernel_index);
      continue;
    }
    const auto &info = step.if_info;
    const auto condition =
        step.condition_region_index != kInvalidProgramIndex ? step.condition_region_index : info.condition_region_index;
    ctx.result.order.push_back(kInputControlBit | static_cast<uint32_t>(ctx.result.ifs.size()));
    ctx.result.ifs.push_back({condition, info.selector_chain_index, 0U, 0U, 0U});
    if (condition != kMissing) {
      PlaceRegion(ctx, condition, root, kMissing);
    }
    for (uint32_t i = 0U; i < info.branches.size(); ++i) {
      const auto &branch = info.branches[i];
      PlaceRegion(ctx, branch.region_index, root, i);
    }
  }
  IndexInputGraph(ctx);
}

void BuildInputBranches(InputAnalysis &ctx) {
  for (uint32_t root = 0U; root < ctx.Root().steps.size(); ++root) {
    if ((ctx.result.order[root] & kInputControlBit) == 0U) {
      continue;
    }
    const auto &step = ctx.Root().steps[root];
    auto &info = ctx.result.ifs[ctx.IfIndex(root)];
    info.dispatch_modes = FindDispatchModes(ctx, root, step);
    info.alternative_begin = static_cast<uint32_t>(ctx.result.alternatives.size());
    if (info.dispatch_modes == 0U) {
      continue;
    }
    info.alternative_count = static_cast<uint32_t>(step.if_info.branches.size());
    for (const auto &branch : step.if_info.branches) {
      const auto &steps = ctx.program.regions[branch.region_index].steps;
      ctx.result.alternatives.push_back({branch.selector_value, branch.region_index,
                                         static_cast<uint32_t>(ctx.result.order.size()),
                                         static_cast<uint32_t>(steps.size())});
      for (const auto &member : steps) {
        ctx.result.order.push_back(member.kernel_index);
      }
    }
  }
}

std::pair<std::vector<Pair>::const_iterator, std::vector<Pair>::const_iterator> InputProducers(const InputAnalysis &ctx,
                                                                                               uint32_t chain) {
  const auto first = std::lower_bound(ctx.producers.begin(), ctx.producers.end(), chain,
                                      [](const Pair &item, uint32_t value) { return item.first < value; });
  const auto last = std::upper_bound(first, ctx.producers.end(), chain,
                                     [](uint32_t value, const Pair &item) { return value < item.first; });
  return {first, last};
}

bool CanHold(const InputAnalysis &ctx, uint32_t id) {
  const auto &fact = ctx.facts[id];
  return fact.free_kind != FreeKind::kNone && !fact.Has(kCustom) &&
         ctx.program.kernels[id].impl_type == KernelImplType::kRunFuncImpl;
}

bool DeviceProducers(const InputAnalysis &ctx, uint32_t free, uint32_t mode) {
  const auto &inputs = ctx.program.kernels[free].inputs;
  if (inputs.empty()) {
    return false;
  }
  for (const auto &input : inputs) {
    const auto range = InputProducers(ctx, input.chain_index);
    bool found = false;
    for (auto it = range.first; it != range.second; ++it) {
      const auto id = it->second;
      if (ctx.locations[id].root >= ctx.locations[free].root) {
        continue;
      }
      const auto &fact = ctx.facts[id];
      if (ctx.Role(id, mode) != WorkerType::MEMORY || fact.Has(kCustom) || fact.Has(kAllocHost) ||
          fact.Has(kAccessCrossStream)) {
        return false;
      }
      found = true;
    }
    if (!found) {
      return false;
    }
  }
  return true;
}

bool LocalFree(const InputAnalysis &ctx, uint32_t id, uint32_t root, uint32_t branch) {
  if (!CanHold(ctx, id) || ctx.program.kernels[id].inputs.empty()) {
    return false;
  }
  for (const auto &input : ctx.program.kernels[id].inputs) {
    const auto range = InputProducers(ctx, input.chain_index);
    bool found = false;
    for (auto it = range.first; it != range.second; ++it) {
      const auto &location = ctx.locations[it->second];
      if (location.root > root) {
        continue;
      }
      if (location.root != root || location.branch != branch) {
        return false;
      }
      found = true;
    }
    if (!found) {
      return false;
    }
  }
  return true;
}

bool DeviceOrder(const InputAnalysis &ctx, uint32_t root, uint32_t mode) {
  const auto &info = ctx.result.ifs[ctx.IfIndex(root)];
  if ((info.dispatch_modes & mode) == 0U) {
    return false;
  }
  if (info.condition_region != kMissing) {
    for (const auto &step : ctx.program.regions[info.condition_region].steps) {
      if (!ctx.facts[step.kernel_index].Has(kHostPrepare)) {
        return false;
      }
    }
  }
  for (uint32_t b = 0U; b < info.alternative_count; ++b) {
    const auto &branch = ctx.result.alternatives[info.alternative_begin + b];
    for (const auto &step : ctx.program.regions[branch.region].steps) {
      const auto id = step.kernel_index;
      const auto &fact = ctx.facts[id];
      const auto role = ctx.Role(id, mode);
      if (fact.Has(kCustom) || (role == WorkerType::NORMAL && !fact.Has(kHostPrepare)) ||
          (role == WorkerType::MEMORY && !fact.Has(kAllocHbm) && !LocalFree(ctx, id, root, b))) {
        return false;
      }
    }
  }
  return true;
}

bool CustomLane(const InputAnalysis &ctx, uint32_t root, uint32_t mode, WorkerType role) {
  const auto &info = ctx.result.ifs[ctx.IfIndex(root)];
  for (uint32_t b = 0U; b < info.alternative_count; ++b) {
    const auto &branch = ctx.result.alternatives[info.alternative_begin + b];
    for (const auto &step : ctx.program.regions[branch.region].steps) {
      if (ctx.Role(step.kernel_index, mode) == role && ctx.facts[step.kernel_index].Has(kCustom)) {
        return true;
      }
    }
  }
  return false;
}

uint32_t SubmitModes(const InputAnalysis &ctx, uint32_t source, uint32_t target) {
  if (!std::binary_search(ctx.restored.begin(), ctx.restored.end(), Pair{source, target})) {
    return 0U;
  }
  uint32_t modes = 0U;
  for (uint32_t mode : {1U, 2U, 4U}) {
    if (ctx.Role(source, mode) != WorkerType::LAUNCH || ctx.Role(target, mode) != WorkerType::MEMORY) {
      continue;
    }
    const auto root = ctx.locations[source].root;
    if (root != ctx.locations[target].root || (ctx.DispatchModes(root) & mode) != 0U) {
      modes |= mode;
    }
  }
  return modes;
}

void BuildInputDataEdges(InputAnalysis &ctx) {
  for (const auto &edge : ctx.program.kernel_dependencies) {
    const auto &a = ctx.locations[edge.predecessor];
    const auto &b = ctx.locations[edge.successor];
    uint32_t modes = kAllInputModes;
    InputEndpoint source = InputEndpoint::kKernel;
    if (a.root == b.root) {
      if (a.branch == kMissing || a.branch != b.branch) {
        continue;
      }
      modes &= ctx.DispatchModes(a.root);
    } else if ((ctx.result.order[a.root] & kInputControlBit) != 0U) {
      source = InputEndpoint::kRootKernel;
    }
    modes &= ~SubmitModes(ctx, edge.predecessor, edge.successor);
    ctx.Edge(edge.predecessor, edge.successor, InputAction::kHardWait, modes, source);
  }
  std::vector<bool> submitted(ctx.restored.size());
  for (const auto &edge : ctx.program.restored_launch_free_edges) {
    const Pair pair{edge.predecessor, edge.successor};
    const auto found = std::lower_bound(ctx.restored.begin(), ctx.restored.end(), pair);
    if (found == ctx.restored.end() || *found != pair || submitted[found - ctx.restored.begin()]) {
      continue;
    }
    submitted[found - ctx.restored.begin()] = true;
    ctx.Edge(edge.predecessor, edge.successor, InputAction::kSubmit,
             SubmitModes(ctx, edge.predecessor, edge.successor));
  }
  for (uint32_t root = 0U; root < ctx.Root().steps.size(); ++root) {
    const auto modes = ctx.DispatchModes(root);
    if (modes == 0U) {
      continue;
    }
    const auto range = InputProducers(ctx, ctx.result.ifs[ctx.IfIndex(root)].selector_chain);
    for (auto it = range.first; it != range.second; ++it) {
      if (ctx.locations[it->second].root < root) {
        ctx.Edge(it->second, root, InputAction::kHardWait, modes, InputEndpoint::kRootKernel, InputEndpoint::kRoot);
      }
    }
  }
}

bool ExplicitLaunchData(const InputAnalysis &ctx, uint32_t root, uint32_t free, uint32_t mode) {
  for (const auto predecessor : ctx.incoming[free]) {
    if (ctx.locations[predecessor].root == root && ctx.Role(predecessor, mode) == WorkerType::LAUNCH) {
      return true;
    }
  }
  return false;
}

uint32_t DeferredFreeModes(const InputAnalysis &ctx, uint32_t root, uint32_t free) {
  if (!CanHold(ctx, free)) {
    return 0U;
  }
  uint32_t modes = 0U;
  for (uint32_t mode : {2U, 4U}) {
    if ((ctx.DispatchModes(root) & mode) != 0U && ctx.Role(free, mode) == WorkerType::MEMORY &&
        !ExplicitLaunchData(ctx, root, free, mode) && DeviceProducers(ctx, free, mode) &&
        !CustomLane(ctx, root, mode, WorkerType::LAUNCH)) {
      modes |= mode;
    }
  }
  return modes;
}

uint32_t SkipControlModes(const InputAnalysis &ctx, uint32_t source, uint32_t target) {
  if ((ctx.result.order[target] & kInputControlBit) == 0U) {
    return 0U;
  }
  const auto &step = ctx.Root().steps[source];
  uint32_t modes = 0U;
  for (uint32_t mode : {2U, 4U}) {
    if (!DeviceOrder(ctx, target, mode)) {
      continue;
    }
    if (step.kind == ProgramStepKind::kKernel) {
      if (ctx.Role(step.kernel_index, mode) == WorkerType::LAUNCH && !ctx.facts[step.kernel_index].Has(kCustom)) {
        modes |= mode;
      }
    } else if ((ctx.DispatchModes(source) & mode) != 0U && !CustomLane(ctx, source, mode, WorkerType::MEMORY) &&
               !CustomLane(ctx, source, mode, WorkerType::LAUNCH)) {
      modes |= mode;
    }
  }
  return modes;
}

void BuildInputControlEdges(InputAnalysis &ctx) {
  std::set<Pair> deferred_pairs;
  for (const auto &edge : ctx.Root().step_control_dependencies) {
    const auto source = edge.predecessor_step;
    const auto target = edge.successor_step;
    const auto &a = ctx.Root().steps[source];
    const auto &b = ctx.Root().steps[target];
    const bool kernel_source = a.kind == ProgramStepKind::kKernel;
    const bool kernel_target = b.kind == ProgramStepKind::kKernel;
    const auto s = kernel_source ? a.kernel_index : source;
    const auto t = kernel_target ? b.kernel_index : target;
    const auto sk = kernel_source ? InputEndpoint::kKernel : InputEndpoint::kActiveExits;
    const auto tk = kernel_target ? InputEndpoint::kKernel : InputEndpoint::kRoot;
    const auto skip = SkipControlModes(ctx, source, target);
    const auto deferred = kernel_source || !kernel_target ? 0U : DeferredFreeModes(ctx, source, t);
    const auto submit = kernel_source && kernel_target ? SubmitModes(ctx, s, t) : 0U;
    ctx.Edge(s, t, InputAction::kHardWait, kAllInputModes & ~(skip | deferred | submit), sk, tk);
    ctx.Edge(s, t, InputAction::kSkipAt3, skip, sk, tk);
    if (deferred != 0U && deferred_pairs.emplace(s, t).second) {
      ctx.Edge(s, t, InputAction::kLaunchFreeAt3, deferred, sk, tk);
    }
    if (deferred != 0U && !ctx.facts[t].Has(kAlreadyHold)) {
      const uint32_t hold = t | (static_cast<uint32_t>(ctx.facts[t].free_kind) << 30U);
      if ((deferred & 2U) != 0U) {
        ctx.upgrades[0U].push_back(hold);
      }
      if ((deferred & 4U) != 0U) {
        ctx.upgrades[1U].push_back(hold);
      }
    }
  }
}

void PackInputEdges(InputAnalysis &ctx) {
  std::vector<SemanticEdge> ordered;
  ordered.reserve(ctx.edges.size());
  for (const auto group : {kHardInputGroup, kSubmitInputGroup}) {
    for (const auto &edge : ctx.edges) {
      if (SameInputPolicy(edge.group, group)) {
        ordered.push_back(edge);
      }
    }
    if (SameInputPolicy(group, kHardInputGroup)) {
      ctx.result.hard_count = static_cast<uint32_t>(ordered.size());
    }
  }
  ctx.result.common_edge_end = static_cast<uint32_t>(ordered.size());
  for (const auto &edge : ctx.edges) {
    if (!SameInputPolicy(edge.group, kHardInputGroup) && !SameInputPolicy(edge.group, kSubmitInputGroup)) {
      ordered.push_back(edge);
    }
  }
  bool wide = false;
  for (const auto &edge : ordered) {
    wide = wide || edge.predecessor > UINT16_MAX || edge.successor > UINT16_MAX;
  }
  ctx.result.wide_edges = wide;
  for (uint32_t i = 0U; i < ordered.size(); ++i) {
    const auto &edge = ordered[i];
    if (wide) {
      ctx.result.edges.push_back(edge.predecessor);
      ctx.result.edges.push_back(edge.successor);
    } else {
      ctx.result.edges.push_back((edge.predecessor << 16U) | edge.successor);
    }
    if (i < ctx.result.common_edge_end) {
      continue;
    }
    auto &groups = ctx.result.groups;
    if (groups.empty() || !SameInputPolicy(groups.back(), edge.group)) {
      groups.push_back(edge.group);
    }
    groups.back().edge_end = i + 1U;
  }
}

void PackInputHolds(InputAnalysis &ctx) {
  for (auto &items : ctx.upgrades) {
    std::sort(items.begin(), items.end(),
              [](uint32_t a, uint32_t b) { return (a & kInputIndexMask) < (b & kInputIndexMask); });
    items.erase(std::unique(items.begin(), items.end()), items.end());
  }
  ctx.result.hold = ctx.upgrades[0U];
  ctx.result.hold_at_three = {0U, static_cast<uint32_t>(ctx.upgrades[0U].size())};
  ctx.result.hold_after_three = {0U, static_cast<uint32_t>(ctx.upgrades[1U].size())};
  if (ctx.upgrades[0U] != ctx.upgrades[1U]) {
    ctx.result.hold_after_three.offset = static_cast<uint32_t>(ctx.result.hold.size());
    ctx.result.hold.insert(ctx.result.hold.end(), ctx.upgrades[1U].begin(), ctx.upgrades[1U].end());
  }
}

bool IdentityInputOrder(const MultiThreadScheduleDescStorage &storage, size_t kernels) {
  if (storage.root_count != kernels || storage.order.size() != kernels) {
    return false;
  }
  for (size_t i = 0U; i < kernels; ++i) {
    if (storage.order[i] != i) {
      return false;
    }
  }
  return true;
}
}  // namespace

::om2::multithread::MultiThreadScheduleDesc MultiThreadScheduleDescStorage::View(
    ::om2::multithread::MultiThreadScheduleDescControl &control) const {
  control = {Borrow(order), Borrow(ifs),     Borrow(alternatives), Borrow(groups),  Borrow(hold),
             root_count,    common_edge_end, hold_at_three,        hold_after_three};
  const bool simple =
      order.empty() && ifs.empty() && groups.empty() && hold.empty() && (root_count != 0U || roles.empty());
  return {Borrow(roles), Borrow(edges), simple ? nullptr : &control, hard_count, wide_edges};
}

ge::graphStatus BuildMultiThreadScheduleDesc(const ProgramBlock &program, MultiThreadScheduleDescStorage &output) {
  output = {};
  InputAnalysis ctx(program);
  if (!CheckInputProgram(ctx)) {
    return ge::GRAPH_FAILED;
  }
  ctx.result.roles.resize(program.kernels.size());
  for (size_t i = 0U; i < program.kernels.size(); ++i) {
    if (!ClassifyInput(program.kernels[i], ctx.facts[i], ctx.result.roles[i])) {
      return ge::GRAPH_FAILED;
    }
  }
  BuildInputOrder(ctx);
  IndexRestoredPairs(ctx);
  BuildInputBranches(ctx);
  BuildInputDataEdges(ctx);
  BuildInputControlEdges(ctx);
  PackInputEdges(ctx);
  PackInputHolds(ctx);
  if (IdentityInputOrder(ctx.result, program.kernels.size())) {
    ctx.result.order.clear();
  }
  output = std::move(ctx.result);
  return ge::GRAPH_SUCCESS;
}
}  // namespace om2
}  // namespace gert
