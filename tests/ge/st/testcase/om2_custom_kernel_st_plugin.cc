/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include <atomic>
#include <pthread.h>

#include "exe_graph/runtime/kernel_context.h"
#include "exe_graph/runtime/runtime_tensor.h"
#include "ge/ge_ir_build.h"

// Export only the FXRT-style one-context ABI. Registration is driven by the graph attributes.
extern "C" __attribute__((visibility("default"))) ge::graphStatus CreateChecksum(gert::KernelContext *ctx) {
  auto *checksum = ctx->GetOutputPointer<int64_t>(0U);
  if (checksum == nullptr) {
    return ge::GRAPH_FAILED;
  }
  *checksum = 11;
  return ge::GRAPH_SUCCESS;
}

extern "C" __attribute__((visibility("default"))) ge::graphStatus ReadBuffer(gert::KernelContext *ctx) {
  const auto *data = ctx->GetInputPointer<ge::ModelBufferData>(0U);
  const auto *empty = ctx->GetInputPointer<ge::ModelBufferData>(1U);
  auto *checksum = ctx->GetOutputPointer<int64_t>(0U);
  if (data == nullptr || data->length != 3U || !data->data || empty == nullptr || empty->length != 0U || empty->data ||
      checksum == nullptr) {
    return ge::GRAPH_FAILED;
  }
  for (size_t i = 0U; i < data->length; ++i) {
    *checksum += static_cast<int64_t>(i + 1U) * data->data.get()[i];
  }
  return ge::GRAPH_SUCCESS;
}

extern "C" __attribute__((visibility("default"))) ge::graphStatus WriteChecksum(gert::KernelContext *ctx) {
  const auto *checksum = ctx->GetInputPointer<int64_t>(0U);
  auto *tensor = ctx->MutableInputPointer<gert::Tensor>(1U);
  if (checksum == nullptr || tensor == nullptr || tensor->GetAddr() == nullptr) {
    return ge::GRAPH_FAILED;
  }
  *tensor->GetData<int64_t>() = *checksum;
  return ge::GRAPH_SUCCESS;
}

// 把模型输入 tensor 中的第一个 int64 写到输出。依赖它的 kernel 因此依赖运行期的输入，不会被移到加载阶段。
extern "C" __attribute__((visibility("default"))) ge::graphStatus ReadInput(gert::KernelContext *ctx) {
  const auto *tensor = ctx->GetInputPointer<gert::Tensor>(0U);
  auto *output = ctx->GetOutputPointer<int64_t>(0U);
  if (tensor == nullptr || tensor->GetAddr() == nullptr || output == nullptr) {
    return ge::GRAPH_FAILED;
  }
  *output = *tensor->GetData<int64_t>();
  return ge::GRAPH_SUCCESS;
}

namespace {
constexpr size_t kThreadGroupCount = 3U;  // 依次是 launch 类、memory 类和其余类别

// 同一组 kernel 首次执行时所在的线程，0 表示尚未执行；同组的 kernel 出现在不同线程上时置位。
std::atomic<unsigned long> g_first_threads[kThreadGroupCount] = {};
std::atomic<bool> g_thread_changed[kThreadGroupCount] = {};

// 把输入的 int64 原样写到输出，并记录本次执行所在的线程属于哪一组。
ge::graphStatus PassThroughOnRecordedThread(gert::KernelContext *ctx, const size_t group) {
  const unsigned long thread = static_cast<unsigned long>(pthread_self());
  unsigned long first = 0UL;
  if (!g_first_threads[group].compare_exchange_strong(first, thread) && (first != thread)) {
    g_thread_changed[group].store(true);
  }
  const auto *value = ctx->GetInputPointer<int64_t>(0U);
  auto *output = ctx->GetOutputPointer<int64_t>(0U);
  if (value == nullptr || output == nullptr) {
    return ge::GRAPH_FAILED;
  }
  *output = *value;
  return ge::GRAPH_SUCCESS;
}
}  // namespace

extern "C" __attribute__((visibility("default"))) ge::graphStatus LaunchThread(gert::KernelContext *ctx) {
  return PassThroughOnRecordedThread(ctx, 0U);
}

extern "C" __attribute__((visibility("default"))) ge::graphStatus MemoryThread(gert::KernelContext *ctx) {
  return PassThroughOnRecordedThread(ctx, 1U);
}

extern "C" __attribute__((visibility("default"))) ge::graphStatus NormalThread(gert::KernelContext *ctx) {
  return PassThroughOnRecordedThread(ctx, 2U);
}

// 下面三个函数供测试读取线程记录。
extern "C" __attribute__((visibility("default"))) unsigned long GetFirstThread(int group) {
  if (group < 0 || static_cast<size_t>(group) >= kThreadGroupCount) {
    return 0UL;
  }
  return g_first_threads[static_cast<size_t>(group)].load();
}

extern "C" __attribute__((visibility("default"))) int GetThreadChanged(int group) {
  if (group < 0 || static_cast<size_t>(group) >= kThreadGroupCount) {
    return -1;
  }
  return g_thread_changed[static_cast<size_t>(group)].load() ? 1 : 0;
}

extern "C" __attribute__((visibility("default"))) void ResetThreadRecord() {
  for (size_t group = 0U; group < kThreadGroupCount; ++group) {
    g_first_threads[group].store(0UL);
    g_thread_changed[group].store(false);
  }
}
