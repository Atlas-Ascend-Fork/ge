/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

#include "add_custom_ir.h"
#include "acl/acl_rt.h"
// 使用aclrtc接口需要包含的头文件
#include "acl/acl_rt_compile.h"
#include "graph/custom_op.h"

using namespace ge;
using KernelBinary = std::vector<uint8_t>;

namespace compile_utils {
graphStatus BuildRtcCompileOptionFromContext(gert::OpCompileContext *ctx, std::string &rtc_compile_option);
std::string GetKernelSourcePath();
std::string LoadTextFromFile(const std::string &file_path);
}  // namespace compile_utils

namespace {
constexpr const char *kKernelName = "add_custom";
constexpr int64_t kElementCount = 8192;
constexpr uint32_t kBlockDim = 8;

bool IsAddShape(const gert::Shape &shape) {
  return shape.GetDimNum() == 1U && shape.GetDim(0U) == kElementCount;
}

bool IsAddTensor(const gert::Tensor *tensor) {
  return tensor != nullptr && tensor->GetDataType() == DT_FLOAT && tensor->GetOriginFormat() == FORMAT_ND &&
         tensor->GetStorageFormat() == FORMAT_ND && IsAddShape(tensor->GetOriginShape()) &&
         IsAddShape(tensor->GetStorageShape());
}
}  // namespace

class AnnotatedAddCustom : public CompilableOp, public ShapeInferOp, public AnnotatedArgsOp {
 public:
  graphStatus DeclareLaunchArgs(gert::AnnotatedArgsContext &ctx) override {
    const auto *input_x = ctx.GetInputTensor(0U);
    const auto *input_y = ctx.GetInputTensor(1U);
    const auto *output_z = ctx.GetOutputTensor(0U);
    if (device_elf_.empty() || !IsAddTensor(input_x) || !IsAddTensor(input_y) || !IsAddTensor(output_z)) {
      std::cerr << "AnnotatedAddCustom requires a compiled kernel and float32 ND [8192] tensors" << std::endl;
      return GRAPH_FAILED;
    }

    gert::AnnotatedKernelArgs args(gert::InputAddr{0U, input_x->GetAddr()}, gert::InputAddr{1U, input_y->GetAddr()},
                                   gert::OutputAddr{0U, output_z->GetAddr()});
    gert::AnnotatedKernelLaunchInfo launch_info;
    launch_info.kernel_name = kKernelName;
    launch_info.kernel_bin = device_elf_.data();
    launch_info.kernel_bin_size = device_elf_.size();
    launch_info.block_dim = kBlockDim;
    return ctx.AddLaunch(launch_info, std::move(args));
  }

  graphStatus Compile(gert::OpCompileContext *ctx) override {
    if (ctx == nullptr) {
      std::cerr << __FILE__ << ":" << __LINE__ << " Compile context is null" << std::endl;
      return GRAPH_FAILED;
    }
    if (!IsAddTensor(ctx->GetInputTensor(0U)) || !IsAddTensor(ctx->GetInputTensor(1U))) {
      std::cerr << "AnnotatedAddCustom expects two float32 ND [8192] inputs" << std::endl;
      return GRAPH_FAILED;
    }
    const auto source_path = compile_utils::GetKernelSourcePath();
    const auto source = compile_utils::LoadTextFromFile(source_path);
    if (source.empty()) {
      std::cerr << __FILE__ << ":" << __LINE__ << " failed to load kernel source from: " << source_path << std::endl;
      return GRAPH_FAILED;
    }
    std::string rtc_compile_option;
    const auto build_option_ret = compile_utils::BuildRtcCompileOptionFromContext(ctx, rtc_compile_option);
    if (build_option_ret != GRAPH_SUCCESS) {
      std::cerr << __FILE__ << ":" << __LINE__ << " failed to build rtc compile option, ret: " << build_option_ret
                << std::endl;
      return build_option_ret;
    }
    aclrtcProg prog = nullptr;
    aclError ret = aclrtcCreateProg(&prog, source.c_str(), kKernelName, 0, nullptr, nullptr);
    if (ret != ACL_SUCCESS) {
      std::cerr << __FILE__ << ":" << __LINE__ << " aclrtcCreateProg failed, aclError: " << ret << std::endl;
      return GRAPH_FAILED;
    }

    // aclrtc流程，结合 OpCompileContext 中的平台信息组装毕昇编译器选项，再调用aclrtcCompileProg进行编译
    const char *options[] = {rtc_compile_option.c_str()};
    ret = aclrtcCompileProg(prog, 1, options);
    if (ret != ACL_SUCCESS) {
      std::cerr << __FILE__ << ":" << __LINE__ << " aclrtcCompileProg failed, aclError: " << ret << std::endl;
      aclrtcDestroyProg(&prog);
      return GRAPH_FAILED;
    }

    // aclrtc流程，获取Device侧二进制内容和大小
    size_t binDataSizeRet;
    ret = aclrtcGetBinDataSize(prog, &binDataSizeRet);
    if (ret != ACL_SUCCESS) {
      std::cerr << __FILE__ << ":" << __LINE__ << " aclrtcGetBinDataSize failed, aclError: " << ret << std::endl;
      aclrtcDestroyProg(&prog);
      return GRAPH_FAILED;
    }
    KernelBinary device_elf(binDataSizeRet);
    ret = aclrtcGetBinData(prog, reinterpret_cast<char *>(device_elf.data()));
    if (ret != ACL_SUCCESS) {
      std::cerr << __FILE__ << ":" << __LINE__ << " aclrtcGetBinData failed, aclError: " << ret << std::endl;
      aclrtcDestroyProg(&prog);
      return GRAPH_FAILED;
    }
    device_elf_ = std::move(device_elf);
    aclrtcDestroyProg(&prog);
    return GRAPH_SUCCESS;
  }

  graphStatus InferShape(gert::InferShapeContext *ctx) override {
    const gert::Shape *x1_shape = ctx->GetInputShape(0);
    const gert::Shape *x2_shape = ctx->GetInputShape(1U);
    gert::Shape *y1_shape = ctx->GetOutputShape(0);
    if (x1_shape == nullptr || x2_shape == nullptr || y1_shape == nullptr || !IsAddShape(*x1_shape) ||
        !IsAddShape(*x2_shape)) {
      std::cerr << "AnnotatedAddCustom expects both input shapes to be [8192]" << std::endl;
      return GRAPH_FAILED;
    }
    *y1_shape = *x1_shape;
    return GRAPH_SUCCESS;
  }

  graphStatus InferDataType(gert::InferDataTypeContext *ctx) override {
    return ctx->SetOutputDataType(0U, ctx->GetInputDataType(0U));
  }

 private:
  KernelBinary device_elf_;
};

REG_AUTO_MAPPING_OP(AnnotatedAddCustom);
