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
#include <vector>

#include "add_custom.h"
#include "acl/acl_rt.h"
// 使用aclrtc接口需要包含的头文件
#include "acl/acl_rt_compile.h"
#include "graph/custom_op.h"

using namespace ge;
using KernelBinary = std::vector<char>;

namespace compile_utils {
graphStatus BuildRtcCompileOptionFromContext(gert::OpCompileContext *ctx, std::string &rtc_compile_option);
void DumpCompileInputTensor(gert::OpCompileContext *ctx, size_t index);
void DumpComputeNodeInfo(gert::OpCompileContext *ctx);
void DumpCompileOption(gert::OpCompileContext *ctx, const char *option_key);
void DumpPlatformInfos(gert::OpCompileContext *ctx);
std::string GetKernelSourcePath();
std::string LoadTextFromFile(const std::string &file_path);
}  // namespace compile_utils

#define CHECK_ACL(x)                                                                  \
  do {                                                                                \
    aclError __ret = x;                                                               \
    if (__ret != ACL_SUCCESS) {                                                       \
      std::cerr << __FILE__ << ":" << __LINE__ << " aclError:" << __ret << std::endl; \
      return GRAPH_FAILED;                                                            \
    }                                                                                 \
  } while (0)

namespace {
constexpr const char *kCompileOptionJitCompile = "ge.jit_compile";
constexpr int64_t kElements = 8192;
constexpr uint32_t kBlockCount = 8U;
constexpr size_t kTensorBytes = kElements * sizeof(float);

bool IsExpectedShape(const gert::Shape &shape) {
  return shape.GetDimNum() == 1U && shape.GetDim(0) == kElements;
}

bool HasExpectedDesc(const gert::Tensor *tensor) {
  return tensor != nullptr && tensor->GetDataType() == DT_FLOAT && tensor->GetOriginFormat() == FORMAT_ND &&
         tensor->GetStorageFormat() == FORMAT_ND && IsExpectedShape(tensor->GetOriginShape()) &&
         IsExpectedShape(tensor->GetStorageShape());
}

bool HasExpectedInput(const gert::Tensor *tensor) {
  return HasExpectedDesc(tensor) && tensor->GetAddr() != nullptr && tensor->GetSize() >= kTensorBytes;
}
}  // namespace

class AddCustom : public EagerExecuteOp, public CompilableOp, public PortableOp, public ShapeInferOp {
 public:
  graphStatus Execute(gert::EagerOpExecutionContext *ctx) override {
    if (kernel_binary_.empty()) {
      std::cerr << "Execute requires a compiled or deserialized kernel binary" << std::endl;
      return GRAPH_FAILED;
    }
    const auto *input_x = ctx->GetInputTensor(0);
    const auto *input_y = ctx->GetInputTensor(1);
    if (!HasExpectedInput(input_x) || !HasExpectedInput(input_y)) {
      std::cerr << "Execute requires two FP32 ND [8192] inputs with valid device buffers" << std::endl;
      return GRAPH_FAILED;
    }
    auto *output_z = ctx->MallocOutputTensor(0, input_x->GetShape(), input_x->GetFormat(), DT_FLOAT);
    if (output_z == nullptr || output_z->GetAddr() == nullptr) {
      std::cerr << "MallocOutputTensor failed" << std::endl;
      return GRAPH_FAILED;
    }
    // 从二进制数据中获取 Kernel 句柄
    aclrtBinHandle bin_handle = nullptr;
    aclrtFuncHandle func_handle = nullptr;
    aclrtBinaryLoadOption binary_load_option;
    aclrtBinaryLoadOptions binary_load_options;

    binary_load_option.type = ACL_RT_BINARY_LOAD_OPT_MAGIC;
    binary_load_option.value.magic = ACL_RT_BINARY_MAGIC_ELF_VECTOR_CORE;

    binary_load_options.numOpt = 1;
    binary_load_options.options = &binary_load_option;

    CHECK_ACL(aclrtBinaryLoadFromData(kernel_binary_.data(), kernel_binary_.size(), &binary_load_options, &bin_handle));
    std::cout << __FILE__ << ":" << __LINE__ << " binary loaded successfully, size: " << kernel_binary_.size()
              << std::endl;

    CHECK_ACL(aclrtBinaryGetFunction(bin_handle, "add_custom", &func_handle));
    std::cout << __FILE__ << ":" << __LINE__ << " function add_custom obtained successfully" << std::endl;

    // 拼装 args
    struct __attribute__((packed)) {
      const void *arg0 __attribute__((aligned(8)));
      const void *arg1 __attribute__((aligned(8)));
      void *arg2 __attribute__((aligned(8)));
    } args = {input_x->GetAddr(), input_y->GetAddr(), output_z->GetAddr()};

    CHECK_ACL(aclrtLaunchKernelWithHostArgs(func_handle, kBlockCount, ctx->GetStream(), nullptr, &args, sizeof(args),
                                            nullptr, 0));
    std::cout << __FILE__ << ":" << __LINE__ << " kernel launched successfully with block_num: " << kBlockCount
              << std::endl;
    return GRAPH_SUCCESS;
  }
  graphStatus Compile(gert::OpCompileContext *ctx) override {
    if (ctx == nullptr) {
      std::cerr << __FILE__ << ":" << __LINE__ << " Compile context is null" << std::endl;
      return GRAPH_FAILED;
    }
    compile_utils::DumpCompileOption(ctx, kCompileOptionJitCompile);
    compile_utils::DumpComputeNodeInfo(ctx);
    compile_utils::DumpPlatformInfos(ctx);
    compile_utils::DumpCompileInputTensor(ctx, 0U);
    compile_utils::DumpCompileInputTensor(ctx, 1U);
    if (!HasExpectedDesc(ctx->GetInputTensor(0U)) || !HasExpectedDesc(ctx->GetInputTensor(1U))) {
      std::cerr << "Compile requires two FP32 ND [8192] inputs" << std::endl;
      return GRAPH_FAILED;
    }
    const auto source_path = compile_utils::GetKernelSourcePath();
    const auto source = compile_utils::LoadTextFromFile(source_path);
    if (source.empty()) {
      std::cerr << __FILE__ << ":" << __LINE__ << " failed to load kernel source from: " << source_path << std::endl;
      return GRAPH_FAILED;
    }
    std::cout << __FILE__ << ":" << __LINE__ << " Compile started" << std::endl;
    std::string rtc_compile_option;
    const auto build_option_ret = compile_utils::BuildRtcCompileOptionFromContext(ctx, rtc_compile_option);
    if (build_option_ret != GRAPH_SUCCESS) {
      std::cerr << __FILE__ << ":" << __LINE__ << " failed to build rtc compile option, ret: " << build_option_ret
                << std::endl;
      return build_option_ret;
    }
    aclrtcProg prog = nullptr;
    CHECK_ACL(aclrtcCreateProg(&prog, source.c_str(), "add_custom", 0, nullptr, nullptr));
    std::cout << __FILE__ << ":" << __LINE__ << " aclrtcCreateProg succeeded" << std::endl;

    // aclrtc流程，结合 OpCompileContext 中的平台信息组装毕昇编译器选项，再调用aclrtcCompileProg进行编译
    const char *options[] = {
        rtc_compile_option.c_str(),
    };
    const int numOptions = sizeof(options) / sizeof(options[0]);
    const auto compile_status = aclrtcCompileProg(prog, numOptions, options);
    if (compile_status != ACL_SUCCESS) {
      aclrtcDestroyProg(&prog);
      CHECK_ACL(compile_status);
    }
    std::cout << __FILE__ << ":" << __LINE__ << " aclrtcCompileProg succeeded" << std::endl;

    // aclrtc流程，获取Device侧二进制内容和大小
    size_t binary_size = 0U;
    const auto size_status = aclrtcGetBinDataSize(prog, &binary_size);
    if (size_status != ACL_SUCCESS || binary_size == 0U) {
      aclrtcDestroyProg(&prog);
      std::cerr << "aclrtcGetBinDataSize returned " << size_status << ", binary size: " << binary_size << std::endl;
      return GRAPH_FAILED;
    }
    KernelBinary binary(binary_size);
    const auto binary_status = aclrtcGetBinData(prog, binary.data());
    aclrtcDestroyProg(&prog);
    CHECK_ACL(binary_status);
    kernel_binary_.swap(binary);
    std::cout << __FILE__ << ":" << __LINE__ << " binary data size: " << kernel_binary_.size() << std::endl;
    std::cout << __FILE__ << ":" << __LINE__ << " Compile completed successfully" << std::endl;
    return GRAPH_SUCCESS;
  };

  graphStatus Serialize(std::vector<uint8_t> &buffer) override {
    if (kernel_binary_.empty()) {
      std::cerr << "Cannot serialize an empty kernel binary" << std::endl;
      return GRAPH_FAILED;
    }
    buffer.assign(kernel_binary_.begin(), kernel_binary_.end());
    std::cout << __FILE__ << ":" << __LINE__ << " Serialize completed, buffer size: " << buffer.size() << std::endl;
    return GRAPH_SUCCESS;
  }

  graphStatus Deserialize(const std::vector<uint8_t> &buffer) override {
    if (buffer.empty()) {
      std::cerr << "Cannot deserialize an empty kernel binary" << std::endl;
      return GRAPH_FAILED;
    }
    kernel_binary_.assign(buffer.begin(), buffer.end());
    std::cout << __FILE__ << ":" << __LINE__ << " Deserialize completed, binary size: " << kernel_binary_.size()
              << std::endl;
    return GRAPH_SUCCESS;
  }

  graphStatus InferShape(gert::InferShapeContext *ctx) override {
    const gert::Shape *x1_shape = ctx->GetInputShape(0);
    gert::Shape *y1_shape = ctx->GetOutputShape(0);
    *y1_shape = *x1_shape;
    return GRAPH_SUCCESS;
  }

  graphStatus InferDataType(gert::InferDataTypeContext *ctx) override {
    const auto inputDataType = ctx->GetInputDataType(0);
    ctx->SetOutputDataType(0, inputDataType);
    return GRAPH_SUCCESS;
  }

 private:
  KernelBinary kernel_binary_;
};

REG_AUTO_MAPPING_OP(AddCustom);
