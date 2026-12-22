/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef INC_REGISTER_CUSTOM_PASS_HELPER_H_
#define INC_REGISTER_CUSTOM_PASS_HELPER_H_

#include <set>
#include <shared_mutex>
#include <map>
#include "external/ge_common/ge_api_error_codes.h"
#include "register/register_custom_pass.h"
#include "register/register_types.h"

namespace ge {
class CustomPassHelper {
 public:
  static CustomPassHelper &Instance();

  void Insert(const PassRegistrationData &reg_data);

  // 在注册方 so 仍处于映射状态时，清理全部注册信息。
  // 由 ReleaseCustomPassRegInfo 在算子 so 句柄 dlclose 之前调用：
  // PassRegistrationDataImpl 中的 std::function 成员指向注册方 so 的代码段，
  // 若在 dlclose 之后才析构，会触发 use-after-unload。
  void ReleaseAllRegistrationData();

  // Register a compiler-owned Python resource-plan pass.  Unlike Insert(),
  // this method is safe to call while the plugin loader is not holding the
  // helper lock (the bridge registration path is concurrent with other init
  // users).  It returns false for duplicate pass_name/stage pairs or
  // malformed registrations.
  bool RegisterPythonResourcePlanPass(const PassRegistrationData &reg_data);

  // Remove only Python resource-plan registrations.  C++ custom pass
  // registrations and their dlopen handles are intentionally left untouched.
  void ClearPythonResourcePlanPasses();

  Status Load();

  Status Unload();

  /**
   * 执行指定阶段的自定义pass，支持开关过滤与priority排序
   * @param graph 目标图
   * @param custom_pass_context 上下文
   * @param stage 执行阶段，默认为kBeforeInferShape
   * @param pass_name_to_switches 开关配置（来自fusion_switch_file JSON解析），默认为空
   * @param pass_name_to_priorities priority配置（pass名->优先级，来自FusionPriorityCache）：
   *                                有条目的pass按数值升序执行，无条目的pass排在有条目之后（保持注册序），
   *                                默认为空
   * @return Status
   * @since 9.3.0(2026-11)
   */
  Status Run(GraphPtr &graph, CustomPassContext &custom_pass_context,
             const CustomPassStage stage = CustomPassStage::kBeforeInferShape,
             const std::map<std::string, bool> &pass_name_to_switches = {},
             const std::map<std::string, int32_t> &pass_name_to_priorities = {}) const;

  ~CustomPassHelper() = default;

 private:
  CustomPassHelper() = default;
  mutable std::shared_mutex mutex_;
  std::vector<PassRegistrationData> registration_datas_;
  std::vector<void *> handles_;
  std::set<std::pair<std::string, CustomPassStage>> python_resource_plan_passes_;
  std::set<size_t> python_resource_plan_pass_indices_;
};
}  // namespace ge

#endif  // INC_REGISTER_CUSTOM_PASS_HELPER_H_
