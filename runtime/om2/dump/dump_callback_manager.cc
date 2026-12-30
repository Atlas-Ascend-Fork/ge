/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "framework/runtime/dump/dump_callback_manager.h"
#include "framework/runtime/dump/dump_config.h"
#include "framework/common/debug/ge_log.h"
#include <dump/adump_api.h>
#include <mutex>

namespace ge {
namespace dump {

constexpr int32_t ADUMP_SUCCESS = 0;
constexpr int32_t ADUMP_FAILED = -1;
constexpr uint32_t DUMP_MODULE_NAME = 48U;

DumpCallbackManager &DumpCallbackManager::GetInstance() {
  static DumpCallbackManager instance;
  return instance;
}

Status DumpCallbackManager::GlobalInit() {
  DumpCallbackManager &manager = GetInstance();
  if (!manager.RegisterDumpCallbacks(DUMP_MODULE_NAME)) {
    GELOGE(INTERNAL_ERROR, "[Register][DumpCallbacks] Failed to register dump callbacks");
    return INTERNAL_ERROR;
  }
  GELOGI("Dump callbacks registered successfully");
  return SUCCESS;
}

bool DumpCallbackManager::RegisterDumpCallbacks(uint32_t module_id) const {
  int32_t result = Adx::AdumpRegisterCallback(module_id, reinterpret_cast<Adx::AdumpCallback>(EnableDumpCallback),
                                              reinterpret_cast<Adx::AdumpCallback>(DisableDumpCallback));
  if (result != ADUMP_SUCCESS) {
    GELOGE(INTERNAL_ERROR, "[Register][DumpCallbacks] Register dump callbacks failed, result: %d", result);
    return false;
  }

  GELOGI("Register dump callbacks successfully for module_id: %u", module_id);
  return true;
}

bool DumpCallbackManager::IsEnableExceptionDumpBySwitch(uint64_t dumpSwitch) {
  return ((dumpSwitch & AIC_ERR_NORM_DUMP_BIT) != 0) || ((dumpSwitch & AIC_ERR_BRIEF_DUMP_BIT) != 0);
}

std::string DumpCallbackManager::BuildExceptionDumpJsonBySwitch(uint64_t dumpSwitch) {
  std::string exceptionScene;

  if ((dumpSwitch & AIC_ERR_NORM_DUMP_BIT) != 0) {
    exceptionScene = "aic_err_norm_dump";
  } else if ((dumpSwitch & AIC_ERR_BRIEF_DUMP_BIT) != 0) {
    exceptionScene = "aic_err_brief_dump";
  } else {
    return "";
  }

  nlohmann::json js;
  nlohmann::json jsDump;

  jsDump[GE_DUMP_SCENE] = exceptionScene;
  jsDump[GE_DUMP_PATH] = "";

  js[GE_DUMP] = jsDump;

  return js.dump();
}

bool DumpCallbackManager::ProcessExceptionDumpBySwitch(uint64_t dumpSwitch) {
  std::string configStr = BuildExceptionDumpJsonBySwitch(dumpSwitch);
  if (configStr.empty()) {
    GELOGE(INTERNAL_ERROR, "[Process][ExceptionDump] Failed to build exception dump config by switch");
    return false;
  }

  GELOGI("Processing exception dump by switch, config: %s", configStr.c_str());

  Status ret = HandleEnableDump(configStr.c_str(), static_cast<int32_t>(configStr.size()));
  if (ret == SUCCESS) {
    GELOGI("Enable exception dump by switch processed successfully");
    return true;
  } else {
    GELOGE(ret, "[Process][ExceptionDump] Enable exception dump by switch failed, ret=%u", ret);
    return false;
  }
}

int32_t DumpCallbackManager::EnableDumpCallback(uint64_t dumpSwitch, const char *dumpData, int32_t size) {
  GELOGI("Enable dump callback triggered, dumpSwitch=%lu, size=%d", dumpSwitch, size);
  return DumpCallbackManager::GetInstance().SetDumpConfig(dumpSwitch, dumpData, size);
}

int32_t DumpCallbackManager::DisableDumpCallback(uint64_t dumpSwitch, const char *dumpData, int32_t size) {
  (void)dumpData;
  (void)size;
  GELOGI("Disable dump callback triggered, dumpSwitch=%lu", dumpSwitch);

  const std::lock_guard<std::mutex> guard(GetInstance().lock_);
  Status ret = HandleDisableDump();
  if (ret == SUCCESS) {
    GELOGI("Disable dump callback processed successfully");
    return ADUMP_SUCCESS;
  } else {
    GELOGE(ret, "[Handle][DisableDump] Disable dump callback failed, ret=%u", ret);
    return ADUMP_FAILED;
  }
}

Status DumpCallbackManager::HandleEnableDump(const char *dumpData, int32_t size) {
  if (dumpData == nullptr || size <= 0) {
    GELOGW("[Handle][EnableDump] Invalid dump data in enable callback");
    return SUCCESS;
  }

  DumpConfig &dumpConfig = DumpConfig::Instance();
  Status ret = dumpConfig.ParseAndValidate(dumpData, size);
  if (ret != SUCCESS) {
    GELOGE(ACL_GE_INVALID_DUMP_CONFIG, "[Handle][EnableDump] Parse dump config failed");
    return ret;
  }

  if (!dumpConfig.NeedDump()) {
    GELOGI("No need to dump based on config");
    return SUCCESS;
  }

  // 场景分流处理：watcher 属于正常数据 dump 场景（对齐 v1 geDumpSceneExceptions 不含 watcher），
  // 只有异常场景才走 exception dump 分支
  const std::string &dumpScene = dumpConfig.GetDumpScene();
  if (!dumpScene.empty() && (dumpScene != GE_DUMP_SCENE_WATCHER)) {
    return HandleDumpExceptionConfig();
  }

  if (dumpConfig.GetDumpDebug() == GE_DUMP_STATUS_ON) {
    return HandleDumpDebugConfig();
  }

  GELOGI("Enable dump configuration successfully");
  return SUCCESS;
}

Status DumpCallbackManager::HandleDisableDump() {
  auto &manager = GetInstance();
  manager.dump_switch_ = 0U;
  manager.dump_config_data_.clear();
  manager.config_parsed_ = false;
  DumpConfig &dumpConfig = DumpConfig::Instance();
  dumpConfig.Reset();
  Status ret = SUCCESS;
  for (auto *model : manager.models_) {
    int32_t device_id = -1;
    const bool need_set_device = (aclrtGetDevice(&device_id) != ACL_SUCCESS) || (device_id < 0);
    if (need_set_device) {
      device_id = static_cast<int32_t>(model->GetModelDumpInfo().device_id);
      const aclError set_ret = aclrtSetDevice(device_id);
      if (set_ret != ACL_SUCCESS) {
        GELOGE(RT_FAILED, "aclrtSetDevice failed, device_id=%d, ret=%d.", device_id, set_ret);
        ret = FAILED;
        continue;
      }
    }
    if (model->UnloadDumpInfo() != SUCCESS) {
      ret = FAILED;
    }
    if (need_set_device) {
      const aclError reset_ret = aclrtResetDevice(device_id);
      if (reset_ret != ACL_SUCCESS) {
        GELOGE(RT_FAILED, "aclrtResetDevice failed, device_id=%d, ret=%d.", device_id, reset_ret);
        ret = FAILED;
      }
    }
  }
  if (ret == SUCCESS) {
    GELOGI("Disable dump configuration successfully");
  }
  return ret;
}

Status DumpCallbackManager::HandleDumpExceptionConfig() {
  GELOGI("Handling exception dump configuration");
  return SUCCESS;
}

Status DumpCallbackManager::HandleDumpDebugConfig() {
  GELOGI("Handling dump debug configuration for overflow detection");
  return SUCCESS;
}

int32_t DumpCallbackManager::SetDumpConfig(uint64_t dumpSwitch, const char *dumpData, int32_t size) {
  std::lock_guard<std::mutex> g(lock_);
  std::string config = ((dumpData != nullptr) && (size > 0)) ? std::string(dumpData, size) : std::string();
  int32_t ret = ADUMP_SUCCESS;
  if (!config.empty() && !models_.empty()) {
    // 已加载模型重开时不会再经过 Load，直接复用原有配置解析。
    auto &dumpConfig = DumpConfig::Instance();
    const std::string previous_path = dumpConfig.GetDumpPath();
    try {
      if (dumpConfig.ParseAndValidate(dumpData, size) != SUCCESS) {
        return ADUMP_FAILED;
      }
    } catch (const nlohmann::json::exception &e) {
      GELOGE(ACL_GE_INVALID_DUMP_CONFIG, "Invalid dump config, json error id=%d.", e.id);
      return ADUMP_FAILED;
    }
    if (!dumpConfig.NeedDump()) {
      // 忽略无效开关时恢复原配置。重新解析会生成时间戳，路径沿用原值。
      if (HandleEnableDump(dump_config_data_.c_str(), dump_config_data_.size()) != SUCCESS) {
        return ADUMP_FAILED;
      }
      dumpConfig.SetDumpPath(previous_path);
      return ADUMP_SUCCESS;
    }
    if (dumpConfig.GetDumpStatus() == GE_DUMP_STATUS_OFF && dumpConfig.GetDumpDebug() == GE_DUMP_STATUS_OFF) {
      return (HandleDisableDump() == SUCCESS) ? ADUMP_SUCCESS : ADUMP_FAILED;
    }
    if (dumpConfig.GetDumpDebug() == GE_DUMP_STATUS_ON && dumpConfig.GetDumpScene().empty()) {
      for (auto *model : models_) {
        if (model->ReloadDumpInfo() != SUCCESS) {
          ret = ADUMP_FAILED;
        }
      }
    }
  }

  // 配置合法即暂存，单模型失败单独报告；相同配置也可重试未完成的切换。
  if ((dump_switch_ != dumpSwitch) || (dump_config_data_ != config)) {
    dump_switch_ = dumpSwitch;
    dump_config_data_.swap(config);
    config_parsed_ = false;
    GELOGI("Dump config is updated successfully, dumpSwitch=%lu, size=%d.", dumpSwitch, size);
  }
  return ret;
}

void DumpCallbackManager::RegisterModel(ModelDumpManager &model) {
  const std::lock_guard<std::mutex> guard(lock_);
  (void)models_.insert(&model);
}

void DumpCallbackManager::UnregisterModel(ModelDumpManager &model) {
  const std::lock_guard<std::mutex> guard(lock_);
  (void)models_.erase(&model);
}

int32_t DumpCallbackManager::ParseDumpConfig() {
  std::lock_guard<std::mutex> g(lock_);
  if ((dump_config_data_.empty()) && IsEnableExceptionDumpBySwitch(dump_switch_)) {
    GELOGI("Dump config is empty but exception dump bit is set, processing exception dump by switch");
    return ProcessExceptionDumpBySwitch(dump_switch_) ? ADUMP_SUCCESS : ADUMP_FAILED;
  }

  Status ret = HandleEnableDump(dump_config_data_.c_str(), dump_config_data_.size());
  if (ret == SUCCESS) {
    GELOGI("Enable dump callback processed successfully");
    return ADUMP_SUCCESS;
  } else {
    GELOGE(ret, "[Handle][EnableDump] Enable dump callback failed, ret=%u", ret);
    return ADUMP_FAILED;
  }
}

}  // namespace dump
}  // namespace ge
