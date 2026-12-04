/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include "acl/acl_rt.h"
#include "add_custom.h"
#include "graph/custom_op.h"

using namespace ge;

namespace {
constexpr int32_t kBlockSize = 1024;

std::vector<char> LoadNpubin(const std::string &filePath) {
  std::ifstream file(filePath, std::ios::binary);
  if (!file) {
    return {};
  }
  file.seekg(0, std::ios::end);
  const size_t size = file.tellg();
  file.seekg(0, std::ios::beg);

  if (size == 0) {
    return {};
  }

  std::vector<char> buffer(size);
  file.read(buffer.data(), size);

  if (!file && !file.eof()) {
    return {};
  }
  return buffer;
}
const char *GetNpubinPath() {
  const char *env_path = std::getenv("TRITON_ADD_NPUBIN");
  return (env_path != nullptr && env_path[0] != '\0') ? env_path : "./add_kernel.npubin";
}

graphStatus LoadAddKernel(const std::vector<char> &bin_data, aclrtFuncHandle &func_handle) {
  if (bin_data.empty()) {
    std::cerr << "Load add kernel binary failed" << std::endl;
    return GRAPH_FAILED;
  }

  aclrtBinaryLoadOption option{};
  option.type = ACL_RT_BINARY_LOAD_OPT_MAGIC;
  option.value.magic = ACL_RT_BINARY_MAGIC_ELF_VECTOR_CORE;
  aclrtBinaryLoadOptions options{};
  options.numOpt = 1;
  options.options = &option;

  aclrtBinHandle bin_handle = nullptr;
  auto ret = aclrtBinaryLoadFromData(bin_data.data(), bin_data.size(), &options, &bin_handle);
  if (ret != ACL_SUCCESS) {
    std::cerr << "aclrtBinaryLoadFromData failed, aclError: " << ret << std::endl;
    return GRAPH_FAILED;
  }

  ret = aclrtBinaryGetFunction(bin_handle, "add_kernel", &func_handle);
  if (ret != ACL_SUCCESS) {
    std::cerr << "aclrtBinaryGetFunction failed, aclError: " << ret << std::endl;
    return GRAPH_FAILED;
  }
  return GRAPH_SUCCESS;
}

struct __attribute__((packed)) KernelArgs {
  void *sync_block_lock __attribute__((aligned(8))) = nullptr;
  void *workspace_addr __attribute__((aligned(8))) = nullptr;
  const void *x __attribute__((aligned(8))) = nullptr;
  const void *y __attribute__((aligned(8))) = nullptr;
  void *z __attribute__((aligned(8))) = nullptr;
  int32_t n_elements = 0;
  int32_t grid_x = 0;
  int32_t grid_y = 1;
  int32_t grid_z = 1;
};

struct KernelArgsWithFfts {
  void *ffts_addr = nullptr;
  KernelArgs args;
};

static_assert(sizeof(KernelArgs) == 56U);
static_assert(offsetof(KernelArgsWithFfts, args) == 8U && sizeof(KernelArgsWithFfts) == 64U);

graphStatus LaunchAddKernel(aclrtFuncHandle func_handle, aclrtStream stream, const gert::Tensor &x,
                            const gert::Tensor &y, gert::Tensor &z, int32_t block_num) {
  KernelArgsWithFfts packed_args{};
  auto &args = packed_args.args;
  args.x = x.GetAddr();
  args.y = y.GetAddr();
  args.z = z.GetAddr();
  args.n_elements = static_cast<int32_t>(x.GetShapeSize());
  args.grid_x = block_num;

  // npubin 的 FFTS 编译选项决定 kernel 的参数布局。
  // 启用 FFTS 时，首个参数是 aclrtGetHardwareSyncAddr 返回的 C2C 控制区地址，
  // 后面紧跟公共参数。禁用时直接传公共参数，否则后续参数会错位。
  // TRITON_ADD_FFTS_ADDR=0 选择无 FFTS 布局，未设置时默认传该地址。
  // 按 README 中的步骤确定编译配置，并在启动 TensorFlow 前设置该变量。
  const char *ffts_env = std::getenv("TRITON_ADD_FFTS_ADDR");
  const bool need_ffts_addr = (ffts_env == nullptr) || (ffts_env[0] != '0');
  if (need_ffts_addr && aclrtGetHardwareSyncAddr(&packed_args.ffts_addr) != ACL_ERROR_NONE) {
    std::cerr << "aclrtGetHardwareSyncAddr failed" << std::endl;
    return GRAPH_FAILED;
  }

  void *host_args = need_ffts_addr ? static_cast<void *>(&packed_args) : static_cast<void *>(&args);
  const size_t args_size = need_ffts_addr ? sizeof(packed_args) : sizeof(args);
  std::cout << "TRITON_ADD_ARGS_LAYOUT ffts_addr=" << (need_ffts_addr ? 1 : 0) << " bytes=" << args_size << std::endl;
  const auto ret = aclrtLaunchKernelWithHostArgs(func_handle, static_cast<uint32_t>(block_num), stream, nullptr,
                                                 host_args, args_size, nullptr, 0);
  if (ret != ACL_SUCCESS) {
    std::cerr << "aclrtLaunchKernelWithHostArgs failed, aclError: " << ret << std::endl;
    return GRAPH_FAILED;
  }
  return GRAPH_SUCCESS;
}
}  // namespace

class AddCustom : public EagerExecuteOp, public ShapeInferOp {
 public:
  graphStatus Execute(gert::EagerOpExecutionContext *ctx) override {
    const char *bin_path = GetNpubinPath();
    const auto bin_data = LoadNpubin(bin_path);
    aclrtFuncHandle func_handle = nullptr;
    if (LoadAddKernel(bin_data, func_handle) != GRAPH_SUCCESS) {
      return GRAPH_FAILED;
    }

    const auto *x = ctx->GetInputTensor(0U);
    const auto *y = ctx->GetInputTensor(1U);
    auto *z = ctx->MallocOutputTensor(0U, x->GetShape(), x->GetFormat(), x->GetDataType());

    const auto block_num = static_cast<int32_t>(std::ceil(static_cast<double>(x->GetShapeSize()) / kBlockSize));
    if (LaunchAddKernel(func_handle, ctx->GetStream(), *x, *y, *z, block_num) != GRAPH_SUCCESS) {
      return GRAPH_FAILED;
    }
    std::cout << "TRITON_ADD_EXECUTE_LAUNCHED=1 blocks=" << block_num << " npubin=" << bin_path << std::endl;
    return GRAPH_SUCCESS;
  }

  graphStatus InferShape(gert::InferShapeContext *ctx) override {
    const auto *input_shape = ctx->GetInputShape(0U);
    auto *output_shape = ctx->GetOutputShape(0U);
    if ((input_shape == nullptr) || (output_shape == nullptr)) {
      return GRAPH_FAILED;
    }
    *output_shape = *input_shape;
    return GRAPH_SUCCESS;
  }

  graphStatus InferDataType(gert::InferDataTypeContext *ctx) override {
    return ctx->SetOutputDataType(0U, ctx->GetInputDataType(0U));
  }
};
REG_AUTO_MAPPING_OP(AddCustom);
