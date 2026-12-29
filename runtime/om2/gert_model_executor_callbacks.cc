/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "framework/runtime/gert_model/gert_model_executor_callbacks.h"
#include "om2_dfx_loader.h"

#include <array>
#include <cstddef>

#include "acl/acl_rt.h"
#include "common/checker.h"
#include "common/debug/log.h"
#include "common/ge_inner_error_codes.h"
#include "common/opskernel/ops_kernel_info_types.h"
#include "framework/common/framework_types_internal.h"
#include "framework/common/taskdown_common.h"
#include "framework/runtime/om2_model_executor.h"
#include "graph_metadef/common/ge_common/util.h"
#include "profiling/prof_common.h"
#include "rt_external_stars.h"
#include "mmpa/mmpa_api.h"

// =============================================================================
//  DFX/Dump 回调：由 libom2_executor.so 本地实现。这些回调经 GertModelLoadCallbacks
//  传给模型 SO 或在任务下发路径内被调用；对 ModelDumpManager 的访问统一通过
//  Om2DfxApi 的句柄式 C API（dlopen libom2_dump.so）完成，executor 侧仅持有不透明句柄。
// =============================================================================
int32_t ReportDfxTaskPreprocess(uint32_t model_id, void *instance_handle, const struct GertModelTaskDesc *task_info,
                                const void *extended_attrs, size_t extended_attrs_size) {
  (void)model_id;

  if ((extended_attrs != nullptr) || (extended_attrs_size != 0U)) {
    GELOGW("Extended attrs are not supported in preprocess");
  }

  if ((instance_handle == nullptr) || (task_info == nullptr)) {
    GELOGW("ModelExecutor handle or task_info is null, skip preprocess");
    return ge::SUCCESS;
  }

  void *manager_handle = static_cast<gert::Om2ModelExecutor *>(instance_handle)->GetModelDumpManager();
  if (manager_handle == nullptr) {
    GELOGW("ModelDumpManager is null, skip preprocess");
    return ge::SUCCESS;
  }
  return gert::Om2DfxApi::Instance().PreprocessOm2TaskInfo(manager_handle, task_info);
}

int32_t ReportDfxTaskPostprocess(uint32_t model_id, void *instance_handle, const struct GertModelTaskDesc *task_info,
                                 const void *extended_attrs, size_t extended_attrs_size) {
  (void)model_id;

  if ((extended_attrs != nullptr) || (extended_attrs_size != 0U)) {
    GELOGW("Extended attrs are not supported in postprocess");
  }

  if ((instance_handle == nullptr) || (task_info == nullptr)) {
    GELOGW("ModelExecutor handle or task_info is null, skip postprocess");
    return ge::SUCCESS;
  }

  void *manager_handle = static_cast<gert::Om2ModelExecutor *>(instance_handle)->GetModelDumpManager();
  if (manager_handle == nullptr) {
    GELOGW("ModelDumpManager is null, skip postprocess");
    return ge::SUCCESS;
  }
  return gert::Om2DfxApi::Instance().PostprocessOm2TaskInfo(manager_handle, task_info);
}

int32_t IsDataDumpEnabled(uint32_t model_id, void *instance_handle, const char *op_name, uint8_t *is_data_dump) {
  (void)model_id;

  if ((instance_handle == nullptr) || (is_data_dump == nullptr)) {
    GELOGW("ModelExecutor handle or is_data_dump is null, skip");
    return ge::SUCCESS;
  }

  void *manager_handle = static_cast<gert::Om2ModelExecutor *>(instance_handle)->GetModelDumpManager();
  if (manager_handle == nullptr) {
    GELOGW("ModelDumpManager is null, skip");
    return ge::SUCCESS;
  }
  return gert::Om2DfxApi::Instance().IsDataDumpEnabled(manager_handle, op_name, is_data_dump);
}

int32_t ReportModelBaseInfo(void *instance_handle, const struct GertModelBaseInfo *info) {
  if (instance_handle == nullptr) {
    GELOGW("ModelExecutor handle is null, skip");
    return ge::SUCCESS;
  }

  if ((info == nullptr) || (info->rt_model_handle == nullptr)) {
    GELOGW("Input parameter info or info->rt_model_handle is null, skip");
    return ge::SUCCESS;
  }

  return static_cast<gert::Om2ModelExecutor *>(instance_handle)->ReportModelBaseInfo(info);
}

namespace {

const char *GetTaskOpName(const GertModelTaskDesc *task_info) {
  return (task_info != nullptr) && (task_info->op_name != nullptr) ? task_info->op_name : "";
}

const char *GetTaskOpType(const GertModelTaskDesc *task_info) {
  return (task_info != nullptr) && (task_info->op_type != nullptr) ? task_info->op_type : "";
}

uint32_t GetModelId(const void *instance_handle) {
  if (instance_handle == nullptr) {
    return 0U;
  }
  return static_cast<const gert::Om2ModelExecutor *>(instance_handle)->GetModelId();
}

int32_t GetDataDumpEnabled(const GertModelTaskDesc &task_info, void *instance_handle, uint8_t &is_data_dump) {
  if (instance_handle == nullptr) {
    return ge::SUCCESS;
  }
  GELOGI("[OM2] Start to execute IsDataDumpEnabled, model_id=%u, op_name=%s, op_type=%s.", GetModelId(instance_handle),
         GetTaskOpName(&task_info), GetTaskOpType(&task_info));
  const auto ret = IsDataDumpEnabled(0U, instance_handle, task_info.op_name, &is_data_dump);
  if (ret != ge::SUCCESS) {
    GELOGW("[OM2] IsDataDumpEnabled failed, model_id=%u, op_name=%s, op_type=%s, ret=%d. Disable data dump.",
           GetModelId(instance_handle), GetTaskOpName(&task_info), GetTaskOpType(&task_info), ret);
    is_data_dump = 0U;
  }
  return ge::SUCCESS;
}

void SetDataDumpAttr(aclrtLaunchKernelCfg *config, uint8_t is_data_dump) {
  if ((config == nullptr) || (config->attrs == nullptr)) {
    return;
  }
  for (size_t i = 0U; i < config->numAttrs; ++i) {
    if (config->attrs[i].id == ACL_RT_LAUNCH_KERNEL_ATTR_DATA_DUMP) {
      config->attrs[i].value.isDataDump = is_data_dump;
      return;
    }
  }
}

bool IsAicoreTask(const GertModelTaskDesc &task_info) {
  const auto task_type = static_cast<ge::ModelTaskType>(task_info.task_type);
  const auto kernel_type = static_cast<ge::ccKernelType>(task_info.kernel_type);
  const bool is_all_kernel = (task_type == ge::ModelTaskType::MODEL_TASK_ALL_KERNEL) ||
                             (task_type == ge::ModelTaskType::MODEL_TASK_VECTOR_ALL_KERNEL);
  const bool is_aicore_kernel = (kernel_type == ge::ccKernelType::TE) ||
                                (kernel_type == ge::ccKernelType::MIX_AICORE) ||
                                (kernel_type == ge::ccKernelType::MIX_VECTOR_CORE);
  return is_all_kernel || is_aicore_kernel;
}

bool IsCustomKernelTask(const GertModelTaskDesc &task_info) {
  const auto task_type = static_cast<ge::ModelTaskType>(task_info.task_type);
  return task_type == ge::ModelTaskType::MODEL_TASK_CUSTOM_KERNEL;
}

bool IsHcclTask(const GertModelTaskDesc &task_info) {
  const auto task_type = static_cast<ge::ModelTaskType>(task_info.task_type);
  return task_type == ge::ModelTaskType::MODEL_TASK_HCCL;
}

int32_t ReportTaskPreprocess(void *instance_handle, GertModelTaskDesc *task_info) {
  const auto kernel_type = static_cast<ge::ccKernelType>(task_info->kernel_type);
  if (instance_handle == nullptr) {
    GELOGW("[OM2] ModelExecutor handle is null, skip preprocess.");
    return ge::SUCCESS;
  }
  if (!(IsAicoreTask(*task_info) || IsCustomKernelTask(*task_info) || IsHcclTask(*task_info) ||
        (kernel_type == ge::ccKernelType::AI_CPU_KFC))) {
    GELOGI(
        "[OM2] Current task does not require preprocess, model_id=%u, op_name=%s, op_type=%s, task_type=%u, "
        "kernel_type=%llu.",
        GetModelId(instance_handle), GetTaskOpName(task_info), GetTaskOpType(task_info), task_info->task_type,
        static_cast<unsigned long long>(task_info->kernel_type));
    return ge::SUCCESS;
  }

  GELOGI("[OM2] Start to execute ReportDfxTaskPreprocess, model_id=%u, op_name=%s, op_type=%s.",
         GetModelId(instance_handle), GetTaskOpName(task_info), GetTaskOpType(task_info));
  const auto ret = ReportDfxTaskPreprocess(GetModelId(instance_handle), instance_handle, task_info, nullptr, 0U);
  GE_RETURN_WITH_LOG_IF_ERROR(ret, "[OM2] ReportDfxTaskPreprocess failed, model_id=%u, op_name=%s, op_type=%s, ret=%d.",
                              GetModelId(instance_handle), GetTaskOpName(task_info), GetTaskOpType(task_info), ret);
  return ge::SUCCESS;
}

int32_t LaunchKernelV2Task(void *instance_handle, GertModelTaskLaunchInfo *launch_info) {
  auto *task_info = launch_info->task_info;
  const auto &kernel = launch_info->launch_params->launch_kernel_v2_params;
  uint8_t is_data_dump = 0U;
  GE_RETURN_WITH_LOG_IF_ERROR(GetDataDumpEnabled(*task_info, instance_handle, is_data_dump),
                              "[OM2] GetDataDumpEnabled failed, model_id=%u, op_name=%s, op_type=%s.",
                              GetModelId(instance_handle), GetTaskOpName(task_info), GetTaskOpType(task_info));
  SetDataDumpAttr(kernel.config, is_data_dump);

  GELOGI("[OM2] Start to execute aclrtLaunchKernelV2, model_id=%u, op_name=%s, op_type=%s, is_data_dump=%u.",
         GetModelId(instance_handle), GetTaskOpName(task_info), GetTaskOpType(task_info),
         static_cast<uint32_t>(is_data_dump));
  task_info->launch_begin = MsprofSysCycleTime();
  const auto launch_ret = aclrtLaunchKernelV2(kernel.func_handle, kernel.block_dim, kernel.args_data, kernel.args_size,
                                              kernel.config, kernel.stream);
  GE_RETURN_WITH_LOG_IF_ERROR(
      launch_ret, "[OM2] aclrtLaunchKernelV2 failed, model_id=%u, op_name=%s, op_type=%s, ret=%d.",
      GetModelId(instance_handle), GetTaskOpName(task_info), GetTaskOpType(task_info), launch_ret);
  return ge::SUCCESS;
}

int32_t ReportTaskPostprocess(void *instance_handle, GertModelTaskDesc *task_info) {
  uint32_t task_id = 0U;
  uint32_t acl_stream_id = 0U;
  const auto task_id_ret = aclrtGetThreadLastTaskIdAndStreamId(&task_id, &acl_stream_id);
  GE_RETURN_WITH_LOG_IF_ERROR(
      task_id_ret,
      "[OM2] aclrtGetThreadLastTaskIdAndStreamId failed, model_id=%u, op_name=%s, op_type=%s, thread_id=%u, ret=%d.",
      GetModelId(instance_handle), GetTaskOpName(task_info), GetTaskOpType(task_info),
      static_cast<uint32_t>(mmGetTid()), task_id_ret);
  task_info->task_id = task_id;

  if (instance_handle == nullptr) {
    GELOGW("[OM2] ModelExecutor handle is null, skip postprocess.");
    return ge::SUCCESS;
  }

  GELOGI("[OM2] Start to execute ReportDfxTaskPostprocess, model_id=%u, op_name=%s, op_type=%s.",
         GetModelId(instance_handle), GetTaskOpName(task_info), GetTaskOpType(task_info));
  const auto ret = ReportDfxTaskPostprocess(GetModelId(instance_handle), instance_handle, task_info, nullptr, 0U);
  GE_RETURN_WITH_LOG_IF_ERROR(ret,
                              "[OM2] ReportDfxTaskPostprocess failed, model_id=%u, op_name=%s, op_type=%s, ret=%d.",
                              GetModelId(instance_handle), GetTaskOpName(task_info), GetTaskOpType(task_info), ret);
  // coredump 定位辅助：区分 dump 侧（PostprocessOm2TaskInfo 内）与 profiling 侧崩溃
  GELOGI("[OM2][Dump][Post] ReportDfxTaskPostprocess done, model_id=%u, op_name=%s, ret=%d.",
         GetModelId(instance_handle), GetTaskOpName(task_info), ret);
  GELOGI("[OM2][Dump][Post] begin SaveProfilingTaskInfo, op_name=%s.", GetTaskOpName(task_info));
  // profiling 任务信息由 executor 本地保存（profiling_impl_ 已从 ModelDumpManager 迁移至 Om2ModelExecutor）
  static_cast<const gert::Om2ModelExecutor *>(instance_handle)->SaveProfilingTaskInfo(*task_info);
  return ge::SUCCESS;
}

int32_t LaunchKernelTask(void *instance_handle, GertModelTaskLaunchInfo *launch_info) {
  GE_ASSERT_NOTNULL(launch_info, "[OM2] launch_info is nullptr, model_id=%u.", GetModelId(instance_handle));
  GE_ASSERT_NOTNULL(launch_info->task_info, "[OM2] task_info is nullptr, model_id=%u.", GetModelId(instance_handle));
  GE_ASSERT_NOTNULL(launch_info->launch_params, "[OM2] launch_params is nullptr, model_id=%u, op_name=%s, op_type=%s.",
                    GetModelId(instance_handle), GetTaskOpName(launch_info->task_info),
                    GetTaskOpType(launch_info->task_info));

  GE_RETURN_WITH_LOG_IF_ERROR(ReportTaskPreprocess(instance_handle, launch_info->task_info),
                              "[OM2] preprocess failed, model_id=%u, op_name=%s, op_type=%s.",
                              GetModelId(instance_handle), GetTaskOpName(launch_info->task_info),
                              GetTaskOpType(launch_info->task_info));
  GE_RETURN_WITH_LOG_IF_ERROR(LaunchKernelV2Task(instance_handle, launch_info),
                              "[OM2] kernel launch failed, model_id=%u, op_name=%s, op_type=%s.",
                              GetModelId(instance_handle), GetTaskOpName(launch_info->task_info),
                              GetTaskOpType(launch_info->task_info));
  GE_RETURN_WITH_LOG_IF_ERROR(ReportTaskPostprocess(instance_handle, launch_info->task_info),
                              "[OM2] postprocess failed, model_id=%u, op_name=%s, op_type=%s.",
                              GetModelId(instance_handle), GetTaskOpName(launch_info->task_info),
                              GetTaskOpType(launch_info->task_info));
  return ge::SUCCESS;
}

int32_t LaunchDsaTask(void *instance_handle, GertModelTaskLaunchInfo *launch_info) {
  GE_ASSERT_NOTNULL(launch_info, "[OM2] launch_info is nullptr, model_id=%u.", GetModelId(instance_handle));
  GE_ASSERT_NOTNULL(launch_info->task_info, "[OM2] task_info is nullptr, model_id=%u.", GetModelId(instance_handle));
  GE_ASSERT_NOTNULL(launch_info->launch_params, "[OM2] launch_params is nullptr, model_id=%u, op_name=%s, op_type=%s.",
                    GetModelId(instance_handle), GetTaskOpName(launch_info->task_info),
                    GetTaskOpType(launch_info->task_info));

  auto *task_info = launch_info->task_info;
  const auto &launch_stars_task_params = launch_info->launch_params->launch_stars_task_params;
  uint8_t is_data_dump = 0U;
  GE_RETURN_WITH_LOG_IF_ERROR(GetDataDumpEnabled(*task_info, instance_handle, is_data_dump),
                              "[OM2] GetDataDumpEnabled failed, model_id=%u, op_name=%s, op_type=%s.",
                              GetModelId(instance_handle), GetTaskOpName(task_info), GetTaskOpType(task_info));
  const auto flag = launch_stars_task_params.flag | (static_cast<uint32_t>(is_data_dump) * 2U);

  GELOGI("[OM2] Start to execute rtGeneralCtrl, model_id=%u, op_name=%s, op_type=%s, is_data_dump=%u.",
         GetModelId(instance_handle), GetTaskOpName(task_info), GetTaskOpType(task_info),
         static_cast<uint32_t>(is_data_dump));
  task_info->launch_begin = MsprofSysCycleTime();
  std::array<uintptr_t, 4U> launch_stars_task_args = {reinterpret_cast<uintptr_t>(launch_stars_task_params.task_sqe),
                                                      static_cast<uintptr_t>(launch_stars_task_params.sqe_len),
                                                      reinterpret_cast<uintptr_t>(launch_stars_task_params.stream),
                                                      static_cast<uintptr_t>(flag)};
  const auto launch_ret =
      rtGeneralCtrl(launch_stars_task_args.data(), static_cast<uint32_t>(launch_stars_task_args.size()),
                    RT_GNL_CTRL_TYPE_STARS_TSK_FLAG);
  GE_RETURN_WITH_LOG_IF_ERROR(launch_ret, "[OM2] rtGeneralCtrl failed, model_id=%u, op_name=%s, op_type=%s, ret=%d.",
                              GetModelId(instance_handle), GetTaskOpName(task_info), GetTaskOpType(task_info),
                              launch_ret);
  return ReportTaskPostprocess(instance_handle, task_info);
}

int32_t LaunchCustKernelDumpTask(void *instance_handle, GertModelTaskLaunchInfo *launch_info) {
  GE_ASSERT_NOTNULL(launch_info, "[OM2] launch_info is nullptr, model_id=%u.", GetModelId(instance_handle));
  GE_ASSERT_NOTNULL(launch_info->task_info, "[OM2] task_info is nullptr, model_id=%u.", GetModelId(instance_handle));
  GE_ASSERT_NOTNULL(launch_info->launch_params, "[OM2] launch_params is nullptr, model_id=%u.",
                    GetModelId(instance_handle));
  auto &kernel_params = launch_info->launch_params->launch_custom_kernel_params;
  GE_ASSERT_NOTNULL(kernel_params.func_launch_custom_kernel, "[OM2] func_launch_custom_kernel is nullptr, model_id=%u.",
                    GetModelId(instance_handle));

  GE_RETURN_WITH_LOG_IF_ERROR(ReportTaskPreprocess(instance_handle, launch_info->task_info),
                              "[OM2] preprocess failed, model_id=%u, op_name=%s, op_type=%s.",
                              GetModelId(instance_handle), GetTaskOpName(launch_info->task_info),
                              GetTaskOpType(launch_info->task_info));

  // 对齐 LaunchKernelV2Task/LaunchDsaTask：记录下发起始时间。
  // ProfilingImpl::ReportLaunchInfo 依赖该时间戳上报 launch api（itemId 为 op name 哈希），
  // msprof 据此把设备侧内核任务关联回图上的算子；自定义算子的设备任务是按内核函数名（如 add_custom）
  // 上报的，若缺少该 launch api，则 op_summary 中会按内核名展示且输入输出 shape/data type/format 丢失。
  launch_info->task_info->launch_begin = MsprofSysCycleTime();

  GE_RETURN_WITH_LOG_IF_ERROR(
      kernel_params.func_launch_custom_kernel(kernel_params.eager_op, kernel_params.eager_op_context),
      "[OM2] execute custom kernel failed, model_id=%u, op_name=%s, op_type=%s.", GetModelId(instance_handle),
      GetTaskOpName(launch_info->task_info), GetTaskOpType(launch_info->task_info));

  GE_RETURN_WITH_LOG_IF_ERROR(ReportTaskPostprocess(instance_handle, launch_info->task_info),
                              "[OM2] postprocess failed, model_id=%u, op_name=%s, op_type=%s.",
                              GetModelId(instance_handle), GetTaskOpName(launch_info->task_info),
                              GetTaskOpType(launch_info->task_info));

  return ge::SUCCESS;
}

int32_t LaunchHcclDumpTask(void *instance_handle, GertModelTaskLaunchInfo *launch_info) {
  GE_ASSERT_NOTNULL(launch_info, "[OM2] launch_info is nullptr, model_id=%u.", GetModelId(instance_handle));
  GE_ASSERT_NOTNULL(launch_info->task_info, "[OM2] task_info is nullptr, model_id=%u.", GetModelId(instance_handle));
  GE_ASSERT_NOTNULL(launch_info->launch_params, "[OM2] launch_params is nullptr, model_id=%u.",
                    GetModelId(instance_handle));
  auto &hccl_params = launch_info->launch_params->launch_hccl_params;
  GE_ASSERT_NOTNULL(hccl_params.func_load_hccl, "[OM2] func_load_hccl is nullptr, model_id=%u.",
                    GetModelId(instance_handle));
  GE_ASSERT_NOTNULL(hccl_params.task_params, "[OM2] task_params is nullptr, model_id=%u.", GetModelId(instance_handle));

  GE_RETURN_WITH_LOG_IF_ERROR(ReportTaskPreprocess(instance_handle, launch_info->task_info),
                              "[OM2] preprocess failed, model_id=%u, op_name=%s, op_type=%s.",
                              GetModelId(instance_handle), GetTaskOpName(launch_info->task_info),
                              GetTaskOpType(launch_info->task_info));

  GE_RETURN_WITH_LOG_IF_ERROR(hccl_params.func_load_hccl(instance_handle, hccl_params.task_params),
                              "[OM2] execute hccl task failed, model_id=%u, op_name=%s, op_type=%s.",
                              GetModelId(instance_handle), GetTaskOpName(launch_info->task_info),
                              GetTaskOpType(launch_info->task_info));

  GE_RETURN_WITH_LOG_IF_ERROR(ReportTaskPostprocess(instance_handle, launch_info->task_info),
                              "[OM2] postprocess failed, model_id=%u, op_name=%s, op_type=%s.",
                              GetModelId(instance_handle), GetTaskOpName(launch_info->task_info),
                              GetTaskOpType(launch_info->task_info));

  return ge::SUCCESS;
}

}  // namespace

extern "C" int32_t GertModelLaunchTask(void *instance_handle, GertModelTaskLaunchInfo *launch_info) {
  GE_ASSERT_NOTNULL(launch_info, "[OM2] launch_info is nullptr, model_id=%u.", GetModelId(instance_handle));
  switch (launch_info->launch_type) {
    case ACL_RT_LAUNCH_KERNEL_V2:
      return LaunchKernelTask(instance_handle, launch_info);
    case RT_STARS_TASK_LAUNCH_WITH_FLAG:
      return LaunchDsaTask(instance_handle, launch_info);
    case ACL_RT_LAUNCH_CUSTOM_KERNEL:
      return LaunchCustKernelDumpTask(instance_handle, launch_info);
    case ACL_RT_LAUNCH_HCCL:
      return LaunchHcclDumpTask(instance_handle, launch_info);
    default:
      GELOGE(ge::UNSUPPORTED, "[OM2] Unsupported launch type=%u, model_id=%u, op_name=%s, op_type=%s.",
             static_cast<uint32_t>(launch_info->launch_type), GetModelId(instance_handle),
             GetTaskOpName(launch_info->task_info), GetTaskOpType(launch_info->task_info));
      return ge::UNSUPPORTED;
  }
}
