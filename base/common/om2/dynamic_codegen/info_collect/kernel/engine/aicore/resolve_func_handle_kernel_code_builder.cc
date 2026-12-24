/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "resolve_func_handle_kernel_code_builder.h"

namespace gert {
namespace om2 {
namespace {
const KernelSourceRequirement kResolveRequirements[] = {
    RequireModelAsset("runtime/kernel/om2_dyn_resolve_func_handle.h"),
};

class CacheableResolveFuncHandleCodeBuilder final : public KernelCodeBuilder {
 public:
  CacheableResolveFuncHandleCodeBuilder(uint32_t cache_chain, uint32_t bin_chain, uint32_t key_chain,
                                        uint32_t name_chain, uint32_t flag_chain, uint32_t out_chain,
                                        bool kernel_name_is_const)
      : cache_chain_(cache_chain),
        bin_chain_(bin_chain),
        key_chain_(key_chain),
        name_chain_(name_chain),
        flag_chain_(flag_chain),
        out_chain_(out_chain),
        kernel_name_is_const_(kernel_name_is_const) {}

  KernelImplType GetImplType() const override {
    return KernelImplType::kCodegenImpl;
  }

  ge::graphStatus Collect(const KernelCollectContext &, KernelProgramInfo &) override {
    // Created only after collection by CacheableFuncHandlePass.
    return ge::GRAPH_PARAM_INVALID;
  }

  ge::graphStatus DescribeKernel(CodegenKernelDesc &desc) const override {
    desc = {};
    desc.helper = kResolveHelper;
    desc.chains = {bin_chain_, key_chain_, name_chain_, flag_chain_, out_chain_, cache_chain_};
    desc.const_args = {kernel_name_is_const_};
    desc.requirements = Require(kResolveRequirements);
    return IsValidKernelDesc(desc) ? ge::GRAPH_SUCCESS : ge::GRAPH_PARAM_INVALID;
  }

 private:
  const uint32_t cache_chain_;
  const uint32_t bin_chain_;
  const uint32_t key_chain_;
  const uint32_t name_chain_;
  const uint32_t flag_chain_;
  const uint32_t out_chain_;
  const bool kernel_name_is_const_;
};
}  // namespace

std::shared_ptr<KernelCodeBuilder> CreateCacheableResolveFuncHandleCodeBuilder(uint32_t cache_chain, uint32_t bin_chain,
                                                                               uint32_t key_chain, uint32_t name_chain,
                                                                               uint32_t flag_chain, uint32_t out_chain,
                                                                               bool kernel_name_is_const) {
  return std::make_shared<CacheableResolveFuncHandleCodeBuilder>(cache_chain, bin_chain, key_chain, name_chain,
                                                                 flag_chain, out_chain, kernel_name_is_const);
}
}  // namespace om2
}  // namespace gert
