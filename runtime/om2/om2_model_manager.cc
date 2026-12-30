/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "om2_model_manager.h"

#include <utility>
#include <vector>

#include "common/ge_common/debug/ge_log.h"
#include "common/ge_common/ge_inner_error_codes.h"
#include "common/checker.h"
#include "graph/ge_context.h"
#include "graph/load/model_manager/model_utils.h"
#include "framework/om2/model_data/gert_model_data.h"
#include "framework/runtime/om2_model_executor.h"

namespace ge {
Om2ModelManager &Om2ModelManager::GetInstance() {
  static Om2ModelManager instance;
  return instance;
}

ge::Status Om2ModelManager::LoadModel(uint32_t model_id, const gert::GertModelData &model_data,
                                      const gert::Om2ModelLoadArg &load_arg, uint64_t session_id, void *stream) {
  const std::lock_guard<std::mutex> lock(mutex_);

  auto iter = model_map_.find(model_id);
  if (iter != model_map_.end()) {
    GELOGE(GE_GRAPH_GRAPH_ALREADY_EXIST, "[OM2] Model %u already loaded", model_id);
    return GE_GRAPH_GRAPH_ALREADY_EXIST;
  }

  auto executor = std::make_shared<gert::Om2ModelExecutor>();

  const ge::Status ret = executor->Load(model_data, load_arg, session_id, stream);
  if (ret != SUCCESS) {
    GELOGE(ret, "[OM2] Failed to load model %u, ret=%d", model_id, ret);
    return ret;
  }

  model_map_[model_id] = executor;
  GELOGI("[OM2] Load model %u success", model_id);
  return SUCCESS;
}

ge::Status Om2ModelManager::RunModel(const uint32_t model_id, void *const stream, std::vector<gert::Tensor *> &inputs,
                                     std::vector<gert::Tensor *> &outputs, const gert::Om2ModelRunArg &run_arg) {
  std::shared_ptr<gert::Om2ModelExecutor> executor;
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto iter = model_map_.find(model_id);
    if (iter == model_map_.end()) {
      GELOGE(GE_RTI_MODEL_NOT_LOADED, "[OM2] Model %u not loaded", model_id);
      return GE_RTI_MODEL_NOT_LOADED;
    }
    executor = iter->second;
  }

  if (stream == nullptr) {
    return executor->Run(inputs, outputs, run_arg);
  }
  return executor->RunAsync(stream, inputs, outputs, run_arg);
}

ge::Status Om2ModelManager::UnloadModel(uint32_t model_id) {
  std::shared_ptr<gert::Om2ModelExecutor> executor;
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto iter = model_map_.find(model_id);
    if (iter == model_map_.end()) {
      GELOGI("[OM2] Model %u not found, return SUCCESS (idempotent)", model_id);
      return SUCCESS;
    }
    executor = std::move(iter->second);
    model_map_.erase(iter);
  }
  // 析构可能触发 dump 卸载码流下发（H2D + AICPU RPC），必须在锁外进行，避免阻塞并发加载/执行。
  executor.reset();
  GELOGI("[OM2] Unload model %u success", model_id);
  return SUCCESS;
}

ge::Status Om2ModelManager::UnloadSessionModels(uint64_t session_id) {
  std::vector<std::shared_ptr<gert::Om2ModelExecutor>> executors;
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    bool device_selected = false;
    for (auto it = model_map_.begin(); it != model_map_.end();) {
      if (it->second->SessionId() != session_id) {
        ++it;
        continue;
      }
      if (!device_selected) {
        GE_CHK_STATUS_RET(ModelUtils::SetDevice(GetContext().DeviceId()), "[OM2] Set device failed during finalize.");
        device_selected = true;
      }
      executors.emplace_back(std::move(it->second));
      it = model_map_.erase(it);
    }
  }
  // 同上：锁外析构，避免 dump 卸载 RPC 阻塞并发加载/执行。
  executors.clear();
  return SUCCESS;
}

std::shared_ptr<gert::Om2ModelExecutor> Om2ModelManager::GetModelExecutor(uint32_t model_id) {
  const std::lock_guard<std::mutex> lock(mutex_);
  const auto it = model_map_.find(model_id);
  return it == model_map_.end() ? nullptr : it->second;
}

uint32_t Om2ModelManager::GenModelId() {
  return max_model_id_.fetch_add(1);
}

Status Om2ModelManager::UpdateFeatureMemoryBase(const uint32_t model_id, const uintptr_t mem_base, const size_t size) {
  const std::lock_guard<std::mutex> lock(mutex_);
  const auto iter = model_map_.find(model_id);
  if (iter == model_map_.end()) {
    return GE_RTI_MODEL_NOT_LOADED;
  }
  return iter->second->UpdateFmMemBases(mem_base, size);
}

}  // namespace ge
