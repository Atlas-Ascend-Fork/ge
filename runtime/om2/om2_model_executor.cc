/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include <algorithm>
#include <atomic>
#include <cinttypes>
#include <cstddef>
#include <mutex>
#include <new>
#include <string>
#include <fstream>
#include <regex>
#include <sstream>
#include "ge_common/api_error_codes.h"
#include <sys/syscall.h>
#include <unistd.h>
#include "acl/acl_rt.h"
#include "registry/op_impl_space_registry_v2.h"
#include "framework/om2/model_api/om2_model_api.h"
#include "framework/runtime/mem_allocator.h"
#include "framework/runtime/gert_model/gert_model_executor_callbacks.h"
#include "framework/runtime/dump/model_dump_c_api.h"
#include "framework/runtime/dump/profiling_impl.h"
#include "framework/common/framework_types_internal.h"
#include "om2_dfx_loader.h"
#include "om2_dynamic_loader.h"
#include "framework/common/taskdown_common.h"
#include "runtime/om2_model_executor.h"
#include "common/checker.h"
#include "mmpa/mmpa_api.h"
#include "../../inc/framework/runtime/om2_context.h"
#include "graph/utils/type_utils_inner.h"
#include "graph/custom_op_factory.h"
#include "graph_metadef/common/ge_common/util.h"
#include "rt_external_mem.h"
#include "rt_external_stream.h"
#include "common/compile_profiling/ge_call_wrapper.h"
#include "file_const_loader.h"
#include "om2_args_handler.h"
#include "om2_external_weight_manager.h"
#include "om2_file_utils.h"
#include "om2_hccl_host_services.h"
#include "om2_malloc_helper.h"
#include "om2_rt_var_manager.h"
#include "framework/common/gert_model_data_deserialize.h"
#include "framework/common/gert_model_data_utils.h"
#include "framework/common/json_file.h"
#include <fstream>
#include <vector>

namespace gert {
namespace {
constexpr size_t kMaxErrorStringLen = 128U;
constexpr size_t FILE_MAGIC_HEADER_SIZE = 4U;
constexpr uint8_t OM2_MAGIC[] = {0x50, 0x4B, 0x03, 0x04};

using LoadFunc = int (*)(const struct GertModelLoadConfig *config, GertModelHandle *model_handle,
                         struct GertModelLoadOutput *output);
using RunFunc = int (*)(GertModelHandle model_handle, const struct GertModelRunConfig *config,
                        struct GertModelRunOutput *output);
using RunAsyncFunc = int (*)(GertModelHandle model_handle, aclrtStream stream, const struct GertModelRunConfig *config,
                             struct GertModelRunOutput *output);
using UnloadFunc = int (*)(GertModelHandle model_handle, const struct GertModelUnloadConfig *config,
                           struct GertModelUnloadOutput *output);
using RefreshFeatureMapFunc = int (*)(GertModelHandle model_handle, uintptr_t base_addr);
using GetStreamNumFunc = uint64_t (*)();
using GetStreamDescFunc = int32_t (*)(uint32_t *, uint64_t, void *);

constexpr int32_t kOm2StreamPriorityMin = 0;
constexpr int32_t kOm2StreamPriorityMax = 7;

struct CustSharedLibInfo {
  std::string so_file;
  int32_t so_fd = -1;
  void *so_handle = nullptr;
};

struct RunModelInfo {
  std::string so_file;
  int32_t so_fd = -1;
  ge::JsonFile op_attr_json;
  void *so_handle = nullptr;
  std::string model_name;
  std::string root_graph_name;
  std::vector<CustSharedLibInfo> cust_shared_libs;
  GertModelHandle model_handle = nullptr;
  rtModel_t rt_model_handle = nullptr;
  LoadFunc load_func = nullptr;
  UnloadFunc unload_func = nullptr;
  RunFunc run_func = nullptr;
  RunAsyncFunc run_async_func = nullptr;
  RefreshFeatureMapFunc refresh_feature_map_func = nullptr;
  GetStreamNumFunc get_stream_num_func = nullptr;
  GetStreamDescFunc get_stream_desc_func = nullptr;
  int32_t load_priority = 0;
  // executor 所有的外部 RI（调度模式特性创建并注入模型 SO）：模型 SO 仅借用不销毁，卸载期由 executor 释放
  aclmdlRI external_rt_model = nullptr;
};

struct ModelMetaInfo {
  size_t work_size = 0U;
  size_t zero_copy_size = 0U;
  std::vector<gert::GertTensorDesc> input_desc;
  std::vector<gert::GertTensorDesc> output_desc;
  std::vector<gert::GertTensorDesc> input_desc_v2;
  std::vector<gert::GertTensorDesc> output_desc_v2;
  std::vector<std::vector<int64_t>> dynamic_batch_info;
  int32_t dynamic_type = 0;
  std::vector<std::string> dynamic_output_shape;
  std::vector<std::string> user_designate_shape_order;
  std::vector<std::vector<int64_t>> origin_input_dims;  // 原始shape（含-1标识动态轴）
};

struct KernelBinInfo {
  std::string file;
  ge::ReadonlyByteBuffer data;
  size_t data_size;
};

struct ClassifiedConstItems {
  std::vector<Om2ConstItem> internal_consts;
  std::vector<Om2ConstItem> host_internal_consts;
  std::vector<Om2ConstItem> combined_consts;
  std::vector<Om2ConstItem> individual_consts;
  size_t max_index = 0U;
};

std::pair<std::string, std::string> ExtractParentDirAndFileName(const std::string &abs_path) {
  if (abs_path.empty()) {
    return {"", ""};
  }
  size_t last_slash = abs_path.find_last_of('/');
  if (last_slash == std::string::npos) {
    return {"", abs_path};
  }
  if (last_slash == 0) {
    return {"/", abs_path.substr(1)};
  }
  return {abs_path.substr(0, last_slash + 1), abs_path.substr(last_slash + 1)};
}

void CloseMemFd(int32_t &fd) {
  if (fd >= 0) {
    (void)mmClose(fd);
    fd = -1;
  }
}

ge::Status CreateSoMemFd(const std::string &file_name, const void *data, const size_t size, std::string &fd_path,
                         int32_t &fd) {
  GE_ASSERT_NOTNULL(data);
  GE_ASSERT_TRUE(size > 0U);
  CloseMemFd(fd);

  const auto short_name = ExtractParentDirAndFileName(file_name).second;
  fd = static_cast<int32_t>(syscall(__NR_memfd_create, short_name.c_str(), 0));
  GE_ASSERT_TRUE(fd >= 0, "[OM2][Create][MemFd] Failed, file=%s", file_name.c_str());
  GE_DISMISSABLE_GUARD(memfd_cleanup, [&fd]() { CloseMemFd(fd); });

  const auto write_count = mmWrite(fd, const_cast<void *>(data), size);
  GE_ASSERT_TRUE(write_count == static_cast<mmSsize_t>(size),
                 "[OM2][Write][MemFd] Failed, file=%s, size=%zu, write_count=%lld", file_name.c_str(), size,
                 static_cast<long long>(write_count));
  GE_ASSERT_TRUE(lseek(fd, 0, SEEK_SET) >= 0, "[OM2][Seek][MemFd] Failed, file=%s", file_name.c_str());

  fd_path = "/proc/" + std::to_string(getpid()) + "/fd/" + std::to_string(fd);
  GE_DISMISS_GUARD(memfd_cleanup);
  return ge::SUCCESS;
}

uint64_t GetNextSessionId() {
  static std::atomic<uint64_t> atomic_session_id(0);
  return atomic_session_id.fetch_add(1);
}

uint64_t ResolveSessionId(const Om2ModelLoadArg &load_arg) {
  if ((load_arg.session_ctx != nullptr) && (load_arg.session_ctx->session_id != 0U)) {
    return load_arg.session_ctx->session_id;
  }
  return GetNextSessionId();
}

// dump config 必须在模型加载前解析：CreateDumpManager / SetModelDumpInfo 依赖 dump 侧全局配置已就绪。
// 每个模型加载入口（单模型、Bundle 子模型）都须调用，否则该模型的数据 dump 与溢出检测均不生效。
void ParseDumpConfigBeforeLoad() {
  if (Om2DfxApi::Instance().ParseDumpConfig() != ge::SUCCESS) {
    GELOGW("ModelDumpManager::ParseDumpConfig failed, dump may not work.");
  }
}

ge::Status RtMallocBuffer(size_t size, void *&ptr) {
  ptr = nullptr;
  if (size == 0U) {
    return ge::SUCCESS;
  }
  const auto rt_ret = Om2Malloc(&ptr, size, RT_MEMORY_HBM, 0);
  if (rt_ret != ACL_SUCCESS) {
    GELOGE(ge::FAILED, "[OM2][Alloc] aclrtMalloc failed, size=%zu, rt_ret=%u", size, rt_ret);
    return ge::FAILED;
  }
  return ge::SUCCESS;
}

ge::Status RtMemcpyH2D(void *dst, size_t dst_size, const void *src, size_t size) {
  if (size == 0U) {
    return ge::SUCCESS;
  }
  const auto rt_ret = aclrtMemcpy(dst, dst_size, src, size, ACL_MEMCPY_HOST_TO_DEVICE);
  if (rt_ret != ACL_SUCCESS) {
    GELOGE(ge::FAILED, "[OM2][Memcpy] rtMemcpy H2D failed, size=%zu, rt_ret=%u", size, rt_ret);
    return ge::FAILED;
  }
  return ge::SUCCESS;
}

void ParseOpAttrJsonToMapInternal(const ge::JsonFile &op_attr_json,
                                  std::map<std::string, std::map<std::string, std::string>> &attr_map) {
  attr_map.clear();
  if (!op_attr_json.IsValid()) {
    return;
  }

  const auto &json_data = op_attr_json.Raw();
  if (!json_data.is_object()) {
    GELOGW("[OM2] op_attr.json root is not an object");
    return;
  }

  for (const auto &[op_name, op_value] : json_data.items()) {
    if (!op_value.is_object()) {
      continue;
    }
    const ge::JsonFile op_obj(op_value);

    for (const auto &[attr_name, attr_value] : op_obj.Raw().items()) {
      if (!attr_value.is_object()) {
        continue;
      }
      const ge::JsonFile attr_obj(attr_value);

      std::string type;
      if (!attr_obj.Get("type", type)) {
        continue;
      }

      ge::JsonFile value_json;
      if (!attr_obj.Get("value", value_json)) {
        continue;
      }

      try {
        std::string value_str;
        if (type == "LIST_STRING") {
          const auto value_array = value_json.Raw().get<std::vector<std::string>>();
          for (const auto &s : value_array) {
            value_str += "[" + std::to_string(s.size()) + "]" + s;
          }
        } else {
          value_str = value_json.Dump(false);
        }
        attr_map[op_name][attr_name] = value_str;
      } catch (const std::exception &e) {
        GELOGW("[OM2] Failed to serialize attr value for op[%s] attr[%s]: %s", op_name.c_str(), attr_name.c_str(),
               e.what());
      }
    }
  }
}

ge::Status ParseConstItems(const gert::GertModelDataConstantsConfig &config, std::vector<Om2ConstItem> &const_items,
                           size_t &internal_weight_size) {
  const_items.clear();
  internal_weight_size = config.internal_weight_size;

  const size_t const_num = config.consts.size();
  std::vector<char> seen_indices(const_num, 0);
  for (const auto &meta : config.consts) {
    GE_ASSERT_NOTNULL(meta, "[OM2][Check] Constants config contains a null const meta entry.");
    Om2ConstItem const_item;
    const_item.index = meta->index;
    if ((const_item.index >= const_num) || (seen_indices[const_item.index] != 0)) {
      GELOGE(ACL_ERROR_GE_PARAM_INVALID,
             "[OM2][Check] Invalid const index %zu in constants config, expect unique value in [0, %zu).",
             const_item.index, const_num);
      return ACL_ERROR_GE_PARAM_INVALID;
    }
    seen_indices[const_item.index] = 1;
    const_item.type = gert::GertGetStr(meta->type);
    const auto placement = GetGertModelConstPlacement(*meta);
    GE_ASSERT_TRUE((placement == GertModelDataConstPlacement::kUnspecified) ||
                   (placement == GertModelDataConstPlacement::kDevice) ||
                   (placement == GertModelDataConstPlacement::kHost));
    const_item.is_host = placement == GertModelDataConstPlacement::kHost;
    GE_ASSERT_TRUE(!const_item.is_host || (const_item.type == "INTERNAL"),
                   "[OM2] Host external weights are not supported yet");
    GE_ASSERT_TRUE((meta->offset >= 0) && (meta->size >= 0));
    const_item.file_name = gert::GertGetStr(meta->file_name);
    if (const_item.type != "INTERNAL") {
      GE_ASSERT_TRUE(!const_item.file_name.empty());
    }
    const_item.offset = static_cast<size_t>(meta->offset);
    const_item.size = static_cast<size_t>(meta->size);
    const_items.emplace_back(const_item);
  }

  return ge::SUCCESS;
}

ge::Status ClassifyConstItems(const std::vector<Om2ConstItem> &const_items, ClassifiedConstItems &classified_items) {
  classified_items = ClassifiedConstItems();
  for (const auto &const_item : const_items) {
    classified_items.max_index = std::max(classified_items.max_index, const_item.index);
    if (const_item.type == "INTERNAL") {
      auto &items = const_item.is_host ? classified_items.host_internal_consts : classified_items.internal_consts;
      items.emplace_back(const_item);
      continue;
    }
    if (const_item.type == "COMBINED") {
      classified_items.combined_consts.emplace_back(const_item);
      continue;
    }
    if (const_item.type == "INDIVIDUAL") {
      classified_items.individual_consts.emplace_back(const_item);
      continue;
    }
    GELOGE(ge::FAILED, "[OM2][Check] Unsupported const type, type=%s", const_item.type.c_str());
    return ge::FAILED;
  }
  GE_ASSERT_TRUE(classified_items.host_internal_consts.empty() || classified_items.internal_consts.empty(),
                 "[OM2] Mixed Host/Device INTERNAL constants are not supported yet");
  return ge::SUCCESS;
}

// 按 INTERNAL 常量的 file_name 查找常量数据源（多个 INTERNAL 共享同一数据文件，如 constant_0）
ge::Status FindInternalWeightBuf(const gert::GertModelData &om2_data,
                                 const gert::GertModelDataConstantsConfig &constants_config,
                                 ge::ReadonlyByteBuffer &weight_buf, size_t &weight_data_size) {
  weight_data_size = 0U;
  bool has_internal_const = false;
  std::string internal_file_name;
  for (const auto &const_meta : constants_config.consts) {
    GE_ASSERT_NOTNULL(const_meta, "[OM2][Check] Constants config contains a null const meta entry.");
    if ((std::string(gert::GertGetStr(const_meta->type)) == "INTERNAL") &&
        (GetGertModelConstPlacement(*const_meta) != GertModelDataConstPlacement::kHost)) {
      has_internal_const = true;
      internal_file_name = gert::GertGetStr(const_meta->file_name);
      break;
    }
  }
  if (!has_internal_const) {
    return ge::SUCCESS;
  }
  GE_ASSERT_TRUE(!internal_file_name.empty(), "[OM2][Check] INTERNAL const is missing file_name in constants config.");
  GE_ASSERT_NOTNULL(om2_data.constants, "[om2] constants is null");
  const auto &constants_data = om2_data.constants->constants_data;
  const auto data_it =
      std::find_if(constants_data.begin(), constants_data.end(),
                   [&internal_file_name](const std::unique_ptr<gert::GertModelDataFile> &slot) {
                     return (slot != nullptr) && (std::string(gert::GertGetStr(slot->file_name)) == internal_file_name);
                   });
  if (data_it == constants_data.end()) {
    const std::string reason = "Constants data file [" + internal_file_name + "] not found in ZIP archive";
    REPORT_PREDEFINED_ERR_MSG("E10059", std::vector<const char *>({"stage", "reason"}),
                              std::vector<const char *>({"Loading constants data from the OM2 model", reason.c_str()}));
    GELOGE(ACL_ERROR_GE_PARAM_INVALID, "[OM2][Check] Constants data [%s] not found.", internal_file_name.c_str());
    return ACL_ERROR_GE_PARAM_INVALID;
  }
  weight_buf = ge::ReadonlyByteBuffer(data_it->get()->data.get(), ge::ConditionalDeleter{false});
  weight_data_size = static_cast<size_t>(data_it->get()->data_size);
  return ge::SUCCESS;
}

// 按 model_meta.var_weight_file_name 查找变量初始数据块（与 FindInternalWeightBuf 同一套按名匹配机制：
// Bundle 反序列化把目标子模型放在 [model_index]，按下标访问会漂移，按名查找天然免疫）。
// 名字为空表示本模型无初始数据块，输出保持空。
ge::Status FindVarWeightBuf(const gert::GertModelData &om2_data, const gert::GertModelDataModelMeta &model_meta,
                            ge::ReadonlyByteBuffer &var_weight_buf, uint64_t &var_weight_size) {
  const std::string var_file_name = gert::GertGetStr(model_meta.var_weight_file_name);
  if (var_file_name.empty()) {
    return ge::SUCCESS;
  }
  GE_ASSERT_NOTNULL(om2_data.variables, "[om2] variables is null");
  const auto &var_weight_data = om2_data.variables->var_weight_data;
  const auto data_it =
      std::find_if(var_weight_data.begin(), var_weight_data.end(),
                   [&var_file_name](const std::unique_ptr<gert::GertModelDataFile> &slot) {
                     return (slot != nullptr) && (std::string(gert::GertGetStr(slot->file_name)) == var_file_name);
                   });
  if (data_it == var_weight_data.end()) {
    const std::string reason = "Variable weight file [" + var_file_name + "] not found in ZIP archive";
    REPORT_PREDEFINED_ERR_MSG(
        "E10059", std::vector<const char *>({"stage", "reason"}),
        std::vector<const char *>({"Loading variable weights from the OM2 model", reason.c_str()}));
    GELOGE(ACL_ERROR_GE_PARAM_INVALID, "[OM2][Check] Variable weight data [%s] not found.", var_file_name.c_str());
    return ACL_ERROR_GE_PARAM_INVALID;
  }
  var_weight_buf = ge::ReadonlyByteBuffer(data_it->get()->data.get(), ge::ConditionalDeleter{false});
  var_weight_size = data_it->get()->data_size;
  return ge::SUCCESS;
}

std::vector<gert::GertTensorDesc> DeepCopyGertTensorDescs(const std::vector<gert::GertTensorDesc> &srcs) {
  std::vector<gert::GertTensorDesc> dsts;
  dsts.reserve(srcs.size());
  for (const auto &src : srcs) {
    dsts.emplace_back(gert::MakeGertTensorDesc(src));
  }
  return dsts;
}

std::vector<std::string> UniquePtrStrVecToStringVec(const std::vector<std::unique_ptr<char[]>> &srcs) {
  std::vector<std::string> dsts;
  dsts.reserve(srcs.size());
  for (const auto &src : srcs) {
    dsts.emplace_back(gert::GertGetStr(src));
  }
  return dsts;
}

GertModelLoadCallbacks CreateGertModelLoadCallbacks() {
  GertModelLoadCallbacks callbacks{.struct_size = sizeof(GertModelLoadCallbacks),
                                   .report_model_base_info = ReportModelBaseInfo,
                                   .launch_func = GertModelLaunchTask,
                                   .lock_bin_handle_store = LockBinHandleStore,
                                   .unlock_bin_handle_store = UnlockBinHandleStore,
                                   .query_bin_handle_from_store = QueryBinHandleFromStore,
                                   .save_bin_handle_to_store = SaveBinHandleToStore,
                                   .release_bin_handle_from_store = ReleaseBinHandleFromStore,
                                   .hccl_load_task = gert::HcclHostLoadTask,
                                   .create_args_handler = GertOm2ArgsHandlerCreate,
                                   .destroy_args_handler = GertOm2ArgsHandlerDestroy};
  return callbacks;
}

// profiling run info 回调：由 executor 本地实现（profiling 不依赖 libom2_dump.so），
// 经 GertModelRunCallbacks 传给模型 SO，由模型 SO 在 Run/RunAsync 前后回调。
int32_t ReportRunInfoPreprocess(void *instance_handle, const GertModelRunReportInfo *info) {
  if ((instance_handle == nullptr) || (info == nullptr)) {
    return 0;
  }
  auto *executor = static_cast<Om2ModelExecutor *>(instance_handle);
  void *stream_raw = (info->is_async != 0U) ? info->stream : static_cast<void *>(executor->GetOrCreateProfStream());
  (void)executor->ReportProfilingRunInfoPreprocess(info->model_id, executor->GetStepId(),
                                                   static_cast<aclrtStream>(stream_raw));
  return 0;
}

int32_t ReportRunInfoPostprocess(void *instance_handle, const GertModelRunReportInfo *info) {
  if ((instance_handle == nullptr) || (info == nullptr)) {
    return 0;
  }
  auto *executor = static_cast<Om2ModelExecutor *>(instance_handle);
  void *stream_raw = (info->is_async != 0U) ? info->stream : static_cast<void *>(executor->GetOrCreateProfStream());
  (void)executor->ReportProfilingRunInfoPostprocess(info->model_id, executor->GetStepId(),
                                                    static_cast<aclrtStream>(stream_raw));
  return 0;
}

// GertModelVarContext 的两个回调适配：ABI 要的是收 void* 句柄的 C 链接自由函数，
// 容器只提供成员函数，故在此转发。ge::SUCCESS == 0 与回调"0 表示成功"的约定一致，
// 非 0 的失败码原样透传。
int32_t VarCtxGetVarAddr(void *var_manager_handle, GertVarDesc *desc) {
  if ((var_manager_handle == nullptr) || (desc == nullptr)) {
    return -1;
  }
  auto *manager = static_cast<Om2RTVarManager *>(var_manager_handle);
  return static_cast<int32_t>(manager->GetVarAddr(*desc));
}

int32_t VarCtxCommitVarData(void *var_manager_handle, GertVarCommit *commit) {
  if ((var_manager_handle == nullptr) || (commit == nullptr)) {
    return -1;
  }
  auto *manager = static_cast<Om2RTVarManager *>(var_manager_handle);
  return static_cast<int32_t>(manager->CommitVarData(*commit));
}
}  // namespace

class Om2ModelExecutor::Impl {
 public:
  ge::Status LoadFromOm2ModelData(const gert::GertModelData &om2_data, ge::ReadonlyByteBuffer &weight_buf,
                                  std::vector<KernelBinInfo> &kernel_bin_info) {
    has_model_ = false;
    ReleaseSharedLibs();
    run_model_info_ = RunModelInfo();
    model_meta_info_ = ModelMetaInfo();
    aipp_infos_.clear();
    internal_weight_data_size_ = 0U;
    weight_buf.reset(nullptr);
    kernel_bin_info.clear();

    GE_ASSERT_TRUE(!om2_data.models.empty(), "[OM2] models are empty");
    const auto &unit = *om2_data.models[0];
    GE_ASSERT_NOTNULL(unit.model_meta, "[OM2] model_meta is null");
    GE_ASSERT_NOTNULL(unit.runtime, "[OM2] program_body is null");
    GE_ASSERT_NOTNULL(unit.constants_config, "[OM2] constants_config is null");
    GE_ASSERT_NOTNULL(om2_data.kernels, "[om2] kernels is null");
    GE_ASSERT_NOTNULL(om2_data.custom_ops, "[om2] custom_ops is null");
    GE_ASSERT_SUCCESS(LoadModelMetaFromStruct(*unit.model_meta));
    has_model_ = true;

    GE_ASSERT_SUCCESS(BuildKernelBinInfoFromStruct(om2_data.kernels->binaries, kernel_bin_info));

    // Add custom kernel binaries
    GE_ASSERT_SUCCESS(BuildKernelBinInfoFromStruct(om2_data.custom_ops->binaries, kernel_bin_info));

    // dlopen custom kernel shared libraries
    for (const auto &kb : om2_data.custom_ops->libraries) {
      CustSharedLibInfo so_info;
      GE_ASSERT_SUCCESS(CreateSoMemFd(gert::GertGetStr(kb->file_name), kb->data.get(), kb->data_size, so_info.so_file,
                                      so_info.so_fd));
      // 仅动态 pbody 需要通过全局符号恢复 CustomOpFactory。
      const auto flags =
          MMPA_RTLD_NOW | (GetGertModelExecutionType(unit) == GertModelExecutionType::kDynamic ? MMPA_RTLD_GLOBAL : 0);
      so_info.so_handle = mmDlopen(so_info.so_file.c_str(), flags);
      if (so_info.so_handle == nullptr) {
        CloseMemFd(so_info.so_fd);
        const char_t *error = mmDlerror();
        error = (error == nullptr) ? "" : error;
        GELOGE(ge::FAILED, "[OM2][Invoke][DlOpen] Failed to load so, path = [%s], error = [%s]",
               so_info.so_file.c_str(), error);
        return ge::FAILED;
      }
      run_model_info_.cust_shared_libs.emplace_back(so_info);
    }

    GE_ASSERT_SUCCESS(LoadSoFromBuffer(unit.runtime->so_artifact));
    GE_ASSERT_TRUE(!run_model_info_.so_file.empty(), "[OM2] Om2 compiled so not found in GertModelData.");

    // Set up op_attr_json
    if (unit.op_attr_json != nullptr) {
      const std::string op_attr_str(gert::GertGetStr(unit.op_attr_json));
      run_model_info_.op_attr_json =
          ge::JsonFile(reinterpret_cast<const uint8_t *>(op_attr_str.data()), op_attr_str.size());
      if (!run_model_info_.op_attr_json.IsValid()) {
        GELOGW("[OM2] op_attr.json is not valid, using empty json content.");
        run_model_info_.op_attr_json = ge::JsonFile(ge::JsonFile::json::object());
      }
    }

    GE_CHK_STATUS_RET_NOLOG(
        FindInternalWeightBuf(om2_data, *unit.constants_config, weight_buf, internal_weight_data_size_));

    return ge::SUCCESS;
  }

  ge::Status CheckExternalWorkSize(const Om2ModelLoadArg &load_arg) const {
    if (load_arg.work_ptr == nullptr) {
      return ge::SUCCESS;
    }
    // The generated pbody receives only work_ptr, so executor must validate the user-provided buffer size first.
    // 与 OM1（DavinciModel::InitFeatureMapAndP2PMem）口径对齐：零拷贝区仅承载执行期地址刷新的输入输出，
    // 不会被实际访问，固定按 work_size - zero_copy_size 校验，不随 reuse_zero_copy 模式变化。
    const size_t required_work_size = model_meta_info_.work_size - model_meta_info_.zero_copy_size;
    if (load_arg.work_size < required_work_size) {
      GELOGE(ACL_ERROR_GE_PARAM_INVALID,
             "[OM2][Check] External workspace size[%zu] is smaller than required size[%zu]. work_size[%zu], "
             "zero_copy_size[%zu].",
             load_arg.work_size, required_work_size, model_meta_info_.work_size, model_meta_info_.zero_copy_size);
      return ACL_ERROR_GE_PARAM_INVALID;
    }
    return ge::SUCCESS;
  }

 private:
  ge::Status LoadModelMetaFromStruct(const gert::GertModelDataModelMeta &meta) {
    run_model_info_.model_name = gert::GertGetStr(meta.model_name);
    run_model_info_.root_graph_name = run_model_info_.model_name;
    model_meta_info_.work_size = meta.work_size;
    GE_ASSERT_TRUE(meta.zero_copy_size >= 0, "[OM2][Check] Invalid zero_copy_size=%ld.", meta.zero_copy_size);
    const auto zero_copy_size = static_cast<size_t>(meta.zero_copy_size);
    GE_ASSERT_TRUE(zero_copy_size <= meta.work_size,
                   "[OM2][Check] zero_copy_size exceeds work_size, zero_copy_size=%zu, work_size=%zu.", zero_copy_size,
                   meta.work_size);
    model_meta_info_.zero_copy_size = zero_copy_size;
    model_meta_info_.dynamic_batch_info = meta.dynamic_batch_info;
    model_meta_info_.dynamic_type = static_cast<int32_t>(meta.dynamic_type);
    model_meta_info_.dynamic_output_shape = UniquePtrStrVecToStringVec(meta.dynamic_output_shape);
    model_meta_info_.user_designate_shape_order = UniquePtrStrVecToStringVec(meta.user_designate_shape_order);
    model_meta_info_.input_desc = DeepCopyGertTensorDescs(meta.input_desc);
    model_meta_info_.input_desc_v2 = DeepCopyGertTensorDescs(meta.input_desc_v2);
    model_meta_info_.origin_input_dims = meta.origin_input_dims;
    model_meta_info_.output_desc = DeepCopyGertTensorDescs(meta.output_desc);
    model_meta_info_.output_desc_v2 = DeepCopyGertTensorDescs(meta.output_desc_v2);
    aipp_infos_.clear();
    aipp_infos_.reserve(meta.aipp_infos.size());
    for (const auto &aipp : meta.aipp_infos) {
      if (aipp != nullptr) {
        aipp_infos_.push_back(gert::MakeGertModelDataAippMeta(*aipp));
      } else {
        aipp_infos_.push_back(std::make_unique<gert::GertModelDataAippMeta>());
      }
    }
    return ge::SUCCESS;
  }

  ge::Status BuildKernelBinInfoFromStruct(const std::vector<std::unique_ptr<gert::GertModelDataFile>> &kernels,
                                          std::vector<KernelBinInfo> &info) const {
    for (const auto &k : kernels) {
      KernelBinInfo bin_info;
      bin_info.file = gert::GertGetStr(k->file_name);
      // 创建非拥有引用：指向 GertModelDataFile::data 的内部缓冲区。生命周期约束：调用方必须保证
      // GertModelData 在 kernel 二进制使用期间存活。当前调用链 LoadOm2Graph → LoadModel →
      // executor->Load(model_data, ...) 中 model_data 经 const & 传递、指向 GeRootModel 持有的
      // shared_ptr，故只要 GeRootModel 存活（通常是整个 Session 生命周期）数据就安全。
      if (k->data != nullptr) {
        bin_info.data = ge::ReadonlyByteBuffer(k->data.get(), ge::ConditionalDeleter{false});
        bin_info.data_size = k->data_size;
      } else {
        bin_info.data_size = 0U;
      }
      info.push_back(std::move(bin_info));
    }
    return ge::SUCCESS;
  }

  ge::Status LoadSoFromBuffer(const gert::GertModelDataFile &so) {
    if (so.data == nullptr || so.data_size == 0U || gert::GertGetStr(so.file_name)[0] == '\0') {
      GELOGE(ge::FAILED, "[OM2] SO artifact data or file_name is empty.");
      return ge::FAILED;
    }
    GE_ASSERT_SUCCESS(CreateSoMemFd(gert::GertGetStr(so.file_name), so.data.get(), so.data_size,
                                    run_model_info_.so_file, run_model_info_.so_fd));
    return ge::SUCCESS;
  }

 public:
  ge::Status LoadSharedObject() {
    GELOGI("[OM2] Begin loading so file %s", run_model_info_.so_file.c_str());
    GE_ASSERT_TRUE(!run_model_info_.so_file.empty());
    run_model_info_.so_handle = mmDlopen(run_model_info_.so_file.c_str(), MMPA_RTLD_NOW);
    if (run_model_info_.so_handle == nullptr) {
      const char_t *error = mmDlerror();
      error = (error == nullptr) ? "" : error;
      GELOGE(ge::FAILED, "[OM2][Invoke][DlOpen] Failed to load so, path = [%s], error = [%s]",
             run_model_info_.so_file.c_str(), error);
      return ge::FAILED;
    }
    return ge::SUCCESS;
  }

  ge::Status ResolveSymbols() {
    GE_ASSERT_TRUE(run_model_info_.so_handle != nullptr);
    run_model_info_.load_func = reinterpret_cast<LoadFunc>(mmDlsym(run_model_info_.so_handle, "GertModelLoad"));
    GE_ASSERT_NOTNULL(run_model_info_.load_func);
    run_model_info_.unload_func = reinterpret_cast<UnloadFunc>(mmDlsym(run_model_info_.so_handle, "GertModelUnload"));
    GE_ASSERT_NOTNULL(run_model_info_.unload_func);
    run_model_info_.run_func = reinterpret_cast<RunFunc>(mmDlsym(run_model_info_.so_handle, "GertModelRun"));
    GE_ASSERT_NOTNULL(run_model_info_.run_func);
    run_model_info_.run_async_func =
        reinterpret_cast<RunAsyncFunc>(mmDlsym(run_model_info_.so_handle, "GertModelRunAsync"));
    GE_ASSERT_NOTNULL(run_model_info_.run_async_func);
    run_model_info_.refresh_feature_map_func =
        reinterpret_cast<RefreshFeatureMapFunc>(mmDlsym(run_model_info_.so_handle, "GertModelRefreshFeatureMap"));
    run_model_info_.get_stream_num_func =
        reinterpret_cast<GetStreamNumFunc>(mmDlsym(run_model_info_.so_handle, "GertModelGetStreamNum"));
    run_model_info_.get_stream_desc_func =
        reinterpret_cast<GetStreamDescFunc>(mmDlsym(run_model_info_.so_handle, "GertModelGetStreamDesc"));
    return ge::SUCCESS;
  }

  ge::Status PrepareConstantsFromStruct(const gert::GertModelDataConstantsConfig &constants_config,
                                        const ge::ReadonlyByteBuffer &weight_buf, const Om2ModelLoadArg &load_arg,
                                        std::vector<void *> &constants) {
    std::vector<Om2ConstItem> const_items;
    size_t internal_weight_size = 0U;
    GE_CHK_STATUS_RET(ParseConstItems(constants_config, const_items, internal_weight_size),
                      "[OM2][Call]ParseConstItems failed");
    if (const_items.empty()) {
      return ge::SUCCESS;
    }
    ClassifiedConstItems classified_items;
    GE_ASSERT_SUCCESS(ClassifyConstItems(const_items, classified_items));
    constants.resize(classified_items.max_index + 1U, nullptr);
    if (!classified_items.host_internal_consts.empty()) {
      GE_ASSERT_NOTNULL(dynamic_context_);
      GE_ASSERT_SUCCESS(
          Om2DynamicApi::Instance().PrepareConstants(dynamic_context_, constants.data(), constants.size()));
    }
    std::map<std::string, ge::FileConstantMem> user_file_const_mems;
    GE_ASSERT_SUCCESS(BuildUserFileConstMemMap(load_arg.file_constant_mems, user_file_const_mems));
    GE_CHK_STATUS_RET(
        PrepareInternalConsts(weight_buf, load_arg, classified_items.internal_consts, internal_weight_size, constants),
        "[OM2][Call]PrepareInternalConsts failed");
    GE_CHK_STATUS_RET(PrepareCombinedConsts(load_arg.weight_path, load_arg.om_path, user_file_const_mems,
                                            classified_items.combined_consts, constants),
                      "[OM2][Call]PrepareCombinedConsts failed");
    GE_CHK_STATUS_RET(PrepareIndividualConsts(load_arg.weight_path, load_arg.om_path, user_file_const_mems,
                                              classified_items.individual_consts, constants),
                      "[OM2][Call]PrepareIndividualConsts failed");
    return ge::SUCCESS;
  }

  // 组装变量上下文：容器句柄、设备号、初始数据块与两个回调适配函数。变量的地址解析、格式与
  // 数据类型转换、变量间拷贝全部下沉到模型 SO 的 PrepareVars，执行器只负责把外置变量内存区交给
  // 容器。无条件组装：变量元数据已固化进 SO，执行器侧无从判断"有无变量"；无变量模型的固化表为
  // 空、SO 侧各阶段零次循环，上下文非空是安全的。
  ge::Status PrepareVarContext(const gert::GertModelData &model_data, const Om2ModelLoadArg &load_arg,
                               GertModelVarContext &var_context) const {
    auto var_manager = Om2RTVarManagerPool::Instance().GetManager(session_id_);
    GE_ASSERT_NOTNULL(var_manager);
    // 外部变量内存经 session_ctx 透传，Bundle 子模型共享同一 session_id 时幂等合并
    void *external_var_addr = nullptr;
    uint64_t external_var_size = 0U;
    if (load_arg.session_ctx != nullptr) {
      external_var_addr = load_arg.session_ctx->external_var_addr;
      external_var_size = load_arg.session_ctx->external_var_size;
    }
    var_manager->SetExternalVar(external_var_addr, external_var_size);

    ge::ReadonlyByteBuffer var_weight_buf(nullptr, ge::ConditionalDeleter{false});
    uint64_t var_weight_size = 0U;
    GE_CHK_STATUS_RET(FindVarWeightBuf(model_data, *model_data.models[0]->model_meta, var_weight_buf, var_weight_size),
                      "[OM2][Call]FindVarWeightBuf failed");

    var_context.var_manager_handle = static_cast<void *>(var_manager.get());
    var_context.device_id = static_cast<uint32_t>(load_arg.device_id);
    var_context.var_weight_data = var_weight_buf.get();
    var_context.var_weight_data_size = var_weight_size;
    var_context.get_var_addr = VarCtxGetVarAddr;
    var_context.commit_var_data = VarCtxCommitVarData;
    return ge::SUCCESS;
  }

  ge::Status CreateModelFromStruct(const gert::GertModelData &model_data, ge::ReadonlyByteBuffer &weight_buf,
                                   std::vector<KernelBinInfo> &kernel_bin_info, const Om2ModelLoadArg &load_arg,
                                   uint64_t session_id, std::vector<void *> &constants,
                                   GertModelVarContext &var_context) {
    GE_ASSERT_TRUE(has_model_);
    GE_ASSERT_TRUE(load_arg.device_id >= 0, "[OM2][Check] Invalid device id.");
    device_id_ = load_arg.device_id;
    std::vector<const char *> bin_files(kernel_bin_info.size());
    std::vector<const void *> bin_data(kernel_bin_info.size());
    std::vector<uint64_t> bin_sizes(kernel_bin_info.size());
    for (auto i = 0U; i < kernel_bin_info.size(); ++i) {
      bin_files[i] = kernel_bin_info[i].file.c_str();
      bin_data[i] = kernel_bin_info[i].data.get();
      bin_sizes[i] = kernel_bin_info[i].data_size;
    }
    session_id_ = session_id;
    GE_ASSERT_TRUE(!model_data.models.empty(), "[OM2] models are empty");
    GE_CHK_STATUS_RET(
        PrepareConstantsFromStruct(*model_data.models[0]->constants_config, weight_buf, load_arg, constants),
        "[OM2][Call]PrepareConstantsFromStruct failed.");
    GE_ASSERT_SUCCESS(PrepareVarContext(model_data, load_arg, var_context));

    GE_ASSERT_NOTNULL(run_model_info_.load_func);
    const GertModelLoadCallbacks callbacks = CreateGertModelLoadCallbacks();
    GertModelLoadConfig config{};
    config.struct_size = sizeof(GertModelLoadConfig);
    config.bin_files = bin_files.data();
    config.bin_data = bin_data.data();
    config.bin_size = bin_sizes.data();
    config.bin_num = bin_data.size();
    config.constants = constants.empty() ? nullptr : constants.data();
    // PrepareVarContext 无条件组装上下文：变量元数据已固化进模型 SO，执行器侧不判断有无变量。
    // 无变量模型的固化表为空，SO 侧各阶段零次循环，非空上下文是安全的。
    config.var_context = static_cast<void *>(&var_context);
    config.work_ptr = load_arg.work_ptr;
    config.session_id = &session_id_;
    config.model_id = load_arg.model_id;
    config.instance_handle = static_cast<void *>(owner_);
    config.callbacks = &callbacks;
    config.priority = load_arg.priority;
    // 与 V1（DavinciModel::CheckHostPlacementZeroCopyMemory）一致：只拒绝数据需要落进零拷贝区的 host 输入。
    // 外置工作内存不含零拷贝区时置位 reuse_zero_copy，由模型 SO 按输入类型拒绝：地址可刷新的 host 输入被拒绝，
    // 地址固定的 host 输入落在普通 FM 区，不受影响。
    const bool zero_copy_excluded = (load_arg.work_ptr != nullptr) && (load_arg.work_size < model_meta_info_.work_size);
    config.reuse_zero_copy = (load_arg.reuse_zero_copy || zero_copy_excluded) ? 1U : 0U;
    config.external_rt_model = run_model_info_.external_rt_model;
    if (dynamic_context_ != nullptr) {
      GE_ASSERT_SUCCESS(Om2DynamicApi::Instance().PrepareLoad(dynamic_context_, config));
    } else {
      load_allocators_ =
          load_arg.external_allocator == nullptr ? nullptr : std::make_shared<Allocators>(*load_arg.external_allocator);
      config.external_allocator = load_allocators_.get();
    }
    GertModelLoadOptions load_options{};
    load_options.input_fusion_size = load_arg.input_fusion_size;
    config.options = &load_options;
    GELOGI("[OM2][InputMergeCopy] model_id=%u, load options input_fusion_size=%" PRIu64 ".", load_arg.model_id,
           load_options.input_fusion_size);
    GE_ASSERT_SUCCESS(run_model_info_.load_func(&config, &run_model_info_.model_handle, nullptr));
    GE_ASSERT_NOTNULL(run_model_info_.model_handle);
    run_model_info_.load_priority = load_arg.priority;
    if (run_model_info_.external_rt_model != nullptr) {
      const aclError build_end_ret = aclmdlRIBuildEnd(run_model_info_.external_rt_model, nullptr);
      if (build_end_ret != ACL_SUCCESS) {
        GELOGE(ge::FAILED, "[OM2][SchMode] aclmdlRIBuildEnd failed, ret=%d, model_id=%u.", build_end_ret,
               load_arg.model_id);
        Cleanup();
        return static_cast<ge::Status>(build_end_ret);
      }
    }

    return ge::GRAPH_SUCCESS;
  }

  ge::Status CreateAndLoadModelFromStruct(const gert::GertModelData &model_data, ge::ReadonlyByteBuffer &weight_buf,
                                          std::vector<KernelBinInfo> &kernel_bin_info, const Om2ModelLoadArg &load_arg,
                                          uint64_t session_id) {
    GE_ASSERT_SUCCESS(PrepareExternalRtModel(load_arg));
    std::vector<void *> constants;
    // 只在 GertModelLoad 期间被 SO 使用（其 InitResources 内调 PrepareVars），故局部量足够
    GertModelVarContext var_context;
    GE_ASSERT_SUCCESS(InitModelDumpInfo(load_arg));
    ReportModelLoadBegin();
    GE_CHK_STATUS_RET(
        CreateModelFromStruct(model_data, weight_buf, kernel_bin_info, load_arg, session_id, constants, var_context),
        "[OM2][Call][CreateModelFromStruct] failed.");
    ReportModelLoadEnd();
    GE_ASSERT_SUCCESS(DispatchDumpInfo());
    weight_buf.reset(nullptr);
    kernel_bin_info.clear();
    return ge::GRAPH_SUCCESS;
  }

  // 调度模式外部 RI 管理：已配置时创建/设置，未配置时零影响（不创建外部 RI，模型 SO 自建并
  // 释放）。目标时序为 BuildBegin → SetAttribute → GertModelLoad → BuildEnd，保证属性设置早于
  // 模型 SO 的任意 BindStream。当前 OM2 仅支持静态图，动态 shape 校验作为遗留问题暂不处理。
  ge::Status PrepareExternalRtModel(const Om2ModelLoadArg &load_arg) {
    if (!load_arg.sch_mode_configured) {
      return ge::SUCCESS;
    }
    aclmdlRI external_rt_model = nullptr;
    const aclError begin_ret = aclmdlRIBuildBegin(&external_rt_model, 0U);
    if (begin_ret != ACL_SUCCESS) {
      GELOGE(ge::FAILED, "[OM2][SchMode] aclmdlRIBuildBegin failed, ret=%d, model_id=%u.", begin_ret,
             load_arg.model_id);
      return static_cast<ge::Status>(begin_ret);
    }
    run_model_info_.external_rt_model = external_rt_model;  // 创建成功即纳入唯一所有者管理，失败路径由 Cleanup 释放
    int32_t sch_mode = load_arg.sch_mode;
    const aclError set_attr_ret =
        aclmdlRISetAttribute(run_model_info_.external_rt_model, ACL_MDL_ATTR_SCH_MODE_INT32, &sch_mode);
    if (set_attr_ret != ACL_SUCCESS) {
      GELOGE(ge::FAILED, "[OM2][SchMode] aclmdlRISetAttribute failed, ret=%d, sch_mode=%d.", set_attr_ret,
             load_arg.sch_mode);
      // SetAttribute 失败：executor 销毁已创建 RI（不调用模型 SO），置空保证 Cleanup 不重复销毁
      (void)aclmdlRIDestroy(run_model_info_.external_rt_model);
      run_model_info_.external_rt_model = nullptr;
      return static_cast<ge::Status>(set_attr_ret);
    }
    GELOGI(
        "[OM2][SchMode] external rt model created, sch mode setting pending RTS aclmdlRISetAttribute, "
        "sch_mode=%d, model_id=%u.",
        load_arg.sch_mode, load_arg.model_id);
    return ge::SUCCESS;
  }

  ge::Status CreateDumpManager(const Om2ModelLoadArg &load_arg) {
    model_id_ = load_arg.model_id;
    GE_ASSERT_SUCCESS(Om2DfxApi::Instance().CreateDumpManager(load_arg.model_id, &dump_manager_handle_));
    Om2DfxApi::Instance().SetClearDfxCacheFlag(dump_manager_handle_, load_arg.need_clear_dfx_cache ? 1U : 0U);
    return ge::SUCCESS;
  }

  ge::Status InitModelDumpInfo(const Om2ModelLoadArg &load_arg) {
    auto &dump_model_info = model_dump_info_;
    dump_model_info.model_id = load_arg.model_id;
    dump_model_info.model_name = run_model_info_.model_name.c_str();
    dump_model_info.root_graph_name = run_model_info_.root_graph_name.c_str();
    dump_model_info.device_id = static_cast<uint32_t>(load_arg.device_id);
    dump_model_info.rt_model_handle = nullptr;
    dump_model_info.step_id_addr = 0U;
    dump_model_info.loop_cond_addr = 0U;
    dump_model_info.iterations_per_loop_addr = 0U;
    // rt_model_handle 等字段仅 dump 侧使用（overflow 注册），由 executor 侧 ReportModelBaseInfo 回调回填；
    return ge::SUCCESS;
  }

  void ReportModelLoadBegin() const {
    if (profiling_impl_ == nullptr) {
      return;
    }
    const ge::Status ret = profiling_impl_->ReportModelLoadBegin(model_dump_info_);
    if (ret != ge::SUCCESS) {
      GELOGW("[OM2][Profiling] Report model load begin failed, model_id=%u, ret=%u.", model_id_, ret);
    }
  }

  void ReportModelLoadEnd() const {
    if (profiling_impl_ == nullptr) {
      return;
    }
    const ge::Status ret = profiling_impl_->ReportModelLoadEnd(model_dump_info_);
    if (ret != ge::SUCCESS) {
      GELOGW("[OM2][Profiling] Report model load end failed, model_id=%u, ret=%u.", model_id_, ret);
    }
  }

  ge::Status DispatchDumpInfo() {
    GELOGI("[OM2][Dump] Dispatch dump info begin, model_id=%u, model_name=%s, root_graph_name=%s.", model_id_,
           run_model_info_.model_name.c_str(), run_model_info_.root_graph_name.c_str());
    GE_ASSERT_SUCCESS(Om2DfxApi::Instance().DispatchDumpInfo(dump_manager_handle_));
    GELOGI("[OM2][Dump] Dispatch dump info success, model_id=%u, model_name=%s, root_graph_name=%s.", model_id_,
           run_model_info_.model_name.c_str(), run_model_info_.root_graph_name.c_str());
    return ge::SUCCESS;
  }

  // 组装 Run/RunAsync 公共的 run 配置：profiling、输入输出、超时及运行期 allocator。
  // run_callbacks 为出参，须由调用方持有至 run_func 调用结束（config 内部持有其指针）。
  ge::Status BuildRunConfig(std::vector<gert::Tensor *> &inputs, std::vector<gert::Tensor *> &outputs,
                            uint64_t stream_sync_timeout_ms, GertModelRunCallbacks &run_callbacks,
                            GertModelRunConfig &config, const Om2ModelRunArg &run_arg) {
    GE_ASSERT_NOTNULL(run_model_info_.model_handle);
    if ((profiling_impl_ != nullptr) && profiling_impl_->IsProfilingEnabled()) {
      run_callbacks.report_run_info_preprocess = &ReportRunInfoPreprocess;
      run_callbacks.report_run_info_postprocess = &ReportRunInfoPostprocess;
    }
    config = GertModelRunConfig{.struct_size = sizeof(GertModelRunConfig),
                                .input_count = inputs.size(),
                                .input_data = inputs.data(),
                                .output_count = outputs.size(),
                                .output_data = outputs.data(),
                                .stream_sync_timeout_ms = stream_sync_timeout_ms,
                                .run_callbacks = &run_callbacks};
    if (dynamic_context_ != nullptr) {
      GE_ASSERT_SUCCESS(Om2DynamicApi::Instance().PrepareRun(dynamic_context_, run_arg.external_allocator, config));
    } else {
      config.external_allocator = run_arg.external_allocator;
    }
    return ge::GRAPH_SUCCESS;
  }

  ge::Status Run(std::vector<gert::Tensor *> &inputs, std::vector<gert::Tensor *> &outputs,
                 const Om2ModelRunArg &run_arg) {
    GE_ASSERT_TRUE(has_model_);
    GE_ASSERT_NOTNULL(run_model_info_.run_func);
    GE_CHK_STATUS_RET_NOLOG(CheckUserIoSize(inputs, outputs));
    GE_CHK_STATUS_RET_NOLOG(CheckHostInputBacking(inputs));
    int32_t timeout = GetOm2ThreadLocalContext().StreamSyncTimeout();
    GertModelRunCallbacks run_callbacks;
    GertModelRunConfig config;
    GE_ASSERT_SUCCESS(BuildRunConfig(inputs, outputs, static_cast<uint64_t>(timeout), run_callbacks, config, run_arg));
    struct GertModelRunOutput output = {.struct_size = sizeof(GertModelRunOutput)};
    // 执行前把当前 step（从 0 开始）刷入 dump step 设备内存，供 AICPU dump kernel 计算 step 落盘目录
    if (dump_manager_handle_ != nullptr) {
      GE_ASSERT_SUCCESS(Om2DfxApi::Instance().UpdateStepId(dump_manager_handle_, step_id_, nullptr));
    }
    GE_ASSERT_SUCCESS(run_model_info_.run_func(run_model_info_.model_handle, &config, &output));
    ++step_id_;
    GELOGD("[OM2][Step] model run done, model_id=%u, next step_id=%" PRIu64 ".", model_id_, step_id_);
    return ge::GRAPH_SUCCESS;
  }

  ge::Status RunAsync(void *const stream, std::vector<gert::Tensor *> &inputs, std::vector<gert::Tensor *> &outputs,
                      const Om2ModelRunArg &run_arg) {
    GE_ASSERT_TRUE(has_model_);
    GE_ASSERT_NOTNULL(run_model_info_.run_async_func);
    GE_CHK_STATUS_RET_NOLOG(CheckUserIoSize(inputs, outputs));
    GE_CHK_STATUS_RET_NOLOG(CheckHostInputBacking(inputs));
    GertModelRunCallbacks run_callbacks;
    GertModelRunConfig config;
    GE_ASSERT_SUCCESS(BuildRunConfig(inputs, outputs, 0, run_callbacks, config, run_arg));
    struct GertModelRunOutput output = {.struct_size = sizeof(GertModelRunOutput)};
    // 执行前在模型流上异步刷新当前 step（从 0 开始）到 dump step 设备内存，
    // 与后续模型任务保序，供 AICPU dump kernel 计算 step 落盘目录
    if (dump_manager_handle_ != nullptr) {
      GE_ASSERT_SUCCESS(Om2DfxApi::Instance().UpdateStepId(dump_manager_handle_, step_id_, stream));
    }
    GE_ASSERT_SUCCESS(run_model_info_.run_async_func(run_model_info_.model_handle, stream, &config, &output));
    ++step_id_;
    GELOGD("[OM2][Step] model run async done, model_id=%u, next step_id=%" PRIu64 ".", model_id_, step_id_);
    return ge::GRAPH_SUCCESS;
  }

  ge::Status UpdateFmMemBases(const uintptr_t mem_base, const size_t size) {
    GE_ASSERT_TRUE(has_model_);
    GE_ASSERT_TRUE(mem_base != 0U, "[OM2][FeatureMap] Invalid feature memory base.");
    GE_ASSERT_TRUE(size > 0U, "[OM2][FeatureMap] Invalid feature memory size.");
    GE_ASSERT_NOTNULL(run_model_info_.refresh_feature_map_func, "[OM2][FeatureMap] Refresh interface is unavailable.");
    GE_ASSERT_NOTNULL(run_model_info_.model_handle);
    GE_ASSERT_SUCCESS(run_model_info_.refresh_feature_map_func(run_model_info_.model_handle, mem_base));
    fm_base_refreshed_ = true;
    return ge::SUCCESS;
  }

  ge::Status QueryModelStreamDesc(GertModelStreamDesc &desc) const {
    desc = GertModelStreamDesc();
    desc.model_handle = run_model_info_.model_handle;
    if ((run_model_info_.get_stream_num_func == nullptr) || (run_model_info_.get_stream_desc_func == nullptr)) {
      return ACL_ERROR_API_NOT_SUPPORT;
    }
    const auto stream_num = run_model_info_.get_stream_num_func();
    if (stream_num == 0U) {
      return ACL_ERROR_API_NOT_SUPPORT;
    }
    std::vector<uint32_t> stream_flags(stream_num, 0U);
    const auto ret = run_model_info_.get_stream_desc_func(stream_flags.data(), stream_num, &desc);
    if (ret != 0) {
      GELOGE(ge::FAILED, "[OM2][Stream][Priority] GertModelGetStreamDesc failed, ret=%d.", ret);
      return ge::FAILED;
    }
    if (desc.stream_num == 0U) {
      return ACL_ERROR_API_NOT_SUPPORT;
    }
    return ge::SUCCESS;
  }

  ge::Status SetStreamPriority(const int32_t priority) {
    GE_ASSERT_TRUE(has_model_);
    const std::lock_guard<std::mutex> lock(stream_attr_mutex_);
    if ((priority < kOm2StreamPriorityMin) || (priority > kOm2StreamPriorityMax)) {
      GELOGE(ge::PARAM_INVALID, "[OM2][Stream][Priority] Invalid priority value %d, should be in range [%d, %d].",
             priority, kOm2StreamPriorityMin, kOm2StreamPriorityMax);
      return ge::PARAM_INVALID;
    }
    GertModelStreamDesc desc;
    const auto query_ret = QueryModelStreamDesc(desc);
    if (query_ret != ge::SUCCESS) {
      return query_ret;
    }
    for (uint64_t i = 0U; i < desc.stream_num; ++i) {
      aclrtStreamAttrValue attr_value = {};
      attr_value.streamPriority = priority;
      const aclError acl_ret = aclrtSetStreamAttribute(desc.streams[i], ACL_STREAM_ATTR_PRIORITY, &attr_value);
      if (acl_ret == ACL_ERROR_RT_FEATURE_NOT_SUPPORT) {
        GELOGW("[OM2][Stream][Priority] aclrtSetStreamAttribute not supported, stream[%lu], ret=%d.", i, acl_ret);
        break;
      } else if (acl_ret != ACL_SUCCESS) {
        GELOGE(ge::FAILED, "[OM2][Stream][Priority] aclrtSetStreamAttribute failed, stream[%lu], ret=%d.", i, acl_ret);
        return ge::FAILED;
      }
    }
    GELOGI("[OM2][Stream][Priority] Set stream priority success, model_id=%u, priority=%d, streams=%lu.", model_id_,
           priority, desc.stream_num);
    return ge::SUCCESS;
  }

  ge::Status GetStreamPriority(int32_t *priority) const {
    GE_ASSERT_TRUE(has_model_);
    GE_ASSERT_NOTNULL(priority);
    const std::lock_guard<std::mutex> lock(stream_attr_mutex_);
    GertModelStreamDesc desc;
    const auto query_ret = QueryModelStreamDesc(desc);
    if (query_ret != ge::SUCCESS) {
      return query_ret;
    }
    aclrtStreamAttrValue attr_value = {};
    const aclError acl_ret = aclrtGetStreamAttribute(desc.streams[0], ACL_STREAM_ATTR_PRIORITY, &attr_value);
    if (acl_ret == ACL_ERROR_RT_FEATURE_NOT_SUPPORT) {
      *priority = run_model_info_.load_priority;
      GELOGW("[OM2][Stream][Priority] aclrtGetStreamAttribute not supported, ret=%d.", acl_ret);
      return ge::SUCCESS;
    }
    if (acl_ret != ACL_SUCCESS) {
      GELOGE(ge::FAILED, "[OM2][Stream][Priority] aclrtGetStreamAttribute failed, ret=%d.", acl_ret);
      return ge::FAILED;
    }
    *priority = attr_value.streamPriority;
    return ge::SUCCESS;
  }

  ge::Status GetDynamicBatchInfo(std::vector<std::vector<int64_t>> &dynamic_batch_info, int32_t &dynamic_type) const {
    GE_ASSERT_TRUE(has_model_);
    dynamic_batch_info = model_meta_info_.dynamic_batch_info;
    dynamic_type = model_meta_info_.dynamic_type;
    return ge::SUCCESS;
  }

  ge::Status GetModelAttrs(std::vector<std::string> &dynamic_output_shape) const {
    GE_ASSERT_TRUE(has_model_);
    dynamic_output_shape = model_meta_info_.dynamic_output_shape;
    return ge::SUCCESS;
  }

  ge::Status GetModelDescInfo(const std::vector<gert::GertTensorDesc> *&input_desc,
                              const std::vector<gert::GertTensorDesc> *&output_desc, bool new_model_desc) const {
    GE_ASSERT_TRUE(has_model_);
    if (new_model_desc) {
      input_desc = &model_meta_info_.input_desc_v2;
      output_desc = &model_meta_info_.output_desc_v2;
    } else {
      input_desc = &model_meta_info_.input_desc;
      output_desc = &model_meta_info_.output_desc;
    }
    return ge::SUCCESS;
  }

  ge::Status GetUserDesignateShapeOrder(std::vector<std::string> &user_designate_shape_order) const {
    GE_ASSERT_TRUE(has_model_);
    user_designate_shape_order = model_meta_info_.user_designate_shape_order;
    return ge::SUCCESS;
  }

  const std::vector<std::vector<int64_t>> &GetOriginInputDims() const {
    return model_meta_info_.origin_input_dims;
  }

  ge::Status GetOpAttr(std::map<std::string, std::map<std::string, std::string>> &op_attr_map) const {
    GE_ASSERT_TRUE(has_model_);
    op_attr_map.clear();

    if (!run_model_info_.op_attr_json.IsValid()) {
      REPORT_INNER_ERR_MSG("E19999", "[OM2] op_attr_json is invalid, failed to get op attr");
      return ACL_ERROR_GE_PARAM_INVALID;
    }

    ParseOpAttrJsonToMapInternal(run_model_info_.op_attr_json, op_attr_map);
    return ge::SUCCESS;
  }

  ge::Status GetOpDescInfo(const uint32_t device_id, const uint32_t stream_id, const uint32_t task_id,
                           ge::OpDescInfo &op_desc_info) const {
    GE_ASSERT_TRUE(has_model_);
    if (device_id_ != static_cast<int32_t>(device_id)) {
      GELOGD("[OM2][Get][OpDescInfo] Device id does not match, input=%u, model=%d.", device_id, device_id_);
      return ge::FAILED;
    }
    return (Om2DfxApi::Instance().GetOpDescInfo(dump_manager_handle_, task_id, stream_id,
                                                static_cast<int32_t>(device_id), &op_desc_info) != 0)
               ? ge::SUCCESS
               : ge::FAILED;
  }

  ge::Status SetDynamicSize(const std::vector<uint64_t> &batch_num, const int32_t dynamic_type) {
    GE_ASSERT_TRUE(has_model_);

    int32_t model_dynamic_type = static_cast<int32_t>(ge::FIXED);
    std::vector<std::vector<int64_t>> dynamic_batch_info;
    ge::Status ret = GetDynamicBatchInfo(dynamic_batch_info, model_dynamic_type);
    if (ret != ge::SUCCESS) {
      GELOGE(ge::FAILED, "[OM2][SetDynamicSize] GetDynamicBatchInfo failed, ret=%u.", ret);
      return ge::FAILED;
    }

    if (dynamic_type != model_dynamic_type) {
      GELOGE(ge::FAILED, "[OM2][SetDynamicSize] dynamic_type mismatch: requested %d, model compiled with %d.",
             dynamic_type, model_dynamic_type);
      return ge::FAILED;
    }

    std::vector<int64_t> requested_gear;
    requested_gear.reserve(batch_num.size());
    for (const auto v : batch_num) {
      requested_gear.push_back(static_cast<int64_t>(v));
    }

    bool gear_found = false;
    for (const auto &gear : dynamic_batch_info) {
      if (gear == requested_gear) {
        gear_found = true;
        break;
      }
    }

    if (!gear_found) {
      std::string available_gears;
      for (const auto &gear : dynamic_batch_info) {
        if (!available_gears.empty()) {
          available_gears += "; ";
        }
        available_gears += ge::ToString(gear);
      }
      GELOGE(ge::FAILED,
             "[OM2][SetDynamicSize] Requested gear %s not found in dynamic_batch_info, available gears: %s.",
             ge::ToString(requested_gear).c_str(), available_gears.c_str());
      return ge::FAILED;
    }

    cur_batch_size_ = batch_num;
    dynamic_type_ = dynamic_type;
    GELOGI("[OM2][SetDynamicSize] Set dynamic size success, type=%d, size=%zu.", dynamic_type_, cur_batch_size_.size());
    return ge::SUCCESS;
  }

  ge::Status GetCurrentShape(std::vector<int64_t> &batch_info, int32_t &dynamic_type) const {
    GE_ASSERT_TRUE(has_model_);
    batch_info.clear();
    if (cur_batch_size_.empty()) {
      GELOGD("[OM2][GetCurrentShape] User has not set dynamic size.");
      dynamic_type = static_cast<int32_t>(ge::FIXED);
      return ge::SUCCESS;
    }
    for (const auto v : cur_batch_size_) {
      batch_info.emplace_back(static_cast<int64_t>(v));
    }
    dynamic_type = dynamic_type_;
    return ge::SUCCESS;
  }

  ge::Status GetAippInfo(const uint32_t index, ge::AippConfigInfo &aipp_info) const {
    if (index >= aipp_infos_.size() || aipp_infos_[index] == nullptr) {
      return ACL_ERROR_GE_AIPP_NOT_EXIST;
    }
    if (aipp_infos_[index]->aipp_type == ge::DATA_WITHOUT_AIPP) {
      return ACL_ERROR_GE_AIPP_NOT_EXIST;
    }
    if (aipp_infos_[index]->aipp_config_info == nullptr) {
      return ACL_ERROR_GE_AIPP_NOT_EXIST;
    }
    aipp_info = *aipp_infos_[index]->aipp_config_info;
    return ge::SUCCESS;
  }

  ge::Status GetAippType(const uint32_t index, ge::InputAippType &aipp_type, size_t &aipp_data_index) const {
    if (index >= aipp_infos_.size() || aipp_infos_[index] == nullptr) {
      aipp_type = ge::DATA_WITHOUT_AIPP;
      aipp_data_index = kOm2InvalidAippDataIndex;
      return ge::SUCCESS;
    }
    aipp_type = aipp_infos_[index]->aipp_type;
    if (aipp_type != ge::DATA_WITH_DYNAMIC_AIPP) {
      aipp_data_index = kOm2InvalidAippDataIndex;
    } else {
      aipp_data_index = aipp_infos_[index]->aipp_data_index;
    }
    return ge::SUCCESS;
  }

  ge::Status GetOrigInputInfo(const uint32_t index, ge::OriginInputInfo &orig_input_info) const {
    if (index >= aipp_infos_.size() || aipp_infos_[index] == nullptr) {
      return ACL_ERROR_GE_AIPP_NOT_EXIST;
    }
    if (aipp_infos_[index]->aipp_type == ge::DATA_WITHOUT_AIPP) {
      return ACL_ERROR_GE_AIPP_NOT_EXIST;
    }
    const auto &input_info = aipp_infos_[index]->orig_input_info;
    if (input_info == nullptr) {
      return ge::SUCCESS;
    }
    if ((input_info->format != ge::FORMAT_RESERVED) || (input_info->data_type != ge::DT_UNDEFINED)) {
      orig_input_info = *input_info;
    }
    return ge::SUCCESS;
  }

  ge::Status GetAllAippInputOutputDims(const uint32_t index, std::vector<ge::InputOutputDims> &input_dims,
                                       std::vector<ge::InputOutputDims> &output_dims) const {
    if (index >= aipp_infos_.size() || aipp_infos_[index] == nullptr) {
      return ACL_ERROR_GE_AIPP_NOT_EXIST;
    }
    if (aipp_infos_[index]->aipp_type == ge::DATA_WITHOUT_AIPP) {
      return ACL_ERROR_GE_AIPP_NOT_EXIST;
    }
    for (const auto &d : aipp_infos_[index]->aipp_input_dims) {
      if (d != nullptr) {
        input_dims.push_back(*d);
      }
    }
    for (const auto &d : aipp_infos_[index]->aipp_output_dims) {
      if (d != nullptr) {
        output_dims.push_back(*d);
      }
    }
    return ge::SUCCESS;
  }

  ge::Status GetBatchInfoSize(size_t &shape_count) const {
    std::vector<std::vector<int64_t>> batch_info;
    int32_t dynamic_type = 0;
    const auto ret = GetDynamicBatchInfo(batch_info, dynamic_type);
    if (ret != ge::SUCCESS) {
      return ret;
    }
    if (batch_info.empty()) {
      shape_count = 1U;
    } else {
      shape_count = batch_info.size();
    }
    return ge::SUCCESS;
  }

  ge::Status SetDynamicAippData(void *dynamic_input_addr, const uint64_t length,
                                const std::vector<kAippDynamicBatchPara> &aipp_batch_para,
                                const kAippDynamicPara &aipp_parms) const {
    if (dynamic_input_addr == nullptr) {
      REPORT_INNER_ERR_MSG("E19999", "Param dynamic_input_addr is nullptr, check invalid");
      GELOGE(ACL_ERROR_GE_DYNAMIC_INPUT_ADDR_INVALID, "[Check][Param] Dynamic aipp input addr is nullptr");
      return ACL_ERROR_GE_DYNAMIC_INPUT_ADDR_INVALID;
    }
    if (aipp_batch_para.empty()) {
      REPORT_INNER_ERR_MSG("E19999", "Param aipp_batch_para is empty, check invalid");
      GELOGE(ACL_ERROR_GE_AIPP_BATCH_EMPTY, "[Check][Param] aipp_batch_para is empty");
      return ACL_ERROR_GE_AIPP_BATCH_EMPTY;
    }
    const uint64_t batch_num = aipp_batch_para.size();
    constexpr uint64_t real_aipp_params_size = sizeof(kAippDynamicPara) - sizeof(kAippDynamicBatchPara);
    const uint64_t struct_len = (batch_num * sizeof(kAippDynamicBatchPara)) + real_aipp_params_size;
    if (struct_len > length) {
      REPORT_INNER_ERR_MSG(
          "E19999", "input dynamic aipp param len:%" PRIu64 " bytes is larger than aipp_data size:%" PRIu64 " bytes",
          struct_len, length);
      GELOGE(ACL_ERROR_GE_DYNAMIC_INPUT_LENGTH_INVALID,
             "[Check][Param] input dynamic aipp param len [%" PRIu64 "] bytes is larger than aipp_data size [%" PRIu64
             "] bytes",
             struct_len, length);
      return ACL_ERROR_GE_DYNAMIC_INPUT_LENGTH_INVALID;
    }
    aclError rt_ret =
        aclrtMemcpy(dynamic_input_addr, length, &aipp_parms, real_aipp_params_size, ACL_MEMCPY_HOST_TO_DEVICE);
    if (rt_ret != ACL_SUCCESS) {
      REPORT_INNER_ERR_MSG("E19999", "Call aclrtMemcpy failed, size:%" PRIu64 " bytes, ret:%d", length, rt_ret);
      GELOGE(ge::FAILED, "[Call][aclrtMemcpy] memcpy aipp_parms failed! size:%" PRIu64 " bytes, ret:%d", length,
             rt_ret);
      return ge::FAILED;
    }
    for (uint64_t i = 0U; i < batch_num; ++i) {
      const uint64_t offset = real_aipp_params_size + (i * sizeof(kAippDynamicBatchPara));
      rt_ret = aclrtMemcpy(static_cast<uint8_t *>(dynamic_input_addr) + offset, length - offset, &aipp_batch_para[i],
                           sizeof(kAippDynamicBatchPara), ACL_MEMCPY_HOST_TO_DEVICE);
      if (rt_ret != ACL_SUCCESS) {
        REPORT_INNER_ERR_MSG("E19999", "Call aclrtMemcpy failed, ret:%d", rt_ret);
        GELOGE(ge::FAILED, "[Call][aclrtMemcpy] memcpy kAippDynamicBatchPara input data failed! ret:%d", rt_ret);
        return ge::FAILED;
      }
    }
    return ge::SUCCESS;
  }

  ge::Status ReportProfilingRunInfoPreprocess(uint64_t model_id, uint64_t step_id, aclrtStream stream) const {
    if (profiling_impl_ == nullptr) {
      GELOGW("[OM2][Prof] Skip ReportRunInfoPreprocess, profiling_impl is null, model_id=%" PRIu64 ".", model_id);
      return ge::FAILED;
    }
    return profiling_impl_->ReportRunInfoPreprocessImpl(model_id, step_id, stream);
  }

  ge::Status ReportProfilingRunInfoPostprocess(uint64_t model_id, uint64_t step_id, aclrtStream stream) const {
    if (profiling_impl_ == nullptr) {
      GELOGW("[OM2][Prof] Skip ReportRunInfoPostprocess, profiling_impl is null, model_id=%" PRIu64 ".", model_id);
      return ge::FAILED;
    }
    return profiling_impl_->ReportRunInfoPostprocessImpl(model_id, step_id, stream);
  }

  void SaveProfilingTaskInfo(const GertModelTaskDesc &task_info) const {
    if (profiling_impl_ == nullptr) {
      return;
    }
    const ge::Status ret = profiling_impl_->SaveTaskInfo(task_info, model_dump_info_);
    if (ret != ge::SUCCESS) {
      const char *op_name = (task_info.op_name != nullptr) ? task_info.op_name : "";
      GELOGW("[OM2][Profiling] Save profiling task info failed, op_name=%s, ret=%u.", op_name, ret);
    }
  }

  ge::Status ReportModelBaseInfo(const struct GertModelBaseInfo *info) {
    if (info == nullptr) {
      GELOGI("[OM2][Dump] Skip setting dump info, since input parameter info=nullptr.");
      return ge::SUCCESS;
    }
    model_dump_info_.rt_model_handle = info->rt_model_handle;
    if (dump_manager_handle_ == nullptr) {
      GELOGI("[OM2][Dump] Skip setting dump info, since dump_manager_handle_=nullptr.");
      return ge::SUCCESS;
    }
    GELOGI(
        "[OM2][Dump] Set model dump info: model_id=%u, model_name=%s, root_graph_name=%s, device_id=%u, "
        "rt_model_handle=%p, step_id_addr=%" PRIu64 ", loop_cond_addr=%" PRIu64 ", iterations_per_loop_addr=%" PRIu64
        ".",
        model_dump_info_.model_id, model_dump_info_.model_name, model_dump_info_.root_graph_name,
        model_dump_info_.device_id, model_dump_info_.rt_model_handle, model_dump_info_.step_id_addr,
        model_dump_info_.loop_cond_addr, model_dump_info_.iterations_per_loop_addr);
    auto ret = gert::Om2DfxApi::Instance().SetModelDumpInfo(dump_manager_handle_, &model_dump_info_);
    if (ret != ge::SUCCESS) {
      GELOGW(
          "[OM2][Dump] Set model dump info failed: ret=%d, model_id=%u, model_name=%s, root_graph_name=%s, "
          "device_id=%u, "
          "rt_model_handle=%p, step_id_addr=%" PRIu64 ", loop_cond_addr=%" PRIu64 ", iterations_per_loop_addr=%" PRIu64
          ".",
          ret, model_dump_info_.model_id, model_dump_info_.model_name, model_dump_info_.root_graph_name,
          model_dump_info_.device_id, model_dump_info_.rt_model_handle, model_dump_info_.step_id_addr,
          model_dump_info_.loop_cond_addr, model_dump_info_.iterations_per_loop_addr);
    }
    // profiling 仅依赖 model_id/model_name/device_id，无需回填。
    if (profiling_impl_ != nullptr) {
      return profiling_impl_->RegisterModelToProfilingRuntime(model_dump_info_);
    }
    return ge::SUCCESS;
  }

  // 释放模型 SO 与自定义算子 SO 的 dlopen 引用及对应 memfd。须在 GertModelUnload 之后调用：
  // 卸载期间模型 SO 仍可能执行自定义算子侧代码。先 dlclose 再关闭 memfd，与主 SO 原有释放顺序一致。
  void ReleaseSharedLibs() {
    if (run_model_info_.so_handle != nullptr) {
      if (mmDlclose(run_model_info_.so_handle) != 0) {
        const char_t *error = mmDlerror();
        error = (error == nullptr) ? "" : error;
        GELOGW("[OM2][Dlclose] Failed to close model shared library %s: %s", run_model_info_.so_file.c_str(), error);
      }
      run_model_info_.so_handle = nullptr;
    }
    CloseMemFd(run_model_info_.so_fd);
    for (auto &so_info : run_model_info_.cust_shared_libs) {
      if (so_info.so_handle != nullptr) {
        if (mmDlclose(so_info.so_handle) != 0) {
          const char_t *error = mmDlerror();
          error = (error == nullptr) ? "" : error;
          GELOGW("[OM2][Dlclose] Failed to close custom op shared library %s: %s", so_info.so_file.c_str(), error);
        }
        so_info.so_handle = nullptr;
      }
      CloseMemFd(so_info.so_fd);
    }
    run_model_info_.cust_shared_libs.clear();
  }

  void Cleanup() {
    if (profiling_impl_ != nullptr) {
      (void)profiling_impl_->UnregisterModelFromProfilingRuntime(model_id_);
      profiling_impl_.reset();
    }
    if (dump_manager_handle_ != nullptr) {
      Om2DfxApi::Instance().DestroyDumpManager(dump_manager_handle_);
      dump_manager_handle_ = nullptr;
    }
    if (prof_stream_ != nullptr) {
      (void)aclrtDestroyStream(prof_stream_);
      prof_stream_ = nullptr;
    }
    // 模型卸载前先反注册 HCCL 任务（UnloadTask + 释放句柄），此时模型 SO 的流资源仍有效；
    // HcclHostUnloadTask 内部取走即清空，重复调用安全
    if (owner_ != nullptr) {
      (void)gert::HcclHostUnloadTask(static_cast<void *>(owner_));
    }
    if (run_model_info_.unload_func != nullptr && run_model_info_.model_handle != nullptr) {
      const auto unload_ret = run_model_info_.unload_func(run_model_info_.model_handle, nullptr, nullptr);
      if (unload_ret != ge::GRAPH_SUCCESS) {
        GELOGW("[OM2] Resource release issue for so file: %s", run_model_info_.so_file.c_str());
      }
      run_model_info_.model_handle = nullptr;
    } else {
      GELOGI("[OM2] Unload func not found or model not created, so file: %s", run_model_info_.so_file.c_str());
    }
    if (dynamic_context_ != nullptr) {
      Om2DynamicApi::Instance().Destroy(dynamic_context_);
      dynamic_context_ = nullptr;
    }
    // executor 仅注入 RI，模型 SO 不销毁；必须在 GertModelUnload 返回后释放，确保 SO 释放任务和自身资源期间 RI 仍有效。
    // 失败仅记日志，不阻塞其余资源释放
    if (run_model_info_.external_rt_model != nullptr) {
      const aclError destroy_ret = aclmdlRIDestroy(run_model_info_.external_rt_model);
      if (destroy_ret != ACL_SUCCESS) {
        GELOGE(ge::FAILED, "[OM2][Cleanup][SchMode] aclmdlRIDestroy failed, ret=%d, model_id=%u.", destroy_ret,
               model_id_);
      }
      run_model_info_.external_rt_model = nullptr;
    }
    ReleaseSharedLibs();
    aipp_infos_.clear();
    ReleaseOwnedMemory();
    if (owner_ != nullptr) {
      (void)gert::HcclHostFinalize(static_cast<void *>(owner_));
    }
    load_allocators_.reset();
  }

 private:
  // 与 OM1（DavinciModel::CheckUserAndModelSize）口径一致：用户 buffer 比模型所需小 64 字节以上时拦截。
  // 动态 shape 与动态分档模型的 size 是未知值或最大档，不能据此校验。
  ge::Status CheckUserIoSize(const std::vector<gert::Tensor *> &inputs,
                             const std::vector<gert::Tensor *> &outputs) const {
    if ((dynamic_context_ != nullptr) || (model_meta_info_.dynamic_type != static_cast<int32_t>(ge::FIXED))) {
      return ge::SUCCESS;
    }
    // 校验失败时原样返回 ACL_ERROR_GE_PARAM_INVALID，保留已上报的错误信息
    GE_CHK_STATUS_RET_NOLOG(CheckUserTensorSize(inputs, model_meta_info_.input_desc, true));
    GE_CHK_STATUS_RET_NOLOG(CheckUserTensorSize(outputs, model_meta_info_.output_desc, false));
    return ge::SUCCESS;
  }

  ge::Status CheckUserTensorSize(const std::vector<gert::Tensor *> &tensors,
                                 const std::vector<gert::GertTensorDesc> &descs, const bool is_input) const {
    constexpr int64_t kDataMemAlignSize = 64;
    for (size_t i = 0U; (i < tensors.size()) && (i < descs.size()); ++i) {
      const int64_t model_size = static_cast<int64_t>(descs[i].size);
      const uint64_t user_size = tensors[i]->GetSize();
      // 模型 size 为 0 表示大小未知；用户 size 接近 INT64_MAX 时不比较，避免溢出。
      // 输出 size 为 0 不校验：GeTensor 接口的输出由调用方传入未分配内存的 Tensor（V1 路径由 PrepareOutput 按模型
      // 输出大小分配，OM2 在线分支直接转换后使用）。
      // 输入 size 为 0 不豁免，与 V1 一致：按同一规则判断，模型所需大小超过对齐容差时报错
      if ((model_size <= 0) || (!is_input && (user_size == 0U)) ||
          (user_size > static_cast<uint64_t>(INT64_MAX - kDataMemAlignSize))) {
        continue;
      }
      if (is_input && (i < aipp_infos_.size()) && (aipp_infos_[i] != nullptr) &&
          (aipp_infos_[i]->aipp_type == ge::DATA_WITH_DYNAMIC_AIPP)) {
        // 动态 AIPP 输入的实际大小由运行期的 AIPP 参数决定
        continue;
      }
      const int64_t size = static_cast<int64_t>(user_size);
      if (size > model_size) {
        GELOGW(
            "User %s[%zu] size(bytes) [%ld] is bigger than model size [%ld], may cause inference problem, please "
            "check model input.",
            is_input ? "input" : "output", i, size, model_size);
        continue;
      }
      if ((size + kDataMemAlignSize) < model_size) {
        const std::string reason = std::string("The ") + (is_input ? "input" : "output") +
                                   " memory size set by the user is invalid. The provided " + std::to_string(size) +
                                   " bytes of buffer size plus the aligned " + std::to_string(kDataMemAlignSize) +
                                   " bytes is less than the tensor size " + std::to_string(model_size) +
                                   " bytes required by the model";
        // 输入偏小上报输入错误码，输出偏小上报输出错误码
        REPORT_PREDEFINED_ERR_MSG(is_input ? "E13025" : "E13031", std::vector<const char *>({"reason"}),
                                  std::vector<const char *>({reason.c_str()}));
        GELOGE(ACL_ERROR_GE_PARAM_INVALID,
               "[Check][Param] %s[%zu] size(bytes) [%ld] from user add align [%ld] is less than model size [%ld].",
               is_input ? "input" : "output", i, size, kDataMemAlignSize, model_size);
        return ACL_ERROR_GE_PARAM_INVALID;
      }
    }
    return ge::SUCCESS;
  }

  // FM 基址切换后，模型 SO 仍按加载期地址搬运 host 输入，原缓冲区可能已被回收：工作内存外置的静态模型执行前拒绝
  // host 输入。外置工作内存不含零拷贝区的情况在加载时通过 reuse_zero_copy 交给模型 SO 按输入类型拒绝（见
  // CreateModelFromStruct）。动态模型不做此校验。
  ge::Status CheckHostInputBacking(const std::vector<gert::Tensor *> &inputs) const {
    if (!external_work_memory_ || !fm_base_refreshed_ || (dynamic_context_ != nullptr) ||
        (model_meta_info_.dynamic_type != static_cast<int32_t>(ge::FIXED))) {
      return ge::SUCCESS;
    }
    for (size_t i = 0U; i < inputs.size(); ++i) {
      if (!gert::TensorPlacementUtils::IsOnHost(inputs[i]->GetPlacement())) {
        continue;
      }
      const std::string reason = "The feature memory base was updated after the model was loaded, and host input " +
                                 std::to_string(i) + " would be copied to the address captured at load time";
      REPORT_PREDEFINED_ERR_MSG("E13025", std::vector<const char *>({"reason"}),
                                std::vector<const char *>({reason.c_str()}));
      GELOGE(ACL_ERROR_GE_PARAM_INVALID,
             "[Check][Param] input[%zu] is host memory while the feature memory base was refreshed.", i);
      return ACL_ERROR_GE_PARAM_INVALID;
    }
    return ge::SUCCESS;
  }

  ge::Status PrepareInternalConsts(const ge::ReadonlyByteBuffer &weight_buf, const Om2ModelLoadArg &load_arg,
                                   const std::vector<Om2ConstItem> &const_items, size_t internal_weight_size,
                                   std::vector<void *> &constants) {
    if (const_items.empty()) {
      return ge::SUCCESS;
    }
    if (weight_buf == nullptr) {
      const std::string reason = "Internal weight file [" + const_items.front().file_name +
                                 "] not found in OM2 package, please check whether the OM2 model file is "
                                 "complete or has been modified";
      REPORT_PREDEFINED_ERR_MSG("E10059", std::vector<const char *>({"stage", "reason"}),
                                std::vector<const char *>({"Preparing internal constant weights", reason.c_str()}));
      GELOGE(ACL_ERROR_GE_PARAM_INVALID,
             "[OM2][Check] Missing internal host weight buffer, the internal weight file is not found in OM2 file.");
      return ACL_ERROR_GE_PARAM_INVALID;
    }
    // internal_weight_size 来自模型元数据：H2D 拷贝长度不得超过常量数据源的实际字节数，否则主机侧越界读
    GE_ASSERT_TRUE(internal_weight_size <= internal_weight_data_size_,
                   "[OM2][Check] internal_weight_size[%zu] in constants config exceeds the actual internal weight "
                   "file size[%zu].",
                   internal_weight_size, internal_weight_data_size_);
    const void *host_weight_base = weight_buf.get();
    void *device_weight_base = load_arg.weight_ptr;
    if (device_weight_base != nullptr) {
      GE_ASSERT_TRUE(load_arg.weight_size >= internal_weight_size, "[OM2][Check] Invalid external device weight size.");
    } else {
      GE_ASSERT_SUCCESS(RtMallocBuffer(internal_weight_size, device_weight_base));
      if (device_weight_base != nullptr) {
        owned_buffers_.push_back(device_weight_base);
      }
    }
    GE_ASSERT_SUCCESS(RtMemcpyH2D(device_weight_base, internal_weight_size, host_weight_base, internal_weight_size));
    auto *device_weight_bytes = static_cast<uint8_t *>(device_weight_base);
    for (const auto &const_item : const_items) {
      GE_ASSERT_TRUE(const_item.offset <= internal_weight_size, "[OM2][Check] Invalid INTERNAL const offset or size.");
      GE_ASSERT_TRUE(const_item.size <= (internal_weight_size - const_item.offset),
                     "[OM2][Check] Invalid INTERNAL const offset or size.");
      constants[const_item.index] = device_weight_bytes + const_item.offset;
    }
    return ge::SUCCESS;
  }

  ge::Status PrepareCombinedConsts(const std::string &weight_path, const std::string &om_path,
                                   const std::map<std::string, ge::FileConstantMem> &user_file_const_mems,
                                   const std::vector<Om2ConstItem> &const_items, std::vector<void *> &constants) {
    if (const_items.empty()) {
      return ge::SUCCESS;
    }
    FileConstContext file_const_ctx;
    GE_ASSERT_SUCCESS(BuildFileConstContext(weight_path, om_path, user_file_const_mems, file_const_ctx));
    GE_ASSERT_SUCCESS(gert::PrepareCombinedConsts(const_items, file_const_ctx, constants));
    return ge::SUCCESS;
  }

  ge::Status PrepareIndividualConsts(const std::string &weight_path, const std::string &om_path,
                                     const std::map<std::string, ge::FileConstantMem> &user_file_const_mems,
                                     const std::vector<Om2ConstItem> &const_items, std::vector<void *> &constants) {
    if (const_items.empty()) {
      return ge::SUCCESS;
    }
    FileConstContext file_const_ctx;
    GE_ASSERT_SUCCESS(BuildFileConstContext(weight_path, om_path, user_file_const_mems, file_const_ctx));
    GE_ASSERT_SUCCESS(gert::PrepareIndividualConsts(const_items, file_const_ctx, device_id_, constants));
    return ge::SUCCESS;
  }

  ge::Status BuildFileConstContext(const std::string &weight_path, const std::string &om_path,
                                   const std::map<std::string, ge::FileConstantMem> &user_file_const_mems,
                                   FileConstContext &file_const_ctx) {
    std::string weight_dir;
    GE_ASSERT_SUCCESS(ResolveFileConstWeightDir(weight_path, om_path, weight_dir));
    file_const_ctx.weight_dir = weight_dir;
    file_const_ctx.user_file_const_mems = &user_file_const_mems;
    file_const_ctx.owned_buffers = &owned_buffers_;
    file_const_ctx.session_id = session_id_;
    file_const_ctx.device_id = device_id_;
    return ge::SUCCESS;
  }

  void ReleaseOwnedMemory() {
    for (auto iter = owned_buffers_.rbegin(); iter != owned_buffers_.rend(); ++iter) {
      if (*iter != nullptr) {
        (void)aclrtFree(*iter);
      }
    }
    owned_buffers_.clear();
  }

 public:
  uint64_t SessionId() const {
    return session_id_;
  }

  RunModelInfo run_model_info_;
  ModelMetaInfo model_meta_info_;
  void *dump_manager_handle_ = nullptr;
  // profiling 实现：由 executor 直接持有，不依赖 libom2_dump.so
  std::unique_ptr<ge::dump::ProfilingImpl> profiling_impl_ = std::make_unique<ge::dump::ProfilingImpl>();
  ge::dump::ModelDumpInfo model_dump_info_{};
  std::vector<void *> owned_buffers_;
  // INTERNAL 常量数据源的实际字节数（FindInternalWeightBuf 输出），用于校验元数据 internal_weight_size
  size_t internal_weight_data_size_ = 0U;
  uint32_t model_id_ = 0U;
  int32_t device_id_ = -1;
  uint64_t session_id_ = 0U;
  bool has_model_ = false;
  // 工作内存是否由外部提供（load_arg.work_ptr）
  bool external_work_memory_ = false;
  // 加载后是否切换过 FM 基址：模型 SO 仍按加载期地址搬运 host 输入
  bool fm_base_refreshed_ = false;
  uint64_t step_id_ = 0U;
  // 静态模型借用的 allocator 集合保活至模型资源释放完成。
  std::shared_ptr<Allocators> load_allocators_;
  void *dynamic_context_ = nullptr;
  aclrtStream prof_stream_ = nullptr;
  Om2ModelExecutor *owner_ = nullptr;
  mutable std::mutex stream_attr_mutex_;
  // 当前档位维度值，由 SetDynamicSize 写入，GetCurrentShape 读取
  std::vector<uint64_t> cur_batch_size_;
  int32_t dynamic_type_ = 0;  // 0=FIXED
  std::vector<std::unique_ptr<gert::GertModelDataAippMeta>> aipp_infos_;
  // HCCL 任务句柄（GETaskInfo）实例状态：宿主服务 hccl_load_task 登记 / Cleanup 卸载模型前取回反注册
  std::vector<void *> hccl_loaded_tasks_;
};

Om2ModelExecutor::Om2ModelExecutor() : impl_(std::make_unique<Impl>()) {}

Om2ModelExecutor::~Om2ModelExecutor() {
  if (impl_) {
    impl_->Cleanup();
  }
}

ge::Status Om2ModelExecutor::Load(ge::ModelData &model_data, const Om2ModelLoadArg &load_arg,
                                  const uint64_t session_id) const {
  gert::GertModelData om2_data;
  GE_CHK_STATUS_RET_NOLOG(gert::DeserializeGertModelData(static_cast<const uint8_t *>(model_data.model_data),
                                                         model_data.model_len, &om2_data));
  if ((om2_data.manifest != nullptr) && (om2_data.manifest->model_num > 1U)) {
    GELOGE(ACL_ERROR_GE_PARAM_INVALID, "[OM2] the archive is an OM2 bundle, please load it with aclmdlBundle* APIs.");
    return ACL_ERROR_GE_PARAM_INVALID;
  }
  Om2ModelLoadArg load_arg_with_path = load_arg;
  load_arg_with_path.om_path = model_data.om_path;
  load_arg_with_path.weight_path = model_data.weight_path;
  return Load(om2_data, load_arg_with_path, session_id);
}

ge::Status Om2ModelExecutor::Load(const gert::GertModelData &model_data, const Om2ModelLoadArg &load_arg,
                                  const uint64_t session_id) const {
  GE_ASSERT_TRUE(!model_data.models.empty(), "[OM2] models are empty");
  GE_ASSERT_NOTNULL(model_data.models[0]);
  const auto execution_type = GetGertModelExecutionType(*model_data.models[0]);
  GE_ASSERT_TRUE(execution_type == GertModelExecutionType::kStatic ||
                 execution_type == GertModelExecutionType::kDynamic);
  // 同一 executor 重复 Load：先完整卸载上一模型（模型句柄、设备内存、dump/profiling 注册、SO、memfd、
  // 动态 context），否则旧模型资源会随 LoadFromOm2ModelData 的状态重置而泄漏（如未 Unload 的 model_handle）。
  // 必须在创建本次动态 context 之前执行：Cleanup 会销毁 impl_->dynamic_context_，若放在其后的
  // LoadFromOm2ModelData 内部，会误销毁刚写入的新 context 并泄漏已被覆盖的旧 context。
  // Cleanup 后重建 profiling 实现，使重载后的 executor 与新构造实例状态一致。
  if (impl_->has_model_) {
    impl_->Cleanup();
    impl_->profiling_impl_ = std::make_unique<ge::dump::ProfilingImpl>();
  }
  Om2ModelLoadArg effective_load_arg = load_arg;
  Om2SessionContext dynamic_session;
  GE_DISMISSABLE_GUARD(dynamic_load_cleanup, [this]() {
    if (impl_->dynamic_context_ != nullptr) {
      impl_->Cleanup();
    }
  });
  if (execution_type == GertModelExecutionType::kDynamic) {
    Om2DynamicCreateInput input;
    input.model_data = &model_data;
    input.session_id = session_id;
    input.device_id = static_cast<uint32_t>(load_arg.device_id);
    input.runtime_context_valid = 1U;
    input.rt_session = load_arg.rt_session;
    input.external_allocator = load_arg.external_allocator;
    Om2DynamicCreateOutput output;
    GE_ASSERT_SUCCESS(Om2DynamicApi::Instance().Create(input, output));
    impl_->dynamic_context_ = output.context;
    GE_ASSERT_NOTNULL(impl_->dynamic_context_);
    if (load_arg.session_ctx == nullptr) {
      dynamic_session.session_id = session_id;
      dynamic_session.external_var_addr = output.external_var_addr;
      dynamic_session.external_var_size = output.external_var_size;
      effective_load_arg.session_ctx = &dynamic_session;
    }
  }
  ge::ReadonlyByteBuffer weight_buf;
  std::vector<KernelBinInfo> kernel_bin_info;
  GE_CHK_STATUS_RET(impl_->LoadFromOm2ModelData(model_data, weight_buf, kernel_bin_info),
                    "[OM2][Load] Load from GertModelData failed.");
  const auto check_work_size_ret = impl_->CheckExternalWorkSize(effective_load_arg);
  if (check_work_size_ret != ge::SUCCESS) {
    return check_work_size_ret;
  }
  impl_->external_work_memory_ = (effective_load_arg.work_ptr != nullptr);
  impl_->fm_base_refreshed_ = false;
  GE_ASSERT_SUCCESS(impl_->LoadSharedObject());
  GE_ASSERT_SUCCESS(impl_->ResolveSymbols());
  GE_ASSERT_SUCCESS(impl_->CreateDumpManager(effective_load_arg));
  impl_->owner_ = const_cast<Om2ModelExecutor *>(this);
  GE_CHK_STATUS_RET(
      impl_->CreateAndLoadModelFromStruct(model_data, weight_buf, kernel_bin_info, effective_load_arg, session_id),
      "[OM2][Call][CreateAndLoadModelFromStruct] failed.");
  GE_DISMISS_GUARD(dynamic_load_cleanup);
  return ge::SUCCESS;
}

ge::Status Om2ModelExecutor::Load(const gert::GertModelData &model_data, const Om2ModelLoadArg &load_arg,
                                  const uint64_t session_id, void *stream) const {
  (void)stream;
  return Load(model_data, load_arg, session_id);
}

ge::Status Om2ModelExecutor::Run(std::vector<gert::Tensor *> &inputs, std::vector<gert::Tensor *> &outputs,
                                 const Om2ModelRunArg &run_arg) const {
  return impl_->Run(inputs, outputs, run_arg);
}

ge::Status Om2ModelExecutor::RunDynamicOnline(void *stream, const std::vector<gert::Tensor> &inputs,
                                              std::vector<gert::Tensor> &outputs,
                                              gert::Allocators *external_allocators) const {
  GE_ASSERT_TRUE(IsDynamicModel());
  std::vector<gert::Tensor *> input_ptrs;
  input_ptrs.reserve(inputs.size());
  for (const auto &input : inputs) {
    input_ptrs.emplace_back(const_cast<gert::Tensor *>(&input));
  }
  std::vector<gert::Tensor *> output_ptrs;
  output_ptrs.reserve(outputs.size());
  for (auto &output : outputs) {
    output_ptrs.emplace_back(&output);
  }
  Om2ModelRunArg run_arg;
  run_arg.external_allocator = external_allocators;
  return stream == nullptr ? Run(input_ptrs, output_ptrs, run_arg) : RunAsync(stream, input_ptrs, output_ptrs, run_arg);
}

ge::Status Om2ModelExecutor::RunAsync(void *const stream, std::vector<gert::Tensor *> &inputs,
                                      std::vector<gert::Tensor *> &outputs, const Om2ModelRunArg &run_arg) const {
  return impl_->RunAsync(stream, inputs, outputs, run_arg);
}

ge::Status Om2ModelExecutor::GetModelDescInfo(const std::vector<gert::GertTensorDesc> *&input_desc,
                                              const std::vector<gert::GertTensorDesc> *&output_desc,
                                              bool new_model_desc) const {
  return impl_->GetModelDescInfo(input_desc, output_desc, new_model_desc);
}

ge::Status Om2ModelExecutor::GetModelAttrs(std::vector<std::string> &dynamic_output_shape) const {
  return impl_->GetModelAttrs(dynamic_output_shape);
}

ge::Status Om2ModelExecutor::GetDynamicBatchInfo(std::vector<std::vector<int64_t>> &dynamic_batch_info,
                                                 int32_t &dynamic_type) const {
  return impl_->GetDynamicBatchInfo(dynamic_batch_info, dynamic_type);
}

ge::Status Om2ModelExecutor::GetUserDesignateShapeOrder(std::vector<std::string> &user_designate_shape_order) const {
  return impl_->GetUserDesignateShapeOrder(user_designate_shape_order);
}

ge::Status Om2ModelExecutor::SetDynamicSize(const std::vector<uint64_t> &batch_num, int32_t dynamic_type) {
  return impl_->SetDynamicSize(batch_num, dynamic_type);
}

ge::Status Om2ModelExecutor::GetCurrentShape(std::vector<int64_t> &batch_info, int32_t &dynamic_type) const {
  return impl_->GetCurrentShape(batch_info, dynamic_type);
}

const std::vector<std::vector<int64_t>> &Om2ModelExecutor::GetOriginInputDims() const {
  return impl_->GetOriginInputDims();
}

ge::Status Om2ModelExecutor::GetOpAttr(std::map<std::string, std::map<std::string, std::string>> &op_attr_map) const {
  return impl_->GetOpAttr(op_attr_map);
}

ge::Status Om2ModelExecutor::GetOpDescInfo(uint32_t device_id, uint32_t stream_id, uint32_t task_id,
                                           ge::OpDescInfo &op_desc_info) const {
  return impl_->GetOpDescInfo(device_id, stream_id, task_id, op_desc_info);
}

ge::Status Om2ModelExecutor::GetAippInfo(uint32_t index, ge::AippConfigInfo &aipp_info) const {
  return impl_->GetAippInfo(index, aipp_info);
}

ge::Status Om2ModelExecutor::GetAippType(uint32_t index, ge::InputAippType &aipp_type, size_t &aipp_data_index) const {
  return impl_->GetAippType(index, aipp_type, aipp_data_index);
}

ge::Status Om2ModelExecutor::GetOrigInputInfo(uint32_t index, ge::OriginInputInfo &orig_input_info) const {
  return impl_->GetOrigInputInfo(index, orig_input_info);
}

ge::Status Om2ModelExecutor::GetAllAippInputOutputDims(uint32_t index, std::vector<ge::InputOutputDims> &input_dims,
                                                       std::vector<ge::InputOutputDims> &output_dims) const {
  return impl_->GetAllAippInputOutputDims(index, input_dims, output_dims);
}

ge::Status Om2ModelExecutor::GetBatchInfoSize(size_t &shape_count) const {
  return impl_->GetBatchInfoSize(shape_count);
}

ge::Status Om2ModelExecutor::SetDynamicAippData(void *dynamic_input_addr, const uint64_t length,
                                                const std::vector<kAippDynamicBatchPara> &aipp_batch_para,
                                                const kAippDynamicPara &aipp_parms) {
  return impl_->SetDynamicAippData(dynamic_input_addr, length, aipp_batch_para, aipp_parms);
}

void *Om2ModelExecutor::GetModelDumpManager() const {
  return impl_->dump_manager_handle_;
}

bool Om2ModelExecutor::IsDynamicModel() const {
  return impl_->dynamic_context_ != nullptr;
}

uint32_t Om2ModelExecutor::GetModelId() const {
  return impl_->model_id_;
}

uint64_t Om2ModelExecutor::GetStepId() const {
  return impl_->step_id_;
}

aclrtStream Om2ModelExecutor::GetOrCreateProfStream() {
  if (impl_->prof_stream_ == nullptr) {
    GE_ASSERT_RT_OK(rtStreamCreateWithFlags(&impl_->prof_stream_, 0, RT_STREAM_FORBIDDEN_DEFAULT));
  }
  return impl_->prof_stream_;
}

uint64_t Om2ModelExecutor::SessionId() const {
  return impl_->SessionId();
}

ge::Status Om2ModelExecutor::UpdateFmMemBases(const uintptr_t mem_base, const size_t size) {
  return impl_->UpdateFmMemBases(mem_base, size);
}

ge::Status Om2ModelExecutor::SetStreamPriority(const int32_t priority) {
  return impl_->SetStreamPriority(priority);
}

ge::Status Om2ModelExecutor::GetStreamPriority(int32_t *priority) const {
  return impl_->GetStreamPriority(priority);
}

ge::Status Om2ModelExecutor::ReportProfilingRunInfoPreprocess(uint64_t model_id, uint64_t step_id,
                                                              aclrtStream stream) const {
  return impl_->ReportProfilingRunInfoPreprocess(model_id, step_id, stream);
}

ge::Status Om2ModelExecutor::ReportProfilingRunInfoPostprocess(uint64_t model_id, uint64_t step_id,
                                                               aclrtStream stream) const {
  return impl_->ReportProfilingRunInfoPostprocess(model_id, step_id, stream);
}

void Om2ModelExecutor::SaveProfilingTaskInfo(const GertModelTaskDesc &task_info) const {
  impl_->SaveProfilingTaskInfo(task_info);
}

ge::Status Om2ModelExecutor::ReportModelBaseInfo(const struct GertModelBaseInfo *info) {
  return impl_->ReportModelBaseInfo(info);
}

void Om2ModelExecutor::RecordHcclLoadedTask(void *task) {
  impl_->hccl_loaded_tasks_.push_back(task);
}

std::vector<void *> Om2ModelExecutor::TakeHcclLoadedTasks() {
  return std::exchange(impl_->hccl_loaded_tasks_, {});
}

ge::Status LoadOm2DataFromFile(const std::string &model_path, ge::ModelData &model_data) {
  GELOGI("Begin to load om2 model data from file, path: [%s]", model_path.c_str());
  const std::string file_path = ge::om2::RealPath(model_path.c_str());
  if (file_path.empty()) {
    REPORT_PREDEFINED_ERR_MSG(
        "E13026", std::vector<const char_t *>({"pathname", "reason"}),
        std::vector<const char_t *>({model_path.c_str(), "It is not a real path. Please check your model path."}));
    GELOGE(ACL_ERROR_GE_EXEC_MODEL_PATH_INVALID,
           "[Call][RealPath] File path is invalid. Please check your text file '%s'.", model_path.c_str());
    return ACL_ERROR_GE_EXEC_MODEL_PATH_INVALID;
  }

  std::ifstream fs(file_path, std::ios::binary);
  if (!fs.is_open()) {
    std::array<char_t, kMaxErrorStringLen + 1U> err_buf = {};
    const auto err_msg = mmGetErrorFormatMessage(mmGetErrorCode(), &err_buf[0], kMaxErrorStringLen);
    const std::string reason = ge::FormatErrnoReason(mmGetErrorCode(), err_msg);
    GELOGE(ACL_ERROR_GE_EXEC_MODEL_PATH_INVALID, "[Open][File]Failed, file %s, error %s", model_path.c_str(), err_msg);
    REPORT_PREDEFINED_ERR_MSG("E13001", std::vector<const char *>({"file", "errmsg"}),
                              std::vector<const char *>({model_path.c_str(), reason.c_str()}));
    return ACL_ERROR_GE_EXEC_MODEL_PATH_INVALID;
  }

  (void)fs.seekg(0, std::ifstream::end);
  const int64_t len = fs.tellg();
  GE_ASSERT_TRUE(len > 1U);
  (void)fs.seekg(0, std::ifstream::beg);

  auto *buffer = new (std::nothrow) char_t[static_cast<size_t>(len)];
  if (buffer == nullptr) {
    GELOGE(ge::FAILED, "[Alloc][Mem] Failed to alloc memory for om2, size: %lld bytes", len);
    return ge::FAILED;
  }

  (void)fs.read(buffer, len);

  model_data.model_data = buffer;
  model_data.model_len = len;
  model_data.om_path = file_path;
  GELOGI("Load om2 model data success, path: %s, size: %zu", model_path.c_str(), static_cast<size_t>(len));

  return ge::SUCCESS;
}

std::unique_ptr<Om2ModelExecutor> LoadOm2ExecutorFromData(ge::ModelData &model_data, const Om2ModelLoadArg &load_arg,
                                                          ge::Status &error_code) {
  auto executor = std::unique_ptr<Om2ModelExecutor>(new (std::nothrow) Om2ModelExecutor());
  if (executor == nullptr) {
    error_code = ge::FAILED;
    GELOGE(ge::FAILED, "Constructing Om2ModelExecutor failed.");
    return executor;
  }
  const uint64_t session_id = ResolveSessionId(load_arg);
  ParseDumpConfigBeforeLoad();
  error_code = executor->Load(model_data, load_arg, session_id);
  GE_ASSERT_SUCCESS(error_code);
  return executor;
}

std::unique_ptr<Om2ModelExecutor> LoadOm2ExecutorFromBundleData(const void *model_data, size_t model_size,
                                                                size_t model_index, const Om2ModelLoadArg &load_arg,
                                                                ge::graphStatus &error_code) {
  error_code = ge::SUCCESS;
  if ((model_data == nullptr) || (model_size == 0U)) {
    GELOGE(ACL_ERROR_GE_PARAM_INVALID, "[OM2][Bundle] bundle data is null or size is zero, index[%zu].", model_index);
    error_code = ACL_ERROR_GE_PARAM_INVALID;
    return nullptr;
  }
  gert::GertModelData sub_model_data;
  const uint32_t deserialize_ret = gert::DeserializeGertModelData(static_cast<const uint8_t *>(model_data), model_size,
                                                                  &sub_model_data, static_cast<uint32_t>(model_index));
  if (deserialize_ret != 0U) {
    GELOGE(ACL_ERROR_GE_PARAM_INVALID, "[OM2][Bundle] deserialize sub model failed, index[%zu], ret[%u].", model_index,
           deserialize_ret);
    error_code = ACL_ERROR_GE_PARAM_INVALID;
    return nullptr;
  }
  if ((sub_model_data.manifest == nullptr) || (sub_model_data.manifest->model_num <= 1U)) {
    GELOGE(ACL_ERROR_GE_PARAM_INVALID, "[OM2][Bundle] archive is not a bundle, index[%zu].", model_index);
    error_code = ACL_ERROR_GE_PARAM_INVALID;
    return nullptr;
  }
  // 反序列化将目标子模型单元放置在 models[model_index]（前序下标为空占位），
  // 而 executor 内部按单模型语义访问 models[0]，此处将目标单元压缩搬移至下标 0
  if ((sub_model_data.models.size() <= model_index) || (sub_model_data.models[model_index] == nullptr)) {
    GELOGE(ACL_ERROR_GE_PARAM_INVALID, "[OM2][Bundle] sub model unit is null, index[%zu].", model_index);
    error_code = ACL_ERROR_GE_PARAM_INVALID;
    return nullptr;
  }
  if (model_index > 0U) {
    std::vector<std::unique_ptr<gert::GertModelDataModel>> compacted_models;
    compacted_models.emplace_back(std::move(sub_model_data.models[model_index]));
    sub_model_data.models = std::move(compacted_models);
  }
  auto executor = std::unique_ptr<Om2ModelExecutor>(new (std::nothrow) Om2ModelExecutor());
  if (executor == nullptr) {
    error_code = ge::FAILED;
    GELOGE(ge::FAILED, "[OM2][Bundle] constructing Om2ModelExecutor failed, index[%zu].", model_index);
    return executor;
  }
  const uint64_t session_id = ResolveSessionId(load_arg);
  ParseDumpConfigBeforeLoad();
  error_code = executor->Load(sub_model_data, load_arg, session_id);
  if (error_code != ge::SUCCESS) {
    GELOGE(error_code, "[OM2][Bundle] load sub model executor failed, index[%zu], ret[%u].", model_index, error_code);
    return nullptr;
  }
  return executor;
}

namespace {

// 单模型查询接口互斥校验：Bundle 归档必须走 aclmdlBundleQueryInfo* 接口
ge::Status RejectBundleArchiveForSingleModelQuery(const gert::GertModelData &om2_data) {
  if ((om2_data.manifest != nullptr) && (om2_data.manifest->model_num > 1U)) {
    GELOGE(ACL_ERROR_GE_PARAM_INVALID,
           "[OM2][Query] the archive is an OM2 bundle, please query it with aclmdlBundleQueryInfo* APIs.");
    return ACL_ERROR_GE_PARAM_INVALID;
  }
  return ge::SUCCESS;
}

// 单模型查询接口公共判空：models 非空且 models[0]/model_meta 非空，与 Bundle 版 QuerySubModel* 判空口径一致。
// 反序列化正常产出时不会触发，用于抵御结构体被外部构造或反序列化行为变更导致的空指针解引用。
ge::Status GetSingleModelUnitForQuery(gert::GertModelData &om2_data, gert::GertModelDataModel *&unit) {
  unit = nullptr;
  GE_ASSERT_TRUE(!om2_data.models.empty(), "[OM2][Query] models are empty");
  GE_ASSERT_NOTNULL(om2_data.models[0], "[OM2][Query] models[0] is null.");
  GE_ASSERT_NOTNULL(om2_data.models[0]->model_meta, "[OM2][Query] model_meta is null.");
  unit = om2_data.models[0].get();
  return ge::SUCCESS;
}

// 通过按类别反序列化接口实现部分查询（原 GertQueryMemAndWeightSize 语义）
ge::Status QueryMemAndWeightSizeFromData(const void *model_data, const size_t model_size, size_t &work_size,
                                         size_t &internal_weight_size) {
  gert::GertModelData meta_data;
  const uint32_t meta_ret =
      gert::DeserializeGertModelMeta(static_cast<const uint8_t *>(model_data), model_size, &meta_data);
  GE_ASSERT_TRUE(meta_ret == 0U, "[OM2][Query] Deserialize model meta failed, ret = %u.", meta_ret);
  GE_CHK_STATUS_RET_NOLOG(RejectBundleArchiveForSingleModelQuery(meta_data));
  gert::GertModelDataModel *meta_unit = nullptr;
  GE_CHK_STATUS_RET_NOLOG(GetSingleModelUnitForQuery(meta_data, meta_unit));
  work_size = static_cast<size_t>(meta_unit->model_meta->work_size);

  gert::GertModelData config_data;
  const uint32_t config_ret =
      gert::DeserializeGertConstantsConfig(static_cast<const uint8_t *>(model_data), model_size, &config_data);
  GE_ASSERT_TRUE(config_ret == 0U, "[OM2][Query] Deserialize constants config failed, ret = %u.", config_ret);
  gert::GertModelDataModel *config_unit = nullptr;
  GE_CHK_STATUS_RET_NOLOG(GetSingleModelUnitForQuery(config_data, config_unit));
  GE_ASSERT_NOTNULL(config_unit->constants_config, "[OM2][Query] constants_config is null.");
  internal_weight_size = static_cast<size_t>(config_unit->constants_config->internal_weight_size);
  return ge::SUCCESS;
}

// 通过按类别反序列化接口实现部分查询（主线 GetOm2WorkspaceSize 语义，
// 保留其 zero_copy_size 不得大于 work_size 的校验）
ge::Status QueryWorkspaceSizeFromData(const void *model_data, const size_t model_size, bool query_zero_copy_size,
                                      size_t &work_size, size_t &zero_copy_size) {
  gert::GertModelData om2_data;
  const uint32_t ret = gert::DeserializeGertModelMeta(static_cast<const uint8_t *>(model_data), model_size, &om2_data);
  GE_ASSERT_TRUE(ret == 0U, "[OM2][Query] Deserialize model meta failed, ret = %u.", ret);
  GE_CHK_STATUS_RET_NOLOG(RejectBundleArchiveForSingleModelQuery(om2_data));
  gert::GertModelDataModel *unit = nullptr;
  GE_CHK_STATUS_RET_NOLOG(GetSingleModelUnitForQuery(om2_data, unit));
  work_size = static_cast<size_t>(unit->model_meta->work_size);
  zero_copy_size = query_zero_copy_size ? static_cast<size_t>(unit->model_meta->zero_copy_size) : 0U;
  if (zero_copy_size > work_size) {
    GELOGE(ACL_ERROR_GE_PARAM_INVALID, "[OM2][Check] zero_copy_size[%zu] is larger than work_size[%zu].",
           zero_copy_size, work_size);
    return ACL_ERROR_GE_PARAM_INVALID;
  }
  return ge::SUCCESS;
}

// 通过按类别反序列化接口实现部分查询（原 GertQueryModelMetadata 语义）
ge::Status QueryModelMetadataFromData(const void *model_data, const size_t model_size,
                                      std::vector<gert::GertTensorDesc> &input_desc,
                                      std::vector<gert::GertTensorDesc> &input_desc_v2,
                                      std::vector<gert::GertTensorDesc> &output_desc,
                                      std::vector<gert::GertTensorDesc> &output_desc_v2) {
  gert::GertModelData om2_data;
  const uint32_t ret = gert::DeserializeGertModelMeta(static_cast<const uint8_t *>(model_data), model_size, &om2_data);
  GE_ASSERT_TRUE(ret == 0U, "[OM2][Query] Deserialize model meta failed, ret = %u.", ret);
  GE_CHK_STATUS_RET_NOLOG(RejectBundleArchiveForSingleModelQuery(om2_data));
  gert::GertModelDataModel *unit = nullptr;
  GE_CHK_STATUS_RET_NOLOG(GetSingleModelUnitForQuery(om2_data, unit));
  input_desc = std::move(unit->model_meta->input_desc);
  input_desc_v2 = std::move(unit->model_meta->input_desc_v2);
  output_desc = std::move(unit->model_meta->output_desc);
  output_desc_v2 = std::move(unit->model_meta->output_desc_v2);
  return ge::SUCCESS;
}

}  // namespace

ge::Status GetOm2MemAndWeightSize(const std::string &model_path, size_t &work_size, size_t &internal_weight_size) {
  ge::ModelData model_data;
  GE_CHK_STATUS_RET(LoadOm2DataFromFile(model_path, model_data), "[OM2][Query] Load model data from file failed.");
  std::shared_ptr<void> data_guarder(model_data.model_data, [](const void *const p) {
    if (p != nullptr) {
      delete[] static_cast<const uint8_t *>(p);
    }
  });
  return QueryMemAndWeightSizeFromData(model_data.model_data, model_data.model_len, work_size, internal_weight_size);
}

ge::Status GetOm2MemAndWeightSize(const void *model_data, size_t model_size, size_t &work_size,
                                  size_t &internal_weight_size) {
  return QueryMemAndWeightSizeFromData(model_data, model_size, work_size, internal_weight_size);
}

ge::Status GetOm2WorkspaceSize(const std::string &model_path, bool query_zero_copy_size, size_t &work_size,
                               size_t &zero_copy_size) {
  ge::ModelData model_data;
  GE_CHK_STATUS_RET(LoadOm2DataFromFile(model_path, model_data), "[OM2][Query] Load model data from file failed.");
  std::shared_ptr<void> data_guarder(model_data.model_data, [](const void *const p) {
    if (p != nullptr) {
      delete[] static_cast<const uint8_t *>(p);
    }
  });
  return QueryWorkspaceSizeFromData(model_data.model_data, model_data.model_len, query_zero_copy_size, work_size,
                                    zero_copy_size);
}

ge::Status GetOm2WorkspaceSize(const void *model_data, size_t model_size, bool query_zero_copy_size, size_t &work_size,
                               size_t &zero_copy_size) {
  return QueryWorkspaceSizeFromData(model_data, model_size, query_zero_copy_size, work_size, zero_copy_size);
}

ge::Status GetOm2ModelMetadata(const std::string &model_path, std::vector<gert::GertTensorDesc> &input_desc,
                               std::vector<gert::GertTensorDesc> &input_desc_v2,
                               std::vector<gert::GertTensorDesc> &output_desc,
                               std::vector<gert::GertTensorDesc> &output_desc_v2) {
  ge::ModelData model_data;
  GE_CHK_STATUS_RET(LoadOm2DataFromFile(model_path, model_data), "[OM2][Query] Load model data from file failed.");
  std::shared_ptr<void> data_guarder(model_data.model_data, [](const void *const p) {
    if (p != nullptr) {
      delete[] static_cast<const uint8_t *>(p);
    }
  });
  return QueryModelMetadataFromData(model_data.model_data, model_data.model_len, input_desc, input_desc_v2, output_desc,
                                    output_desc_v2);
}

ge::Status GetOm2ModelMetadata(const void *model_data, size_t model_size, std::vector<gert::GertTensorDesc> &input_desc,
                               std::vector<gert::GertTensorDesc> &input_desc_v2,
                               std::vector<gert::GertTensorDesc> &output_desc,
                               std::vector<gert::GertTensorDesc> &output_desc_v2) {
  return QueryModelMetadataFromData(model_data, model_size, input_desc, input_desc_v2, output_desc, output_desc_v2);
}

namespace {
// 反序列化子模型 model_meta 并校验 Bundle manifest；index 为 0 时解析输出 model_num。
// global_shared_var_size 同在 model_meta 内，一并输出，避免为它再解析一次归档。
ge::Status QuerySubModelWorkSize(const uint8_t *bytes, const size_t size, const size_t index, size_t &work_size,
                                 size_t &model_num, size_t &shared_var_size) {
  gert::GertModelData meta_data;
  const uint32_t meta_ret = gert::DeserializeGertModelMeta(bytes, size, &meta_data, static_cast<uint32_t>(index));
  if (meta_ret != 0U) {
    GELOGE(ACL_ERROR_GE_PARAM_INVALID, "[OM2][Bundle] deserialize sub model meta failed, index[%zu], ret[%u].", index,
           meta_ret);
    return ACL_ERROR_GE_PARAM_INVALID;
  }
  GE_ASSERT_NOTNULL(meta_data.manifest);
  if (index == 0U) {
    if (meta_data.manifest->model_num < 2U) {
      GELOGE(ACL_ERROR_GE_PARAM_INVALID,
             "[OM2][Bundle] model data is not a bundle archive or model_num is invalid, model_num=%" PRIu64 ".",
             meta_data.manifest->model_num);
      return ACL_ERROR_GE_PARAM_INVALID;
    }
    model_num = static_cast<size_t>(meta_data.manifest->model_num);
  }
  GE_ASSERT_TRUE((meta_data.models.size() > index) && (meta_data.models[index] != nullptr),
                 "[OM2][Bundle] sub model is empty, index[%zu].", index);
  GE_ASSERT_NOTNULL(meta_data.models[index]->model_meta);
  work_size = static_cast<size_t>(meta_data.models[index]->model_meta->work_size);
  shared_var_size = static_cast<size_t>(meta_data.models[index]->model_meta->global_shared_var_size);
  return ge::SUCCESS;
}

// 反序列化子模型 constants_config（仅配置部分），输出内置权重规模
ge::Status QuerySubModelWeightSize(const uint8_t *bytes, const size_t size, const size_t index,
                                   size_t &internal_weight_size) {
  gert::GertModelData config_data;
  const uint32_t config_ret =
      gert::DeserializeGertConstantsConfig(bytes, size, &config_data, static_cast<uint32_t>(index));
  if (config_ret != 0U) {
    GELOGE(ACL_ERROR_GE_PARAM_INVALID,
           "[OM2][Bundle] deserialize sub model constants config failed, index[%zu], "
           "ret[%u].",
           index, config_ret);
    return ACL_ERROR_GE_PARAM_INVALID;
  }
  GE_ASSERT_TRUE((config_data.models.size() > index) && (config_data.models[index] != nullptr),
                 "[OM2][Bundle] sub model is empty, index[%zu].", index);
  GE_ASSERT_NOTNULL(config_data.models[index]->constants_config);
  internal_weight_size = static_cast<size_t>(config_data.models[index]->constants_config->internal_weight_size);
  return ge::SUCCESS;
}

// 逐子模型按类别反序列化（model_meta + constants_config），收集规模信息与最大 global_shared_var_size
ge::Status CollectBundleInfo(const void *data, const size_t size, std::vector<std::pair<size_t, size_t>> &model_sizes,
                             size_t &var_size) {
  if ((data == nullptr) || (size == 0U)) {
    GELOGE(ACL_ERROR_GE_PARAM_INVALID, "[OM2][Bundle] model data is null or size is zero.");
    return ACL_ERROR_GE_PARAM_INVALID;
  }
  const auto *bytes = static_cast<const uint8_t *>(data);
  size_t model_num = 0U;
  size_t index = 0U;
  do {
    size_t work_size = 0U;
    size_t shared_var_size = 0U;
    const auto meta_status = QuerySubModelWorkSize(bytes, size, index, work_size, model_num, shared_var_size);
    GE_CHK_STATUS_RET_NOLOG(meta_status);
    size_t internal_weight_size = 0U;
    const auto weight_status = QuerySubModelWeightSize(bytes, size, index, internal_weight_size);
    GE_CHK_STATUS_RET_NOLOG(weight_status);
    model_sizes.emplace_back(work_size, internal_weight_size);
    var_size = std::max(var_size, shared_var_size);
    ++index;
  } while (index < model_num);
  return ge::SUCCESS;
}
}  // namespace

ge::Status GetOm2BundleInfo(const void *data, size_t size, std::vector<std::pair<size_t, size_t>> &model_sizes,
                            size_t &var_size) {
  model_sizes.clear();
  var_size = 0U;
  return CollectBundleInfo(data, size, model_sizes, var_size);
}

ge::Status IsOm2Model(const void *data, size_t size, bool &is_support) {
  if (data == nullptr) {
    REPORT_PREDEFINED_ERR_MSG("E10001", std::vector<const char *>({"parameter", "value", "reason"}),
                              std::vector<const char *>({"data", "nullptr", "Model data cannot be nullptr."}));
    GELOGE(ACL_ERROR_GE_PARAM_INVALID, "[Check][Param] Invalid om2 model. Model data cannot be nullptr.");
    return ACL_ERROR_GE_PARAM_INVALID;
  }

  if (size < FILE_MAGIC_HEADER_SIZE) {
    const std::string err_msg =
        "Model data size must be greater than or equal to " + std::to_string(FILE_MAGIC_HEADER_SIZE) + ".";
    REPORT_PREDEFINED_ERR_MSG("E10001", std::vector<const char *>({"parameter", "value", "reason"}),
                              std::vector<const char *>({"size", std::to_string(size).c_str(), err_msg.c_str()}));
    GELOGE(ACL_ERROR_GE_EXEC_MODEL_DATA_SIZE_INVALID,
           "[Check][Param] Invalid om2 model. Model data size %zu must be greater than or equal to %zu.", size,
           FILE_MAGIC_HEADER_SIZE);
    return ACL_ERROR_GE_EXEC_MODEL_DATA_SIZE_INVALID;
  }

  is_support = std::memcmp(data, OM2_MAGIC, FILE_MAGIC_HEADER_SIZE) == 0;
  return ge::SUCCESS;
}

ge::Status IsOm2Model(const char *file_path, bool &is_support) {
  const std::string real_path = ge::om2::RealPath(file_path);
  if (real_path.empty()) {
    std::array<char_t, kMaxErrorStringLen + 1U> err_buf = {};
    const auto err_msg = mmGetErrorFormatMessage(mmGetErrorCode(), err_buf.data(), kMaxErrorStringLen);
    std::string reason = ge::FormatErrnoReason(mmGetErrorCode(), err_msg);
    REPORT_PREDEFINED_ERR_MSG("E13000", std::vector<const char *>({"path", "errmsg"}),
                              std::vector<const char *>({file_path, reason.c_str()}));
    GELOGE(ACL_ERROR_GE_EXEC_MODEL_PATH_INVALID, "[Check][Param]Model file path %s is invalid", file_path);
    return ACL_ERROR_GE_EXEC_MODEL_PATH_INVALID;
  }

  std::ifstream file(file_path, std::ios::binary);
  if (!file.is_open()) {
    std::array<char_t, kMaxErrorStringLen + 1U> err_buf = {};
    const auto err_msg = mmGetErrorFormatMessage(mmGetErrorCode(), &err_buf[0], kMaxErrorStringLen);
    const std::string reason = ge::FormatErrnoReason(mmGetErrorCode(), err_msg);
    GELOGE(ACL_ERROR_GE_EXEC_MODEL_PATH_INVALID, "[Open][File]Failed, file %s, error %s", file_path, err_msg);
    REPORT_PREDEFINED_ERR_MSG("E13001", std::vector<const char *>({"file", "errmsg"}),
                              std::vector<const char *>({file_path, reason.c_str()}));
    return ACL_ERROR_GE_EXEC_MODEL_PATH_INVALID;
  }

  (void)file.seekg(0, std::ifstream::end);
  const std::streamoff raw_len = file.tellg();
  if (file.fail() || (raw_len < 0)) {
    std::array<char_t, kMaxErrorStringLen + 1U> err_buf = {};
    const auto err_msg = mmGetErrorFormatMessage(mmGetErrorCode(), &err_buf[0], kMaxErrorStringLen);
    const std::string reason = ge::FormatErrnoReason(mmGetErrorCode(), err_msg);
    GELOGE(ACL_ERROR_GE_EXEC_MODEL_PATH_INVALID, "[Seek][File]Failed to get size of file %s, error %s", file_path,
           err_msg);
    REPORT_PREDEFINED_ERR_MSG("E13001", std::vector<const char *>({"file", "errmsg"}),
                              std::vector<const char *>({file_path, reason.c_str()}));
    return ACL_ERROR_GE_EXEC_MODEL_PATH_INVALID;
  }
  const size_t len = static_cast<size_t>(raw_len);
  (void)file.seekg(0, std::ifstream::beg);
  if (file.fail()) {
    std::array<char_t, kMaxErrorStringLen + 1U> err_buf = {};
    const auto err_msg = mmGetErrorFormatMessage(mmGetErrorCode(), &err_buf[0], kMaxErrorStringLen);
    const std::string reason = ge::FormatErrnoReason(mmGetErrorCode(), err_msg);
    GELOGE(ACL_ERROR_GE_EXEC_MODEL_PATH_INVALID, "[Seek][File]Failed to rewind file %s, error %s", file_path, err_msg);
    REPORT_PREDEFINED_ERR_MSG("E13001", std::vector<const char *>({"file", "errmsg"}),
                              std::vector<const char *>({file_path, reason.c_str()}));
    return ACL_ERROR_GE_EXEC_MODEL_PATH_INVALID;
  }
  if (len < FILE_MAGIC_HEADER_SIZE) {
    const std::string reason = "Invalid om2 file. The model data size " + std::to_string(len) + " is smaller than " +
                               std::to_string(FILE_MAGIC_HEADER_SIZE) + ".";
    (void)REPORT_PREDEFINED_ERR_MSG("E10001", std::vector<const char *>({"parameter", "value", "reason"}),
                                    std::vector<const char *>({"file_path", file_path, reason.c_str()}));
    GELOGE(ACL_ERROR_GE_EXEC_MODEL_DATA_SIZE_INVALID,
           "[Check][Param] Invalid om2 model. Model data size %" PRIu64 " must be greater than or equal to %zu.", len,
           FILE_MAGIC_HEADER_SIZE);
    return ACL_ERROR_GE_EXEC_MODEL_DATA_SIZE_INVALID;
  }

  uint8_t magic[FILE_MAGIC_HEADER_SIZE] = {};
  file.read(reinterpret_cast<char *>(magic), FILE_MAGIC_HEADER_SIZE);
  const std::streamsize raw_read_len = file.gcount();
  const size_t read_len = (raw_read_len > 0) ? static_cast<size_t>(raw_read_len) : 0U;

  GE_ASSERT_SUCCESS(IsOm2Model(magic, read_len, is_support));
  return ge::SUCCESS;
}

}  // namespace gert
