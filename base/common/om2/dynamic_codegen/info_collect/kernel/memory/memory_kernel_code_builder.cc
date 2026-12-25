/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "memory_kernel_code_builder.h"

#include <utility>

namespace gert {
namespace om2 {
namespace {
constexpr KernelSourceRequirement kEmptyBatchHbmRequirements[] = {
    RequireRuntimeAsset("runtime/kernel/om2_dyn_memory.h"),
    RequireRuntimeDefine("OM2_RUNTIME_GERT_TENSOR_DATA"),
};
constexpr OutputInitializerDesc kEmptyBatchHbmInitializer{"InitEmptyBatchHbmOutput",
                                                          Require(kEmptyBatchHbmRequirements), false};

constexpr OutputInitializerDesc kLightweightBatchHbmInitializer{"InitLightweightBatchHbmOutput",
                                                                Require(kEmptyBatchHbmRequirements), false};
const KernelSourceRequirement kAllocBatchRequirements[] = {
    RequireRuntimeAsset("runtime/kernel/om2_dyn_memory.h"),
    RequireRuntimeDefine("OM2_RUNTIME_ALLOC_BATCH"),
    RequireRuntimeDefine("OM2_RUNTIME_FREE_BATCH"),
    RequireRuntimeDefine("OM2_RUNTIME_GERT_TENSOR_DATA"),
};
const KernelSourceRequirement kFreeBatchRequirements[] = {
    RequireRuntimeAsset("runtime/kernel/om2_dyn_memory.h"),
    RequireRuntimeDefine("OM2_RUNTIME_FREE_BATCH"),
    RequireRuntimeDefine("OM2_RUNTIME_GERT_TENSOR_DATA"),
};
const KernelSourceRequirement kFreeMemoryRequirements[] = {
    RequireRuntimeAsset("runtime/kernel/om2_dyn_memory.h"),
    RequireRuntimeDefine("OM2_RUNTIME_FREE_MEMORY"),
    RequireRuntimeDefine("OM2_RUNTIME_GERT_TENSOR_DATA"),
};
const KernelSourceRequirement kFreeTensorRequirements[] = {
    RequireRuntimeAsset("runtime/kernel/om2_dyn_memory.h"),
    RequireRuntimeDefine("OM2_RUNTIME_FREE_TENSOR"),
};

struct MemoryOperation {
  const char *helper;
  KernelSourceRequirements requirements;
};
const MemoryOperation kAllocBatch{"AllocLightweightBatchHbm", Require(kAllocBatchRequirements)};
const MemoryOperation kFreeBatch{"FreeLightweightBatchHbm", Require(kFreeBatchRequirements)};
const MemoryOperation kFreeMemory{"FreeLightweightMemory", Require(kFreeMemoryRequirements)};
const MemoryOperation kFreeTensor{"FreeLightweightTensorMemory", Require(kFreeTensorRequirements)};

class MemoryCodeBuilder final : public KernelCodeBuilder {
 public:
  MemoryCodeBuilder(const MemoryOperation *operation, std::vector<uint32_t> chains, OutputInitSpec output = {})
      : operation_(operation), chains_(std::move(chains)), output_(output) {}
  KernelImplType GetImplType() const override {
    return operation_ == nullptr ? KernelImplType::kEmptyImpl : KernelImplType::kCodegenImpl;
  }
  ge::graphStatus Collect(const KernelCollectContext &, KernelProgramInfo &) override {
    return ge::GRAPH_PARAM_INVALID;
  }
  ge::graphStatus DescribeKernel(CodegenKernelDesc &desc) const override {
    if (operation_ == nullptr) {
      return ge::GRAPH_PARAM_INVALID;
    }
    desc = {};
    desc.helper = operation_->helper;
    desc.chains = chains_;
    desc.requirements = operation_->requirements;
    return IsValidKernelDesc(desc) ? ge::GRAPH_SUCCESS : ge::GRAPH_PARAM_INVALID;
  }

  OutputInitSpec GetOutputInitSpec() const override {
    return output_;
  }

 private:
  const MemoryOperation *operation_;
  const std::vector<uint32_t> chains_;
  const OutputInitSpec output_;
};
}  // namespace
std::shared_ptr<KernelCodeBuilder> CreateEmptyBatchHbmOutputCodeBuilder(uint32_t addrs) {
  return std::make_shared<MemoryCodeBuilder>(nullptr, std::vector<uint32_t>{},
                                             OutputInitSpec{&kEmptyBatchHbmInitializer, addrs, 0U});
}
std::shared_ptr<KernelCodeBuilder> CreateAllocBatchHbmCodeBuilder(uint32_t alloc, uint32_t sizes, uint32_t addrs) {
  return std::make_shared<MemoryCodeBuilder>(&kAllocBatch, std::vector<uint32_t>{alloc, sizes, addrs},
                                             OutputInitSpec{&kLightweightBatchHbmInitializer, addrs, 0U});
}
std::shared_ptr<KernelCodeBuilder> CreateFreeBatchHbmCodeBuilder(uint32_t addrs) {
  return std::make_shared<MemoryCodeBuilder>(&kFreeBatch, std::vector<uint32_t>{addrs});
}
std::shared_ptr<KernelCodeBuilder> CreateFreeMemoryCodeBuilder(uint32_t data) {
  return std::make_shared<MemoryCodeBuilder>(&kFreeMemory, std::vector<uint32_t>{data});
}
std::shared_ptr<KernelCodeBuilder> CreateFreeTensorMemoryCodeBuilder(uint32_t tensor) {
  return std::make_shared<MemoryCodeBuilder>(&kFreeTensor, std::vector<uint32_t>{tensor});
}
}  // namespace om2
}  // namespace gert
