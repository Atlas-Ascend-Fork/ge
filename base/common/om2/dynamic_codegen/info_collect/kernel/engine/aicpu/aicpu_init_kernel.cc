/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "common/om2/dynamic_codegen/info_collect/kernel_code_builder.h"

#include "common/checker.h"
#include "common/om2/dynamic_codegen/info_collect/common_collector_utils.h"
#include "common/om2/om2_kernel_binary_utils.h"
#include "exe_graph/runtime/runtime_tensor.h"
#include "framework/common/taskdown_common.h"
#include "graph/def_types.h"
#include "graph/op_kernel_bin.h"
#include "graph/utils/attr_utils.h"
#include "graph/utils/math_util.h"
#include "graph/utils/type_utils.h"

namespace gert {
namespace om2 {
namespace {
const KernelSourceRequirement kAicpuRequirements[] = {
    RequireRuntimeAsset("runtime/kernel/om2_dyn_aicpu.h"),
    RequireRuntimeDefine("OM2_RUNTIME_AICPU"),
};

void DescribeAicpu(CodegenKernelDesc &desc, const char *helper, std::vector<uint32_t> chains,
                   bool needs_runtime = false) {
  desc = {};
  desc.helper = helper;
  desc.needs_runtime = needs_runtime;
  desc.chains = std::move(chains);
  desc.return_policy = KernelReturnPolicy::kForward;
  desc.fusable = false;
  desc.requirements = Require(kAicpuRequirements);
}

class BuildCCArgsBinHandleKernelCodeBuilder final : public KernelCodeBuilder {
 public:
  ge::graphStatus Collect(const KernelCollectContext &context, KernelProgramInfo &info) override {
    GE_ASSERT_GRAPH_SUCCESS(InitKernelProgramInfo(context, OutputCreatePolicy::kGraphBound, false, info));
    GE_ASSERT_GRAPH_SUCCESS(SetInputPortInfos(context,
                                              {{"op_desc", Om2ValueType::kGeOpDescPtr},
                                               {"node_type", Om2ValueType::kCStringPtr},
                                               {"kernel_type", Om2ValueType::kUInt32T},
                                               {"so_name", Om2ValueType::kCStringPtr}},
                                              info));
    GE_ASSERT_GRAPH_SUCCESS(SetOutputPorts(context, 2U, info));
    GE_ASSERT_TRUE(context.input_chains.size() == 4U);
    auto *const op_desc = context.input_chains[0U].GetValue<ge::OpDesc *>();
    const auto *const node_type = context.input_chains[1U].GetValue<ge::char_t *>();
    GE_ASSERT_NOTNULL(op_desc);
    GE_ASSERT_NOTNULL(node_type);
    output_chain_index_ = context.output_chain_indices[0U];
    lease_chain_index_ = context.output_chain_indices[1U];
    custom_flag_ =
        context.input_chains[2U].GetValue<uint32_t>() == static_cast<uint32_t>(ge::ccKernelType::CUST_AI_CPU);
    if (custom_flag_) {
      const auto *so_name = context.input_chains[3U].GetValue<ge::char_t *>();
      GE_ASSERT_TRUE((so_name != nullptr) && (so_name[0] != '\0'));
      const auto binary = op_desc->TryGetExtAttr(ge::OP_EXTATTR_CUSTAICPU_KERNEL, ge::OpKernelBinPtr());
      GE_ASSERT_NOTNULL(binary);
      GE_ASSERT_TRUE(binary->GetBinDataSize() > 0U);
      binary_key_ = GetKernelBinaryKey(binary->GetBinData(), binary->GetBinDataSize());
    }
    const auto *const json_path = ge::AttrUtils::GetStr(op_desc, "ops_json_path");
    if (json_path != nullptr) {
      json_path_ = *json_path;
    }
    return ge::GRAPH_SUCCESS;
  }

  KernelImplType GetImplType() const override {
    return KernelImplType::kCodegenImpl;
  }

  std::vector<uint32_t> GetRestoreConstInputIndices() const override {
    return {0U, 1U, 2U, 3U};
  }

  ge::graphStatus DescribeKernel(CodegenKernelDesc &desc) const override {
    DescribeAicpu(desc, custom_flag_ ? "LoadCustAicpuBin" : "LoadAicpuBinFile",
                  {output_chain_index_, lease_chain_index_}, true);
    desc.const_args = {custom_flag_ ? binary_key_ : json_path_};
    return IsValidKernelDesc(desc) && (!custom_flag_ || !binary_key_.empty()) ? ge::GRAPH_SUCCESS
                                                                              : ge::GRAPH_PARAM_INVALID;
  }

 private:
  uint32_t output_chain_index_{kInvalidProgramIndex};
  uint32_t lease_chain_index_{kInvalidProgramIndex};
  bool custom_flag_{false};
  std::string json_path_;
  std::string binary_key_;
};

class BuildTfArgsBinHandleKernelCodeBuilder final : public KernelCodeBuilder {
 public:
  ge::graphStatus Collect(const KernelCollectContext &context, KernelProgramInfo &info) override {
    GE_ASSERT_GRAPH_SUCCESS(InitKernelProgramInfo(context, OutputCreatePolicy::kGraphBound, false, info));
    GE_ASSERT_GRAPH_SUCCESS(SetInputPortInfos(
        context, {{"op_desc", Om2ValueType::kGeOpDescPtr}, {"node_type", Om2ValueType::kCStringPtr}}, info));
    GE_ASSERT_GRAPH_SUCCESS(SetOutputPorts(context, 1U, info));
    GE_ASSERT_TRUE((context.input_chains.size() == 2U) && (context.output_chain_indices.size() == 1U));
    auto *const op_desc = context.input_chains[0U].GetValue<ge::OpDesc *>();
    const auto *const node_type = context.input_chains[1U].GetValue<ge::char_t *>();
    GE_ASSERT_NOTNULL(op_desc);
    GE_ASSERT_NOTNULL(node_type);
    output_chain_index_ = context.output_chain_indices[0U];
    const auto *const json_path = ge::AttrUtils::GetStr(op_desc, "ops_json_path");
    if (json_path != nullptr) {
      json_path_ = *json_path;
    }
    return ge::GRAPH_SUCCESS;
  }

  KernelImplType GetImplType() const override {
    return KernelImplType::kCodegenImpl;
  }

  std::vector<uint32_t> GetRestoreConstInputIndices() const override {
    return {0U, 1U};
  }

  ge::graphStatus DescribeKernel(CodegenKernelDesc &desc) const override {
    DescribeAicpu(desc, "LoadAicpuBinFile", {output_chain_index_}, true);
    desc.const_args = {json_path_};
    return IsValidKernelDesc(desc) ? ge::GRAPH_SUCCESS : ge::GRAPH_PARAM_INVALID;
  }

 private:
  uint32_t output_chain_index_{kInvalidProgramIndex};
  std::string json_path_;
};

class ReleaseCustAicpuBinHandleKernelCodeBuilder final : public KernelCodeBuilder {
 public:
  ge::graphStatus Collect(const KernelCollectContext &context, KernelProgramInfo &info) override {
    GE_ASSERT_GRAPH_SUCCESS(InitKernelProgramInfo(context, OutputCreatePolicy::kGraphBound, false, info));
    GE_ASSERT_GRAPH_SUCCESS(SetInputPortInfos(context, {{"bin_resource", Om2ValueType::kVoidPtr}}, info));
    GE_ASSERT_GRAPH_SUCCESS(SetOutputPorts(context, 0U, info));
    lease_chain_index_ = context.input_chain_indices[0U];
    return ge::GRAPH_SUCCESS;
  }

  KernelImplType GetImplType() const override {
    return KernelImplType::kCodegenImpl;
  }

  ge::graphStatus DescribeKernel(CodegenKernelDesc &desc) const override {
    DescribeAicpu(desc, "ReleaseCustAicpuBin", {lease_chain_index_});
    return IsValidKernelDesc(desc) ? ge::GRAPH_SUCCESS : ge::GRAPH_PARAM_INVALID;
  }

 private:
  uint32_t lease_chain_index_{kInvalidProgramIndex};
};
REGISTER_KERNEL_CODE_BUILDER("BuildCCArgsBinHandle", BuildCCArgsBinHandleKernelCodeBuilder);
REGISTER_KERNEL_CODE_BUILDER("BuildTfArgsBinHandle", BuildTfArgsBinHandleKernelCodeBuilder);
REGISTER_KERNEL_CODE_BUILDER("ReleaseCustAicpuBinHandle", ReleaseCustAicpuBinHandleKernelCodeBuilder);
}  // namespace
}  // namespace om2
}  // namespace gert
