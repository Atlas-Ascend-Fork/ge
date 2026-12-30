/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef GE_TESTS_OM2_PROGRAM_BODY_RECLAIM_FIXTURE_H_
#define GE_TESTS_OM2_PROGRAM_BODY_RECLAIM_FIXTURE_H_

namespace d5_fixture {
constexpr size_t kAllocationBytes = 64U;

enum ChainId : uint32_t {
  kHost,
  kExternal,
  kStreams,
  kPlacement,
  kCount,
  kStreamId,
  kBytes,
  kCreatedL1,
  kInitL1,
  kL2Vector,
  kPools,
  kInitL2,
  kInitVector,
  kMainL1,
  kMainL2,
  kData,
  kStream,
  kAlias,
  kChainCount
};
uint32_t Append(ProgramBlock &block, const char *type, std::initializer_list<uint32_t> inputs,
                std::initializer_list<uint32_t> outputs, bool creator = false) {
  KernelProgramInfo kernel;
  kernel.kernel_type = type;
  kernel.execution_node_name = type + std::string("_") + std::to_string(block.kernels.size());
  kernel.impl_type = KernelImplType::kRunFuncImpl;
  kernel.output_policy = creator ? OutputCreatePolicy::kOutputsCreator : OutputCreatePolicy::kTemporary;
  for (auto id : inputs) {
    kernel.inputs.push_back({id, Om2ValueType::kVoidPtr});
  }
  for (auto id : outputs) {
    kernel.outputs.push_back({id, Om2ValueType::kVoidPtr});
  }
  const auto index = static_cast<uint32_t>(block.kernels.size());
  block.kernels.push_back(kernel);
  if (block.regions.empty()) {
    block.regions.resize(1U);
    block.root_region_index = 0U;
  }
  ProgramStep step;
  step.kernel_index = index;
  block.regions[0U].steps.push_back(step);
  return index;
}
void InitializeD5Constants(ProgramInfo &p) {
  for (auto id : {kPlacement, kCount, kStreamId, kBytes}) {
    p.chains[id].source_kind = ChainSourceKind::kConstant;
  }
  ExecConstPacker packer;
  const auto placement = kOnDeviceHbm;
  const int64_t count = 1, stream = 0;
  const size_t bytes = kAllocationBytes;
  EXPECT_EQ(packer.Add(kPlacement, &placement, sizeof(placement), false), ge::GRAPH_SUCCESS);
  EXPECT_EQ(packer.Add(kCount, &count, sizeof(count), false), ge::GRAPH_SUCCESS);
  EXPECT_EQ(packer.Add(kStreamId, &stream, sizeof(stream), false), ge::GRAPH_SUCCESS);
  EXPECT_EQ(packer.Add(kBytes, &bytes, sizeof(bytes), false), ge::GRAPH_SUCCESS);
  EXPECT_EQ(packer.Finalize(p), ge::GRAPH_SUCCESS);
}
void AddD5InputDependencies(ProgramBlock &block, uint32_t kernel, uint32_t chain) {
  for (uint32_t before = 0U; before < kernel; ++before) {
    for (const auto &output : block.kernels[before].outputs) {
      if (chain == output.chain_index) {
        block.kernel_dependencies.push_back({before, kernel});
      }
    }
  }
}
void AddD5DataDependencies(ProgramBlock &block) {
  for (uint32_t k = 0U; k < block.kernels.size(); ++k) {
    for (const auto &input : block.kernels[k].inputs) {
      AddD5InputDependencies(block, k, input.chain_index);
    }
  }
}
ProgramInfo Program(bool alias = false) {
  auto p = LifecycleProgram();
  p.init = {};
  p.main = {};
  p.deinit = {};
  p.chains.resize(kChainCount);
  for (uint32_t i = 0U; i < kChainCount; ++i) {
    p.chains[i] = {i, ChainSourceKind::kKernelOutput};
  }
  for (auto id : {kHost, kExternal, kStreams}) {
    p.chains[id].source_kind = ChainSourceKind::kRuntimeBinding;
    p.chains[id].binding_phase = ChainBindingPhase::kLoad;
  }
  p.chains[kHost].binding_kind = ChainBindingKind::kRtSession;
  p.chains[kExternal].binding_kind = ChainBindingKind::kExternalAllocator;
  p.chains[kStreams].binding_kind = ChainBindingKind::kStream;
  InitializeD5Constants(p);
  Append(p.init, "SplitRtStreams", {kStreams, kCount}, {kStream});
  Append(p.init, "CreateL1Allocator", {kPlacement}, {kCreatedL1});
  Append(p.init, "SelectL1Allocator", {kPlacement, kExternal, kCreatedL1, kStream}, {kInitL1});
  Append(p.init, "CreateL2Allocators", {kCount, kPlacement}, {kL2Vector, kPools}, true);
  Append(p.init, "CreateInitL2Allocator", {kInitL1, kL2Vector, kStream}, {kInitL2, kInitVector}, true);
  Append(p.main, "Om2D5InstallStub", {kHost}, {});
  Append(p.main, "SplitRtStreams", {kStreams, kCount}, {kStream});
  Append(p.main, "SelectL1Allocator", {kPlacement, kExternal, kInitL1, kStream}, {kMainL1});
  Append(p.main, "SelectL2Allocator", {kStreamId, kStream, kMainL1, kL2Vector}, {kMainL2});
  if (alias) {
    auto point = program_body_fixture::PointKernel({kMainL2}, {kAlias});
    const auto index = static_cast<uint32_t>(p.main.kernels.size());
    p.main.kernels.push_back(point);
    ProgramStep step;
    step.kernel_index = index;
    p.main.regions[0U].steps.push_back(step);
  }
  Append(p.main, "AllocMemHbm", {alias ? kAlias : kMainL2, kBytes}, {kData}, true);
  const auto capture = Append(p.main, "Om2D5Capture", {kHost, kData}, {});
  const auto launch = Append(p.main, "Om2D5Launch", {kHost, kData}, {});
  const auto free = Append(p.main, "FreeMemoryHoldAddr", {kData}, {});
  const auto observe = Append(p.main, "Om2D5ObserveReclaim", {kHost, kData}, {});
  AddD5DataDependencies(p.main);
  p.main.kernel_dependencies.push_back({capture, launch});
  p.main.kernel_dependencies.push_back({capture, free});
  p.main.kernel_dependencies.push_back({launch, free});
  p.main.kernel_dependencies.push_back({free, observe});
  p.main.restored_launch_free_edges.push_back({launch, free});
  return p;
}
}  // namespace d5_fixture

class D5AllocatorProbe final : public ge::AclRuntimeStub {
 public:
  D5AllocatorProbe() : previous_(ge::AclRuntimeStub::GetInstance()), caller(std::this_thread::get_id()) {
    ge::AclRuntimeStub::Install(this);
  }
  ~D5AllocatorProbe() override {
    DrainRetired();  // Host-only fixture storage; the pool has joined before the probe is destroyed.
    ge::AclRuntimeStub::Install(previous_);
  }
  void DrainRetired() {
    for (auto *block : retired) {
      delete[] static_cast<uint8_t *>(block->GetAddr());
      delete block;
    }
    retired.clear();
  }
  void Reset(bool early, bool fail = false) {
    DrainRetired();  // Reset is called only after the preceding Run has joined all workers.
    expect_early = early;
    fail_launch = fail;
    on_worker = false;
    after_free = false;
    oom_entered = false;
    launch_done = false;
    in_reclaim = false;
    captures = 0U;
    observes = 0U;
    syncs = 0U;
    reclaim_ready = 0U;
    external_frees = 0U;
    external_reclaims = 0U;
    violations = 0U;
    l1.store(nullptr);
  }
  static bool Wait(const std::atomic<bool> &flag) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!flag.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < end) {
      std::this_thread::yield();
    }
    return flag.load(std::memory_order_acquire);
  }
  aclError aclrtSynchronizeStreamWithTimeout(aclrtStream stream, int32_t timeout) override {
    if (in_reclaim.load()) {
      if (!launch_done.load()) {
        ++violations;
        return ACL_ERROR_FAILURE;
      }
      ++syncs;
    }
    return ge::AclRuntimeStub::aclrtSynchronizeStreamWithTimeout(stream, timeout);
  }
  ge::AclRuntimeStub *previous_;
  ge::AclRuntimeStub *memory_previous{nullptr};
  std::thread::id caller;
  bool expect_early{false}, fail_launch{false}, on_worker{false};
  std::atomic<bool> after_free{false}, oom_entered{false}, launch_done{false}, in_reclaim{false};
  std::atomic<uint32_t> captures{0U}, observes{0U}, syncs{0U}, reclaim_ready{0U}, external_frees{0U}, violations{0U};
  std::atomic<ge::Allocator *> l1{nullptr};
  std::atomic<uint32_t> external_reclaims{0U};
  std::vector<ge::MemBlock *> retired;  // Only MEMORY writes while a Run is active.
};
uint32_t D5InstallStub(KernelContext *context) {
  auto &p = *context->GetInputValue<D5AllocatorProbe *>(0U);
  p.memory_previous = ge::AclRuntimeStub::GetInstance();
  ge::AclRuntimeStub::Install(&p);
  p.on_worker = std::this_thread::get_id() != p.caller;
  return ge::GRAPH_SUCCESS;
}
uint32_t D5Capture(KernelContext *context) {
  auto &p = *context->GetInputValue<D5AllocatorProbe *>(0U);
  auto *data = context->GetInputValue<GertTensorData *>(1U);
  if (data == nullptr) {
    return ge::GRAPH_FAILED;
  }
  auto *block = dynamic_cast<memory::MultiStreamMemBlock *>(data->GetGertMemBlock());
  if (block == nullptr) {
    return ge::GRAPH_FAILED;
  }
  auto *allocator = dynamic_cast<memory::SingleStreamL2Allocator *>(block->GetBirthAllocator());
  if (allocator == nullptr) {
    return ge::GRAPH_FAILED;
  }
  p.l1.store(allocator->GetL1Allocator(), std::memory_order_release);
  ++p.captures;
  return ge::GRAPH_SUCCESS;
}
uint32_t D5Launch(KernelContext *context) {
  auto &p = *context->GetInputValue<D5AllocatorProbe *>(0U);
  if (p.expect_early && p.on_worker) {
    if (!D5AllocatorProbe::Wait(p.oom_entered)) {
      ++p.violations;
      return ge::GRAPH_FAILED;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  if (!p.expect_early) {
    const auto opportunity = std::chrono::steady_clock::now() + std::chrono::milliseconds(50);
    while (p.observes.load() == 0U && p.external_frees.load() == 0U && p.violations.load() == 0U &&
           std::chrono::steady_clock::now() < opportunity) {
      std::this_thread::yield();
    }
  }
  if (p.fail_launch) {
    return ge::GRAPH_FAILED;
  }
  p.launch_done.store(true, std::memory_order_release);
  return ge::GRAPH_SUCCESS;
}
uint32_t D5Observe(KernelContext *context) {
  auto &p = *context->GetInputValue<D5AllocatorProbe *>(0U);
  const auto *data = context->GetInputValue<GertTensorData *>(1U);
  const auto restore = [&]() { ge::AclRuntimeStub::Install(p.memory_previous); };
  if (data == nullptr || data->GetGertMemBlock() != nullptr || !p.on_worker ||
      p.launch_done.load(std::memory_order_acquire) == p.expect_early) {
    ++p.violations;
    restore();
    return ge::GRAPH_FAILED;
  }
  ++p.observes;
  p.after_free.store(true, std::memory_order_release);
  auto *internal = dynamic_cast<memory::CachingMemAllocator *>(p.l1.load(std::memory_order_acquire));
  p.in_reclaim.store(true);
  p.oom_entered.store(true, std::memory_order_release);
  // Free has returned and activated this round's requirement before this later MEMORY pressure point.
  const auto ret = internal != nullptr ? internal->Synchronize() : TaskScheduler::WaitForCurrentLaunchSubmissions();
  p.in_reclaim.store(false);
  if (ret != ge::SUCCESS) {
    restore();
    return ret;  // External fixture cache stays owned until the failed pool has joined.
  }
  if (internal == nullptr) {
    if (!p.launch_done.load(std::memory_order_acquire)) {
      ++p.violations;
      restore();
      return ge::GRAPH_FAILED;
    }
    p.DrainRetired();
    ++p.external_reclaims;
  }
  ++p.reclaim_ready;
  restore();
  return ge::GRAPH_SUCCESS;
}
REGISTER_KERNEL(Om2D5InstallStub).RunFunc(D5InstallStub).ConcurrentCriticalSectionKey("memory");
REGISTER_KERNEL(Om2D5Capture).RunFunc(D5Capture);
REGISTER_KERNEL(Om2D5Launch).RunFunc(D5Launch).ConcurrentCriticalSectionKey("launch");
REGISTER_KERNEL(Om2D5ObserveReclaim).RunFunc(D5Observe).ConcurrentCriticalSectionKey("memory");

class D5ExternalAllocator final : public ge::Allocator {
 public:
  explicit D5ExternalAllocator(D5AllocatorProbe &probe) : probe_(probe) {}
  ge::MemBlock *Malloc(size_t bytes) override {
    if (bytes != d5_fixture::kAllocationBytes) {
      return nullptr;
    }
    return new ge::MemBlock(*this, new uint8_t[d5_fixture::kAllocationBytes], d5_fixture::kAllocationBytes);
  }
  void Free(ge::MemBlock *block) override {
    // Logical Free only: this fixture owns a cache and reclaims at a later MEMORY pressure point.
    // TLS here cannot include this Free's requirement, which activates only after successful return.
    probe_.retired.push_back(block);
    ++probe_.external_frees;
  }

 private:
  D5AllocatorProbe &probe_;
};

#endif  // GE_TESTS_OM2_PROGRAM_BODY_RECLAIM_FIXTURE_H_
