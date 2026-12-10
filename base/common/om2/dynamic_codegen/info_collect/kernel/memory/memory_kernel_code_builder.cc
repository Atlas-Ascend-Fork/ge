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
std::string ChainRef(uint32_t index) {
  return "chains_[" + std::to_string(index) + "U]";
}

class MemoryCodeBuilder final : public KernelCodeBuilder {
 public:
  MemoryCodeBuilder(std::string run_call, std::string creator_call)
      : run_call_(std::move(run_call)), creator_call_(std::move(creator_call)) {}

  KernelImplType GetImplType() const override {
    return run_call_.empty() ? KernelImplType::kEmptyImpl : KernelImplType::kCodegenImpl;
  }

  ge::graphStatus Collect(const KernelCollectContext &, KernelProgramInfo &) override {
    // MemoryFastPathPass binds this builder after collection.
    return ge::GRAPH_PARAM_INVALID;
  }

  ge::graphStatus GenerateKernelCode(const std::string &symbol, std::string &code) const override {
    code = "  aclError " + symbol + "() {\n    if (" + run_call_ +
           " != kOk) {\n      return kFailed;\n    }\n    return kOk;\n  }\n";
    return ge::GRAPH_SUCCESS;
  }

  ge::graphStatus GenerateOutputsCreatorCode(std::string &code) const override {
    code = creator_call_;
    return creator_call_.empty() ? ge::GRAPH_PARAM_INVALID : ge::GRAPH_SUCCESS;
  }

 private:
  const std::string run_call_;
  const std::string creator_call_;
};
}  // namespace

std::shared_ptr<KernelCodeBuilder> CreateEmptyBatchHbmOutputCodeBuilder(uint32_t addrs) {
  return std::make_shared<MemoryCodeBuilder>("", "InitEmptyBatchHbmOutput(" + ChainRef(addrs) + ")");
}

std::shared_ptr<KernelCodeBuilder> CreateAllocBatchHbmCodeBuilder(uint32_t alloc, uint32_t sizes, uint32_t addrs) {
  return std::make_shared<MemoryCodeBuilder>(
      "AllocLightweightBatchHbm(" + ChainRef(alloc) + ", " + ChainRef(sizes) + ", " + ChainRef(addrs) + ")",
      "InitLightweightBatchHbmOutput(" + ChainRef(addrs) + ")");
}

std::shared_ptr<KernelCodeBuilder> CreateFreeBatchHbmCodeBuilder(uint32_t addrs) {
  return std::make_shared<MemoryCodeBuilder>("FreeLightweightBatchHbm(" + ChainRef(addrs) + ")", "");
}

std::shared_ptr<KernelCodeBuilder> CreateFreeMemoryCodeBuilder(uint32_t data) {
  return std::make_shared<MemoryCodeBuilder>("FreeLightweightMemory(" + ChainRef(data) + ")", "");
}

std::shared_ptr<KernelCodeBuilder> CreateFreeTensorMemoryCodeBuilder(uint32_t tensor) {
  return std::make_shared<MemoryCodeBuilder>("FreeLightweightTensorMemory(" + ChainRef(tensor) + ")", "");
}
}  // namespace om2
}  // namespace gert
