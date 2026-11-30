/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */
/*
 * Utility functions for GertModelData structures.
 * All functions are inline - no exported symbols, no SO dependency.
 */

#ifndef INC_FRAMEWORK_COMMON_GERT_MODEL_DATA_UTILS_H_
#define INC_FRAMEWORK_COMMON_GERT_MODEL_DATA_UTILS_H_

#include "framework/om2/model_data/gert_model_data.h"

#include <securec.h>
#include <cstddef>
#include <cstring>
#include <memory>
#include <string>
#include "common/checker.h"

namespace gert {

inline GertModelDataConstPlacement GetGertModelConstPlacement(const GertModelDataConstMeta &meta) {
  if (meta.struct_size < offsetof(GertModelDataConstMeta, placement) + sizeof(meta.placement)) {
    return GertModelDataConstPlacement::kUnspecified;
  }
  return meta.placement;
}

inline bool HasHostInternalConstants(const GertModelDataConstantsConfig &config) {
  for (const auto &meta : config.consts) {
    if ((meta != nullptr) && (meta->type != nullptr) && (std::strcmp(meta->type.get(), "INTERNAL") == 0) &&
        (GetGertModelConstPlacement(*meta) == GertModelDataConstPlacement::kHost)) {
      return true;
    }
  }
  return false;
}

inline const GertModelDataFile *GetGertModelExecConstArtifact(const GertModelDataRuntime &runtime) {
  // GertModelDataRuntime is non-standard-layout. Its field offsets are covered by the OM2 ABI layout tests.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Winvalid-offsetof"
  constexpr auto kExecConstArtifactEnd =
      offsetof(GertModelDataRuntime, exec_const_artifact) + sizeof(runtime.exec_const_artifact);
#pragma GCC diagnostic pop
  if (runtime.struct_size < kExecConstArtifactEnd) {
    return nullptr;
  }
  return &runtime.exec_const_artifact;
}

inline const GertModelDataSoBins *GetGertModelSoBins(const GertModelData &model_data) {
  if (model_data.struct_size < offsetof(GertModelData, so_bins) + sizeof(model_data.so_bins)) {
    return nullptr;
  }
  return model_data.so_bins.get();
}

inline GertModelExecutionType GetGertModelExecutionType(const GertModelDataModel &model) {
  if (model.struct_size < offsetof(GertModelDataModel, execution_type) + sizeof(model.execution_type)) {
    return GertModelExecutionType::kStatic;
  }
  return model.execution_type;
}

// 内存申请大小合法性校验上限（G.RES.02）：单字符串/权重 buffer 上限 10 GiB
inline constexpr uint64_t kMaxStrAllocSize = 10ULL * 1024ULL * 1024ULL * 1024ULL;

inline std::unique_ptr<char[]> GertMakeStr(const char *s) {
  if (s == nullptr) {
    return nullptr;
  }
  const uint64_t len = std::strlen(s) + 1U;
  if (len > kMaxStrAllocSize) {
    GELOGE(ge::FAILED, "[OM2] GertMakeStr len %zu exceeds limit %" PRIu64, len,
           static_cast<uint64_t>(kMaxStrAllocSize));
    return nullptr;
  }
  auto p = std::make_unique<char[]>(len);
  errno_t sec_ret = memcpy_s(p.get(), len, s, len);
  if (sec_ret != EOK) {
    GELOGE(ge::FAILED, "[OM2] GertMakeStr memcpy_s failed, ret = %d", sec_ret);
    return nullptr;
  }
  return p;
}

inline std::unique_ptr<char[]> GertMakeStr(const std::string &s) {
  if (s.empty()) {
    return nullptr;
  }
  const uint64_t len = s.size() + 1U;
  if (len > kMaxStrAllocSize) {
    GELOGE(ge::FAILED, "[OM2] GertMakeStr len %zu exceeds limit %" PRIu64, len,
           static_cast<uint64_t>(kMaxStrAllocSize));
    return nullptr;
  }
  auto p = std::make_unique<char[]>(len);
  errno_t sec_ret = memcpy_s(p.get(), len, s.data(), s.size());
  if (sec_ret != EOK) {
    GELOGE(ge::FAILED, "[OM2] GertMakeStr memcpy_s failed, ret = %d", sec_ret);
    return nullptr;
  }
  p[s.size()] = '\0';
  return p;
}

// 深拷贝已有字符串字段；null 保持 null，替代 GertMakeStr(GertGetStr(s)) 嵌套写法
inline std::unique_ptr<char[]> GertMakeStr(const std::unique_ptr<char[]> &s) {
  return GertMakeStr(s.get());
}

inline std::unique_ptr<char[]> GertMakeBytes(const void *data, uint64_t size) {
  if (data == nullptr || size == 0U) {
    return nullptr;
  }
  if (size > kMaxStrAllocSize) {
    GELOGE(ge::FAILED, "[OM2] GertMakeBytes size %" PRIu64 " exceeds limit %" PRIu64, size,
           static_cast<uint64_t>(kMaxStrAllocSize));
    return nullptr;
  }
  auto p = std::make_unique<char[]>(static_cast<size_t>(size));
  errno_t sec_ret = memcpy_s(p.get(), size, data, size);
  if (sec_ret != EOK) {
    GELOGE(ge::FAILED, "[OM2] GertMakeBytes memcpy_s failed, ret = %d", sec_ret);
    return nullptr;
  }
  return p;
}

// 构造 GertModelDataFile::data 的拥有态副本（独立分配 + memcpy；视图场景直接构造 ReadonlyByteBuffer）
inline ge::ReadonlyByteBuffer GertMakeFileData(const void *data, const uint64_t size) {
  if (data == nullptr || size == 0U) {
    return ge::ReadonlyByteBuffer(nullptr, ge::ConditionalDeleter{false});
  }
  if (size > kMaxStrAllocSize) {
    GELOGE(ge::FAILED, "[OM2] GertMakeFileData size %" PRIu64 " exceeds limit %" PRIu64, size,
           static_cast<uint64_t>(kMaxStrAllocSize));
    return ge::ReadonlyByteBuffer(nullptr, ge::ConditionalDeleter{false});
  }
  auto p = std::make_unique<uint8_t[]>(static_cast<size_t>(size));
  errno_t sec_ret = memcpy_s(p.get(), static_cast<size_t>(size), data, static_cast<size_t>(size));
  if (sec_ret != EOK) {
    GELOGE(ge::FAILED, "[OM2] GertMakeFileData memcpy_s failed, ret = %d", sec_ret);
    return ge::ReadonlyByteBuffer(nullptr, ge::ConditionalDeleter{false});
  }
  return ge::ReadonlyByteBuffer(p.release(), ge::ConditionalDeleter{true});
}

inline const char *GertGetStr(const std::unique_ptr<char[]> &s) {
  return s ? s.get() : "";
}

// 统一初始化顶层目录聚合结构（幂等）：反序列化/Build 入口内含，直接构造 GertModelData 的场景需显式调用
inline void InitGertModelData(GertModelData &model_data) {
  if (model_data.manifest == nullptr) {
    model_data.manifest = std::make_unique<GertModelDataManifest>();
  }
  if (model_data.constants == nullptr) {
    model_data.constants = std::make_unique<GertModelDataConstants>();
  }
  if (model_data.kernels == nullptr) {
    model_data.kernels = std::make_unique<GertModelDataKernels>();
  }
  if (model_data.custom_ops == nullptr) {
    model_data.custom_ops = std::make_unique<GertModelDataCustomOps>();
  }
  if (model_data.variables == nullptr) {
    model_data.variables = std::make_unique<GertModelDataVariables>();
  }
}

// 追加并初始化一个模型单元；不修改已有模型或包级资源，so_bins 仍由需要它的构建流程按需创建。
inline void InitGertModelDataUnit(GertModelData &model_data) {
  auto &unit = *model_data.models.emplace_back(std::make_unique<GertModelDataModel>());
  unit.runtime = std::make_unique<GertModelDataRuntime>();
  unit.model_meta = std::make_unique<GertModelDataModelMeta>();
  unit.constants_config = std::make_unique<GertModelDataConstantsConfig>();
  unit.debug = std::make_unique<GertModelDataDebug>();
}

// 从身份字段构造（size = 0，shape_range 为空，长尾字段调用方后赋值）
inline GertTensorDesc MakeGertTensorDesc(const std::string &name, ge::DataType data_type, ge::Format format,
                                         std::vector<int64_t> shape) {
  GertTensorDesc desc;
  desc.name = GertMakeStr(name);
  desc.data_type = data_type;
  desc.format = format;
  desc.shape = std::move(shape);
  return desc;
}

// 深拷贝构造：GertTensorDesc 含 unique_ptr 成员、拷贝构造/赋值被删除，复制需经此函数（name 独立分配）
inline GertTensorDesc MakeGertTensorDesc(const GertTensorDesc &other) {
  GertTensorDesc desc;
  desc.size = other.size;
  desc.data_type = other.data_type;
  desc.format = other.format;
  desc.name = GertMakeStr(other.name);
  desc.shape = other.shape;
  desc.shape_range = other.shape_range;
  return desc;
}

// 深拷贝构造：GertModelDataAippMeta 含 unique_ptr 成员、拷贝构造/赋值被删除，复制需经此函数（null 元素跳过）
inline std::unique_ptr<GertModelDataAippMeta> MakeGertModelDataAippMeta(const GertModelDataAippMeta &other) {
  auto meta = std::make_unique<GertModelDataAippMeta>();
  meta->aipp_type = other.aipp_type;
  meta->aipp_data_index = other.aipp_data_index;
  if (other.aipp_config_info != nullptr) {
    meta->aipp_config_info = std::make_unique<ge::AippConfigInfo>(*other.aipp_config_info);
  }
  for (const auto &d : other.aipp_input_dims) {
    if (d != nullptr) {
      (void)meta->aipp_input_dims.emplace_back(std::make_unique<ge::InputOutputDims>(*d));
    }
  }
  for (const auto &d : other.aipp_output_dims) {
    if (d != nullptr) {
      (void)meta->aipp_output_dims.emplace_back(std::make_unique<ge::InputOutputDims>(*d));
    }
  }
  if (other.orig_input_info != nullptr) {
    meta->orig_input_info = std::make_unique<ge::OriginInputInfo>(*other.orig_input_info);
  }
  return meta;
}

}  // namespace gert

#endif  // INC_FRAMEWORK_COMMON_GERT_MODEL_DATA_UTILS_H_
