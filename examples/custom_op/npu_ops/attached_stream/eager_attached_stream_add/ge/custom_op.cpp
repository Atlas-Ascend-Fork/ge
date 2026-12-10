/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

/**
 * @file custom_op.cpp
 * @brief Eager 自定义算子辅流申请与资源申报样例
 *
 * 编译期申报辅流 key，Execute 使用同一个 key 申请框架托管的辅流，
 * 将 Add kernel 下发到辅流，并用 event 与主流同步。
 */

#include <algorithm>
#include <mutex>
#include <vector>
#include "acl/acl_rt.h"
#include "graph/custom_op.h"
#include "exe_graph/runtime/eager_op_execution_context.h"
#include "exe_graph/runtime/resource_usage_context.h"
#include "add_custom.h"
#include "add_custom_kernel.h"
#include "utils/rtc_kernel_loader.h"
#include "utils/log.h"

namespace {
constexpr size_t kInputX = 0U;
constexpr size_t kInputY = 1U;
constexpr size_t kOutputZ = 0U;
constexpr uint32_t kMaxBlocks = 65535;
constexpr const char *kKernelSourceFile = "add_custom.asc";

// 辅流复用 key：同一模型内相同 key 共享同一条物理辅流
constexpr const char *kAuxStreamKey = "eager_aux";

struct SyncEvents {
  aclrtEvent main_to_aux{nullptr};
  aclrtEvent aux_to_main{nullptr};
};

// 每次模型加载为算子节点创建独立的 event，由样例驱动在会话销毁后统一释放。
std::mutex g_sync_events_mutex;
std::vector<SyncEvents> g_sync_events;

ge::graphStatus CreateSyncEvents(SyncEvents &events) {
  constexpr uint32_t kEventFlags = ACL_EVENT_SYNC | ACL_EVENT_CAPTURE_STREAM_PROGRESS | ACL_EVENT_TIME_LINE;
  auto ret = aclrtCreateEventWithFlag(&events.main_to_aux, kEventFlags);
  if (ret != ACL_SUCCESS) {
    LOG_ERROR("aclrtCreateEventWithFlag(ev_in) failed, ret=", ret);
    return ge::GRAPH_FAILED;
  }
  ret = aclrtCreateEventWithFlag(&events.aux_to_main, kEventFlags);
  if (ret != ACL_SUCCESS) {
    LOG_ERROR("aclrtCreateEventWithFlag(ev_out) failed, ret=", ret);
    if (aclrtDestroyEvent(events.main_to_aux) != ACL_SUCCESS) {
      LOG_ERROR("aclrtDestroyEvent(ev_in) failed");
    }
    return ge::GRAPH_FAILED;
  }
  const std::lock_guard<std::mutex> lock(g_sync_events_mutex);
  g_sync_events.push_back(events);
  return ge::GRAPH_SUCCESS;
}

struct __attribute__((packed)) AddArgs {
  const void *x_ptr __attribute__((aligned(8)));
  const void *y_ptr __attribute__((aligned(8)));
  void *z_ptr __attribute__((aligned(8)));
};

RtcKernelLoader g_kernel_loader;

ge::graphStatus LoadKernel() {
  return g_kernel_loader.Load(kAddCustomKernelName, kKernelSourceFile);
}

uint32_t CalcNumBlocks(uint32_t n_elements) {
  return std::min((n_elements + kAddCustomBlockSize - 1U) / kAddCustomBlockSize, kMaxBlocks);
}
}  // namespace

extern "C" bool ReleaseAttachedStreamAddEvents() {
  const std::lock_guard<std::mutex> lock(g_sync_events_mutex);
  bool success = true;
  for (const auto &events : g_sync_events) {
    const auto in_ret = aclrtDestroyEvent(events.main_to_aux);
    const auto out_ret = aclrtDestroyEvent(events.aux_to_main);
    if (in_ret != ACL_SUCCESS || out_ret != ACL_SUCCESS) {
      LOG_ERROR("aclrtDestroyEvent failed, ev_in ret=", in_ret, ", ev_out ret=", out_ret);
      success = false;
    }
  }
  g_sync_events.clear();
  return success;
}

namespace ge {

/**
 * @brief Eager 辅流 Add 算子
 *
 * Execute 在 V1 下沉阶段（模型加载）调用一次，之后模型重放不再进入 Execute。
 *
 * 辅流使用链路：
 *   ctx->RequestAttachedStream(key, 0U) → 返回框架托管的物理辅流（flags填0即默认建流）
 *   → aclrtLaunchKernelV2(..., 辅流) → kernel 任务下沉到辅流
 */
class EagerAttachedStreamAddOp : public EagerExecuteOp, public ShapeInferOp, public ResourceUsageReporter {
 public:
  graphStatus DeclareResourceUsage(gert::ResourceUsageContext &ctx) override {
    const auto ret = ctx.ReportAttachedStream({kAuxStreamKey});
    if (ret != GRAPH_SUCCESS) {
      LOG_ERROR("ReportAttachedStream failed, ret=", ret);
      return ret;
    }
    LOG_INFO("[ResourceUsage] DeclareResourceUsage reported key: ", kAuxStreamKey);
    return GRAPH_SUCCESS;
  }

  graphStatus Execute(gert::EagerOpExecutionContext *ctx) override {
    if (LoadKernel() != GRAPH_SUCCESS) {
      LOG_ERROR("LoadKernel failed");
      return GRAPH_FAILED;
    }

    const gert::Tensor *input_x = ctx->GetInputTensor(kInputX);
    const gert::Tensor *input_y = ctx->GetInputTensor(kInputY);
    if (input_x == nullptr || input_y == nullptr) {
      LOG_ERROR("GetInputTensor failed, x=", input_x, " y=", input_y);
      return GRAPH_FAILED;
    }

    gert::Tensor *output_z =
        ctx->MallocOutputTensor(kOutputZ, input_x->GetShape(), input_x->GetFormat(), input_x->GetDataType());
    if (output_z == nullptr) {
      LOG_ERROR("MallocOutputTensor failed");
      return GRAPH_FAILED;
    }

    // 按key申请框架托管的辅流，后续kernel下发到该辅流而非主流（无特殊流标志时flags填0）
    const gert::rtStream aux_stream = ctx->RequestAttachedStream(kAuxStreamKey, 0U);
    if (aux_stream == nullptr) {
      LOG_ERROR("RequestAttachedStream(\"", kAuxStreamKey, "\") returned nullptr");
      return GRAPH_FAILED;
    }

    // 主辅流 event 同步：辅流与主流并发启动（HEAD 绑定），执行顺序必须由算子用 event 保证
    //   主流： [输入搬运(Identity)] → record(ev_in) → wait(ev_out) → reset(ev_out) → [输出搬运]
    //   辅流： wait(ev_in) → reset(ev_in) → kernel → record(ev_out)
    // reset 与 wait 在同一条流上，为下一次模型重放重新武装 event
    const auto main_stream = static_cast<aclrtStream>(ctx->GetStream());
    SyncEvents events;
    if (CreateSyncEvents(events) != GRAPH_SUCCESS ||
        SyncMainToAux(main_stream, aux_stream, events.main_to_aux) != GRAPH_SUCCESS) {
      return GRAPH_FAILED;
    }

    // kernel 下发到辅流（而非主流 ctx->GetStream()），完成后主流等待 ev_out
    const uint32_t num_blocks = CalcNumBlocks(static_cast<uint32_t>(input_x->GetShapeSize()));
    if (LaunchAddKernel(*input_x, *input_y, *output_z, aux_stream, num_blocks) != GRAPH_SUCCESS) {
      return GRAPH_FAILED;
    }
    if (SyncAuxToMain(main_stream, aux_stream, events.aux_to_main) != GRAPH_SUCCESS) {
      return GRAPH_FAILED;
    }

    LOG_INFO("[AttachedStream] kernel launched on attached stream ", aux_stream, ", blocks=", num_blocks);
    return GRAPH_SUCCESS;
  }

  graphStatus InferShape(gert::InferShapeContext *ctx) override {
    const auto *input_shape = ctx->GetInputShape(kInputX);
    auto *output_shape = ctx->GetOutputShape(kOutputZ);
    if (input_shape == nullptr || output_shape == nullptr) {
      LOG_ERROR("InferShape failed");
      return GRAPH_FAILED;
    }
    output_shape->SetDimNum(input_shape->GetDimNum());
    for (size_t i = 0U; i < input_shape->GetDimNum(); ++i) {
      output_shape->SetDim(i, input_shape->GetDim(i));
    }
    return GRAPH_SUCCESS;
  }

  graphStatus InferDataType(gert::InferDataTypeContext *ctx) override {
    return ctx->SetOutputDataType(kOutputZ, ctx->GetInputDataType(kInputX));
  }

 private:
  // (a) 主流录制 ev_in：位于输入搬运任务之后；(b) 辅流等待 ev_in：保证 kernel 在输入搬运完成后执行；
  // (b') 辅流紧接着在同一条流上 reset ev_in：为下一次模型重放重新武装该 event
  graphStatus SyncMainToAux(aclrtStream main_stream, gert::rtStream aux_stream, aclrtEvent event) {
    aclError ret = aclrtRecordEvent(event, main_stream);
    if (ret != ACL_SUCCESS) {
      LOG_ERROR("aclrtRecordEvent(ev_in, main) failed, ret=", ret);
      return GRAPH_FAILED;
    }
    ret = aclrtStreamWaitEvent(static_cast<aclrtStream>(aux_stream), event);
    if (ret != ACL_SUCCESS) {
      LOG_ERROR("aclrtStreamWaitEvent(aux, ev_in) failed, ret=", ret);
      return GRAPH_FAILED;
    }
    ret = aclrtResetEvent(event, static_cast<aclrtStream>(aux_stream));
    if (ret != ACL_SUCCESS) {
      LOG_ERROR("aclrtResetEvent(ev_in, aux) failed, ret=", ret);
      return GRAPH_FAILED;
    }
    return GRAPH_SUCCESS;
  }

  // (c) 辅流录制 ev_out：kernel 完成后；(d) 主流等待 ev_out：保证输出搬运在 kernel 完成后执行；
  // (d') 主流紧接着在同一条流上 reset ev_out：为下一次模型重放重新武装该 event
  graphStatus SyncAuxToMain(aclrtStream main_stream, gert::rtStream aux_stream, aclrtEvent event) {
    aclError ret = aclrtRecordEvent(event, static_cast<aclrtStream>(aux_stream));
    if (ret != ACL_SUCCESS) {
      LOG_ERROR("aclrtRecordEvent(ev_out, aux) failed, ret=", ret);
      return GRAPH_FAILED;
    }
    ret = aclrtStreamWaitEvent(main_stream, event);
    if (ret != ACL_SUCCESS) {
      LOG_ERROR("aclrtStreamWaitEvent(main, ev_out) failed, ret=", ret);
      return GRAPH_FAILED;
    }
    ret = aclrtResetEvent(event, main_stream);
    if (ret != ACL_SUCCESS) {
      LOG_ERROR("aclrtResetEvent(ev_out, main) failed, ret=", ret);
      return GRAPH_FAILED;
    }
    return GRAPH_SUCCESS;
  }

  // 分配 device args 并把 add kernel 下发到辅流——注意使用辅流而非 ctx->GetStream()
  graphStatus LaunchAddKernel(const gert::Tensor &input_x, const gert::Tensor &input_y, const gert::Tensor &output_z,
                              gert::rtStream aux_stream, uint32_t num_blocks) {
    AddArgs args = {input_x.GetAddr(), input_y.GetAddr(), const_cast<void *>(output_z.GetAddr())};

    void *dev_args = nullptr;
    aclError ret = aclrtMalloc(&dev_args, sizeof(args), ACL_MEM_MALLOC_HUGE_FIRST);
    if (ret != ACL_SUCCESS) {
      LOG_ERROR("aclrtMalloc failed, error: ", ret);
      return GRAPH_FAILED;
    }
    ret = aclrtMemcpy(dev_args, sizeof(args), &args, sizeof(args), ACL_MEMCPY_HOST_TO_DEVICE);
    if (ret != ACL_SUCCESS) {
      LOG_ERROR("aclrtMemcpy failed, error: ", ret);
      aclrtFree(dev_args);
      return GRAPH_FAILED;
    }

    ret = aclrtLaunchKernelV2(g_kernel_loader.GetFuncHandle(), num_blocks, dev_args, sizeof(args), nullptr,
                              static_cast<aclrtStream>(aux_stream));
    if (ret != ACL_SUCCESS) {
      LOG_ERROR("aclrtLaunchKernelV2 on attached stream failed, error: ", ret);
      aclrtFree(dev_args);
      return GRAPH_FAILED;
    }
    return GRAPH_SUCCESS;
  }
};

REG_AUTO_MAPPING_OP(EagerAttachedStreamAddOp);

}  // namespace ge
