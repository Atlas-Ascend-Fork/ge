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

#include <sstream>

namespace gert {
namespace om2 {
namespace {
class CacheableResolveFuncHandleCodeBuilder final : public KernelCodeBuilder {
 public:
  CacheableResolveFuncHandleCodeBuilder(size_t slot_id, uint32_t bin_chain, uint32_t key_chain, uint32_t name_chain,
                                        uint32_t flag_chain, uint32_t out_chain, bool kernel_name_is_const)
      : slot_id_(slot_id),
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

  ge::graphStatus GenerateKernelCode(const std::string &symbol, std::string &code) const override {
    std::ostringstream out;
    out << "  aclError " << symbol << "() {\n    if (ResolveCachedFuncHandle(func_handle_cache_[" << slot_id_
        << "U], chains_[" << bin_chain_ << "U], chains_[" << key_chain_ << "U], chains_[" << name_chain_
        << "U], chains_[" << flag_chain_ << "U], chains_[" << out_chain_ << "U], "
        << (kernel_name_is_const_ ? "true" : "false")
        << ") != kOk) {\n      return kFailed;\n    }\n    return kOk;\n  }\n";
    code = out.str();
    return ge::GRAPH_SUCCESS;
  }

 private:
  const size_t slot_id_;
  const uint32_t bin_chain_;
  const uint32_t key_chain_;
  const uint32_t name_chain_;
  const uint32_t flag_chain_;
  const uint32_t out_chain_;
  const bool kernel_name_is_const_;
};
}  // namespace

std::shared_ptr<KernelCodeBuilder> CreateCacheableResolveFuncHandleCodeBuilder(size_t slot_id, uint32_t bin_chain,
                                                                               uint32_t key_chain, uint32_t name_chain,
                                                                               uint32_t flag_chain, uint32_t out_chain,
                                                                               bool kernel_name_is_const) {
  return std::make_shared<CacheableResolveFuncHandleCodeBuilder>(slot_id, bin_chain, key_chain, name_chain, flag_chain,
                                                                 out_chain, kernel_name_is_const);
}
}  // namespace om2
}  // namespace gert
