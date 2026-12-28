/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef GE_FRAMEWORK_RUNTIME_DUMP_MODEL_DUMP_MANAGER_H_
#define GE_FRAMEWORK_RUNTIME_DUMP_MODEL_DUMP_MANAGER_H_

#include <cstdint>
#include <memory>
#include <string>
#include "framework/common/ge_types.h"
#include "framework/common/ge_visibility.h"
#include "framework/runtime/dump/dump_op_range_state.h"
#include "framework/runtime/dump/model_dump_c_api.h"
#include "rt_external_base.h"

namespace ge {
namespace dump {

// ============================================================
//                   前置声明
// ============================================================
class DataDumpImpl;
class ExceptionDumpImpl;
class OverflowDumpImpl;
class DumpOpImpl;

// ============================================================
//              复用 C API 中的结构体定义
// ============================================================
using GertModelTaskIoEntry = ::GertModelTaskIoEntry;
using GertModelTaskDesc = ::GertModelTaskDesc;

// ============================================================
//                  ModelDumpManager 内部结构体
// ============================================================
using ModelDumpInfo = ::ModelDumpInfo;

// ============================================================
//                   ModelDumpManager 统一门面
// ============================================================

class VISIBILITY_EXPORT ModelDumpManager {
 public:
  // ========================================================================
  // 静态全局接口（进程初始化时调用，涉及保存dump的配置，由于进程初始化阶段不确定会执行到OM2分支，因此暂不解析配置）
  // ========================================================================
  static Status GlobalInit();
  static Status ParseDumpConfig();

  // ========================================================================
  // 构造/析构（每个模型一个实例）
  // ========================================================================
  explicit ModelDumpManager(uint32_t model_id);
  ~ModelDumpManager();

  // 禁用拷贝
  ModelDumpManager(const ModelDumpManager &) = delete;
  ModelDumpManager &operator=(const ModelDumpManager &) = delete;

  // ========================================================================
  // 模型级信息接口
  // ========================================================================
  Status SetModelDumpInfo(const ModelDumpInfo &model_info);
  ModelDumpInfo &GetModelDumpInfo() {
    return model_info_;
  }
  void SetClearDfxCacheFlagAfterLoad(bool clear_cache);

  // ========================================================================
  // Task 级信息接口
  // ========================================================================
  Status PostprocessOm2TaskInfo(const GertModelTaskDesc &task_info);

  Status PreprocessOm2TaskInfo(const GertModelTaskDesc &task_info);

  Status IsDataDumpEnabled(const char *op_name, uint8_t *is_data_dump) const;

  bool NeedDataDump(const GertModelTaskDesc &task_info) const;

  // ========================================================================
  // Dump 下发接口
  // ========================================================================
  Status DispatchDumpInfo();
  // 重开溢出检测，由 DumpCallbackManager 串行调用，不能与模型执行并发。
  [[nodiscard]] Status ReloadDumpInfo();
  // 先撤销映射，再反注册溢出检测，不能与模型执行或重开并发。
  [[nodiscard]] Status UnloadDumpInfo();

  // 每次模型执行前刷新当前 step 到设备内存，供 AICPU dump kernel 计算 step 落盘目录
  Status UpdateStepId(uint64_t step_id, aclrtStream stream);

  // ========================================================================
  // 异常查询接口（与 V1 exception_dumper 接口保持一致）
  // ========================================================================
  bool GetOpDescInfo(const OpDescInfoId &op_id, ge::OpDescInfo &op_info) const;

  // ========================================================================
  // 生命周期管理
  // ========================================================================
  void Clear();

 private:
  // 首次加载和重开共用，不能与同一模型的反注册并发。
  [[nodiscard]] Status OpDebugRegister();

  // 按算子判定的纯 data dump 条件（全局 data dump 开关 && 算子命中 dump_list/opname_range），
  // 与 overflow 全局开关解耦，供 custom op 张量落盘等需区分"算子命中 data dump"与"仅 overflow 使能"的场景使用。
  bool IsTaskNeedDataDump(const GertModelTaskDesc &task_info) const;

  uint32_t model_id_;
  ModelDumpInfo model_info_{};
  bool need_clear_dfx_cache_{false};

  // opname_range 状态机（对齐 v1 DavinciModel::ResetDumpFsmState/SetDumpFsmState，
  // 每个模型持有一份，命中 [begin, end] 范围的 op 记入 dump_op_in_range_）
  std::unique_ptr<DumpOpRangeState> dump_op_range_state_;

  std::unique_ptr<DataDumpImpl> data_dump_impl_;
  std::unique_ptr<ExceptionDumpImpl> exception_impl_;
  std::unique_ptr<OverflowDumpImpl> overflow_impl_;
  std::unique_ptr<DumpOpImpl> dump_op_impl_;
};

}  // namespace dump
}  // namespace ge

#endif  // GE_FRAMEWORK_RUNTIME_DUMP_MODEL_DUMP_MANAGER_H_
