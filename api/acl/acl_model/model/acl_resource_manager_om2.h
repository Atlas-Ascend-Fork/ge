/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef ASCEND_ACL_RESOURCE_MANAGER_OM2_H
#define ASCEND_ACL_RESOURCE_MANAGER_OM2_H

#include <map>
#include <mutex>
#include <memory>
#include <unordered_map>
#include <set>
#include <atomic>
#include "framework/runtime/om2_model_executor.h"
#include "model_common.h"

namespace acl {

// OM2 Bundle 模型信息。参考 acl::BundleModelInfo，但 OM2 不使用 gert::RtSession：
// Bundle 与其会话 1:1，共享的会话资源仅以 gert::Om2SessionContext（session_id + 外置变量 arena）
// 承载，由 Om2RTVarManagerPool / Om2ExternalWeightManagerPool 按 session_id 管理，
// 避免 libacl_mdl_impl_om2.so 反向依赖 ge_common_base / davinci_executor。
struct Om2BundleModelInfo {
  bool isInit = false;              // aclmdlBundleInit scene means true
  gert::Om2SessionContext session;  // session_id(= bundleId) + 外置变量 arena, 透传给各子模型
  size_t varSize = 0U;
  std::string fromFilePath;
  std::shared_ptr<const uint8_t> bundleModelData;
  size_t bundleModelSize = 0U;
  std::vector<BundleSubModelInfo> subModelInfos;
  std::vector<uint32_t> loadedSubModelId;  // aclmdlBundleGetModelId use this when aclmdlBundleLoadFromxx is called
  std::set<uint32_t> loadedSubModelIdSet;
};

class ACL_FUNC_VISIBILITY AclResourceManagerOm2 {
 public:
  ~AclResourceManagerOm2();
  static AclResourceManagerOm2 &GetInstance();

  bool IsRuntimeV2Enable(bool isModel) const {
    return isModel ? enableRuntimeV2ForModel_ : enableRuntimeV2ForSingleOp_;
  }

  // OM2 Executor管理
  void AddOm2Executor(uint32_t &modelId, std::unique_ptr<gert::Om2ModelExecutor> &&executor);
  uint32_t GenerateModelId();
  void AddOm2ExecutorWithModelId(uint32_t modelId, std::unique_ptr<gert::Om2ModelExecutor> &&executor);
  std::shared_ptr<gert::Om2ModelExecutor> GetOm2Executor(const uint32_t modelId);
  aclError GetOpDescInfo(uint32_t deviceId, uint32_t streamId, uint32_t taskId, ge::OpDescInfo &opDescInfo);
  aclError DeleteOm2Executor(const uint32_t modelId);
  bool IsOm2ModelById(const uint32_t modelId) const;

  // Bundle管理
  void AddBundleSubmodelId(const uint32_t bundleId, uint32_t modelId);
  void DeleteBundleSubmodelId(const uint32_t bundleId, uint32_t modelId);
  aclError SetBundleInfo(const uint32_t bundleId, const Om2BundleModelInfo &bundleInfos);
  aclError GetBundleInfo(const uint32_t bundleId, Om2BundleModelInfo &bundleInfos);
  void DeleteBundleInfo(const uint32_t bundleId);
  bool IsBundleInnerId(const uint32_t modelId) const;
  bool IsOm2BundleById(const uint32_t bundleId) const;

 private:
  AclResourceManagerOm2();
  void GetRuntimeV2Env();

 private:
  bool enableRuntimeV2ForModel_ = true;
  bool enableRuntimeV2ForSingleOp_ = true;
  std::unordered_map<uint32_t, std::shared_ptr<gert::Om2ModelExecutor>> om2ExecutorMap_{{0U, nullptr}};
  // OM1(RT2) 与 OM2 共用的 modelId/bundleId 计数器（OM1 经 acl::GenerateModelId 取号）。
  // 高位起点除避开低位保留 id 外，还使 bundle 的 session id（复用 bundleId）与 OM2 单模型 session id
  // （GetNextSessionId，从 0 递增）区间隔离，勿改低起点
  std::atomic_uint32_t modelIdGenerator_{std::numeric_limits<uint32_t>::max() / 2U};
  std::unordered_map<uint32_t, Om2BundleModelInfo> bundleInfos_;
  std::set<uint32_t> bundleInnerIds_;
  mutable std::mutex mutex_;
};

}  // namespace acl

#endif  // ASCEND_ACL_RESOURCE_MANAGER_OM2_H
