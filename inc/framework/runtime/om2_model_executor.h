/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef AIR_CXX_RUNTIME_V2_CORE_OM2_MODEL_EXECUTOR_H_
#define AIR_CXX_RUNTIME_V2_CORE_OM2_MODEL_EXECUTOR_H_
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include "graph/error_codes.h"
#include "exe_graph/runtime/runtime_tensor.h"
#include "ge_common/ge_common_api_types.h"
#include "common/ge_visibility.h"
#include "common/ge_common/ge_types.h"
#include "common/dynamic_aipp.h"
#include "framework/om2/model_data/gert_model_data.h"
#include "acl/acl_base_rt.h"

struct GertModelTaskDesc;

namespace gert {
struct GertModelData;
class RtSession;
class Allocators;

// Bundle 子模型共享的会话上下文。ACL OM2 Bundle 不构造 RtSession（其 stream/event/notify allocator 与
// ge:: 会话池均非静态 OM2 所需），会话仅以 (session_id + 外置变量 arena) 承载，避免 ACL OM2 实现库
// 反向依赖 ge_common_base / davinci_executor。session_id 为 0 表示未指定，由执行器自动分配。
// 契约：仅在 Load 调用期间有效（执行器读取后不留存），调用方需保证其存活期覆盖加载调用。
struct Om2SessionContext {
  uint64_t session_id = 0U;
  void *external_var_addr = nullptr;
  size_t external_var_size = 0U;
};

struct VISIBILITY_EXPORT Om2ModelLoadArg {
  int32_t device_id = -1;
  uint32_t model_id = 0U;
  void *work_ptr = nullptr;
  size_t work_size = 0U;
  void *weight_ptr = nullptr;
  size_t weight_size = 0U;
  int32_t priority = 0;
  const Om2SessionContext *session_ctx = nullptr;
  std::vector<ge::FileConstantMem> file_constant_mems;
  bool need_clear_dfx_cache = false;
  bool reuse_zero_copy = false;
  std::string om_path;
  std::string weight_path;
  // 调度模式：是否配置与配置值必须分别保存，禁止以模式值推断是否启用外部 RI 链路（显式 normal 也走外部 RI 路径）
  bool sch_mode_configured = false;
  int32_t sch_mode = 0;  // model schedule mode, 0: normal, 1: exclusive, only support om2 models
  // 借用的内存 allocator 集合，executor 加载时复制其共享持有关系并保活，SO 只接收不透明指针。
  // 调用方保证集合在 Load 调用期间有效；nullptr 使用图内 allocator。
  gert::Allocators *external_allocator = nullptr;
  // 动态模型借用的会话，透传给 pbody；调用方保证模型卸载前会话及其变量访问器始终有效。
  // session_ctx 优先提供会话 ID 和外置变量信息；未提供时沿用此会话的信息。
  gert::RtSession *rt_session = nullptr;
  // host 小输入合并拷贝阈值（字节），由 session 层读取 ge.exec.input_fusion_size 填充，0 表示关闭。
  uint64_t input_fusion_size = 0U;
};

struct Om2ModelRunArg {
  // 借用的本次 Main allocator 集合；nullptr 使用图内默认 allocator。
  // 集合及 allocator 须存活至关联流任务完成、相关内存块释放。
  gert::Allocators *external_allocator = nullptr;
};

class VISIBILITY_EXPORT Om2ModelExecutor {
 public:
  Om2ModelExecutor();
  ~Om2ModelExecutor();

  Om2ModelExecutor(const Om2ModelExecutor &) = delete;
  Om2ModelExecutor(Om2ModelExecutor &&) = delete;
  Om2ModelExecutor &operator=(const Om2ModelExecutor &) = delete;
  Om2ModelExecutor &operator=(Om2ModelExecutor &&) = delete;

  /// 新接口：直接从 GertModelData 加载（统一入口）
  ge::Status Load(const gert::GertModelData &model_data, const Om2ModelLoadArg &load_arg,
                  const uint64_t session_id) const;
  // nullptr preserves the default loading path; a specified loading stream is not supported yet.
  ge::Status Load(const gert::GertModelData &model_data, const Om2ModelLoadArg &load_arg, const uint64_t session_id,
                  void *stream) const;
  ge::Status Load(ge::ModelData &model_data, const Om2ModelLoadArg &load_arg, const uint64_t session_id) const;
  ge::Status Run(std::vector<gert::Tensor *> &inputs, std::vector<gert::Tensor *> &outputs,
                 const Om2ModelRunArg &run_arg) const;
  ge::Status RunAsync(void *const stream, std::vector<gert::Tensor *> &inputs, std::vector<gert::Tensor *> &outputs,
                      const Om2ModelRunArg &run_arg) const;
  ge::Status GetModelDescInfo(const std::vector<gert::GertTensorDesc> *&input_desc,
                              const std::vector<gert::GertTensorDesc> *&output_desc, bool new_model_desc = false) const;
  ge::Status GetModelAttrs(std::vector<std::string> &dynamic_output_shape) const;
  ge::Status GetDynamicBatchInfo(std::vector<std::vector<int64_t>> &dynamic_batch_info, int32_t &dynamic_type) const;
  ge::Status GetUserDesignateShapeOrder(std::vector<std::string> &user_designate_shape_order) const;
  ge::Status SetDynamicSize(const std::vector<uint64_t> &batch_num, int32_t dynamic_type);
  ge::Status GetCurrentShape(std::vector<int64_t> &batch_info, int32_t &dynamic_type) const;
  const std::vector<std::vector<int64_t>> &GetOriginInputDims() const;
  ge::Status GetOpAttr(std::map<std::string, std::map<std::string, std::string>> &op_attr_map) const;
  ge::Status GetOpDescInfo(uint32_t device_id, uint32_t stream_id, uint32_t task_id,
                           ge::OpDescInfo &op_desc_info) const;
  ge::Status GetAippInfo(uint32_t index, ge::AippConfigInfo &aipp_info) const;
  ge::Status GetAippType(uint32_t index, ge::InputAippType &aipp_type, size_t &aipp_data_index) const;
  ge::Status GetOrigInputInfo(uint32_t index, ge::OriginInputInfo &orig_input_info) const;
  ge::Status GetAllAippInputOutputDims(uint32_t index, std::vector<ge::InputOutputDims> &input_dims,
                                       std::vector<ge::InputOutputDims> &output_dims) const;
  ge::Status GetBatchInfoSize(size_t &shape_count) const;
  ge::Status SetDynamicAippData(void *dynamic_input_addr, const uint64_t length,
                                const std::vector<kAippDynamicBatchPara> &aipp_batch_para,
                                const kAippDynamicPara &aipp_parms);
  void *GetModelDumpManager() const;
  bool IsDynamicModel() const;
  // Online dynamic IO preserves caller placement; kernels perform any required transfers.
  ge::Status RunDynamicOnline(void *stream, const std::vector<gert::Tensor> &inputs, std::vector<gert::Tensor> &outputs,
                              gert::Allocators *external_allocators) const;
  uint32_t GetModelId() const;
  uint64_t GetStepId() const;
  aclrtStream GetOrCreateProfStream();
  uint64_t SessionId() const;
  ge::Status UpdateFmMemBases(const uintptr_t mem_base, const size_t size);
  ge::Status SetStreamPriority(const int32_t priority);
  ge::Status GetStreamPriority(int32_t *priority) const;
  // profiling 能力由 executor 直接持有（不依赖 libom2_dump.so）
  ge::Status ReportProfilingRunInfoPreprocess(uint64_t model_id, uint64_t step_id, aclrtStream stream) const;
  ge::Status ReportProfilingRunInfoPostprocess(uint64_t model_id, uint64_t step_id, aclrtStream stream) const;
  void SaveProfilingTaskInfo(const GertModelTaskDesc &task_info) const;
  ge::Status ReportModelBaseInfo(const struct GertModelBaseInfo *info);
  void RecordHcclLoadedTask(void *task);
  std::vector<void *> TakeHcclLoadedTasks();

 private:
  class Impl;
  std::unique_ptr<Impl> impl_;
};

using Om2ModelExecutorPtr = std::shared_ptr<Om2ModelExecutor>;

VISIBILITY_EXPORT ge::Status LoadOm2DataFromFile(const std::string &model_path, ge::ModelData &model_data);
VISIBILITY_EXPORT ge::Status GetOm2MemAndWeightSize(const std::string &model_path, size_t &work_size,
                                                    size_t &internal_weight_size);
VISIBILITY_EXPORT ge::Status GetOm2MemAndWeightSize(const void *model_data, size_t model_size, size_t &work_size,
                                                    size_t &internal_weight_size);
VISIBILITY_EXPORT ge::Status GetOm2WorkspaceSize(const std::string &model_path, bool query_zero_copy_size,
                                                 size_t &work_size, size_t &zero_copy_size);
VISIBILITY_EXPORT ge::Status GetOm2WorkspaceSize(const void *model_data, size_t model_size, bool query_zero_copy_size,
                                                 size_t &work_size, size_t &zero_copy_size);
VISIBILITY_EXPORT ge::Status GetOm2ModelMetadata(const std::string &model_path,
                                                 std::vector<gert::GertTensorDesc> &input_desc,
                                                 std::vector<gert::GertTensorDesc> &input_desc_v2,
                                                 std::vector<gert::GertTensorDesc> &output_desc,
                                                 std::vector<gert::GertTensorDesc> &output_desc_v2);
VISIBILITY_EXPORT ge::Status GetOm2ModelMetadata(const void *model_data, size_t model_size,
                                                 std::vector<gert::GertTensorDesc> &input_desc,
                                                 std::vector<gert::GertTensorDesc> &input_desc_v2,
                                                 std::vector<gert::GertTensorDesc> &output_desc,
                                                 std::vector<gert::GertTensorDesc> &output_desc_v2);
VISIBILITY_EXPORT std::unique_ptr<Om2ModelExecutor> LoadOm2ExecutorFromData(ge::ModelData &model_data,
                                                                            const Om2ModelLoadArg &load_arg,
                                                                            ge::graphStatus &error_code);
VISIBILITY_EXPORT std::unique_ptr<Om2ModelExecutor> LoadOm2ExecutorFromBundleData(const void *model_data,
                                                                                  size_t model_size, size_t model_index,
                                                                                  const Om2ModelLoadArg &load_arg,
                                                                                  ge::graphStatus &error_code);
VISIBILITY_EXPORT ge::Status IsOm2Model(const void *data, size_t size, bool &is_support);
VISIBILITY_EXPORT ge::Status IsOm2Model(const char *file_path, bool &is_support);
VISIBILITY_EXPORT ge::Status GetOm2BundleInfo(const void *data, size_t size,
                                              std::vector<std::pair<size_t, size_t>> &model_sizes, size_t &var_size);
// lightweight check whether om2 model is static graph (dynamic_type == FIXED), only reads model_meta.json
}  // namespace gert

#endif  // AIR_CXX_RUNTIME_V2_CORE_OM2_MODEL_EXECUTOR_H_
