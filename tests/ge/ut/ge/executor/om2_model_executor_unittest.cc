/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "common/om2/om2_online_prepare_data.h"
#include <gtest/gtest.h>
#include "mockcpp/mockcpp.hpp"

#include <cstring>
#include <cstdlib>
#include <dirent.h>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

#include <unistd.h>

#include "framework/runtime/dump/model_dump_manager.h"
#include "framework/runtime/dump/dump_config.h"
#include "framework/runtime/dump/dump_callback_manager.h"
#include "framework/runtime/om2_model_executor.h"
#include "framework/runtime/mem_allocator.h"
#include "framework/runtime/rt_session.h"
#include "ge/ge_ir_build.h"
#include "common/env_path.h"
#include "common/util/error_manager/error_manager.h"
#include "framework/common/json_file.h"
#include "depends/ascendcl/src/ascendcl_stub.h"
#include "depends/runtime/src/runtime_stub.h"
#include "framework/common/zip_archive_writer.h"
#include "common/path_utils.h"
#include "graph/utils/file_utils.h"
#include "mmpa/mmpa_api.h"
#include "graph_metadef/depends/checker/tensor_check_utils.h"
#include "ge/ge_error_codes.h"
#include "rt_external_mem.h"
#include "framework/common/gert_model_data_deserialize.h"
#include "framework/common/gert_model_data_utils.h"
#include "framework/common/gert_model_data_deserialize.h"
#include "runtime/om2/om2_rt_var_manager.h"
#include "runtime/om2/om2_model_manager.h"
#include "runtime/om2/om2_dynamic_loader.h"
#include "framework/om2/model_api/om2_model_api.h"

namespace ge {
namespace {
constexpr const char *kOm2BaseName = "om2_model_executor_test";
constexpr const char *kModelName = "g1";
constexpr uint32_t kTestModelId = 9527U;
constexpr uintptr_t kFakeRtModelHandleValue = 0x12345678U;

struct ModelDataHolder {
  ge::ModelData model_data{};
  std::unique_ptr<char[]> buffer;
  std::shared_ptr<uint8_t> shared_buffer;
};

struct DynamicApiMock {
  uint32_t create_count = 0U;
  uint32_t destroy_count = 0U;
  uint32_t run_count = 0U;
  Status create_status = SUCCESS;
  Status load_status = SUCCESS;
  Om2DynamicCreateInput input;
  GertModelDynamicLoadConfig load_config;
  std::string trace_file;

  void Trace(const char *event) const {
    if (!trace_file.empty()) {
      std::ofstream(trace_file, std::ios::app) << event << '\n';
    }
  }

  static DynamicApiMock *current;
  static Status Create(gert::Om2DynamicApi *, const Om2DynamicCreateInput &input, Om2DynamicCreateOutput &output) {
    ++current->create_count;
    current->input = input;
    current->Trace("dynamic_create");
    if (current->create_status == SUCCESS) {
      output.context = current;
    }
    return current->create_status;
  }
  static Status PrepareConstants(gert::Om2DynamicApi *, void *context, void **, uint64_t) {
    EXPECT_EQ(context, current);
    return SUCCESS;
  }
  static Status PrepareLoad(gert::Om2DynamicApi *, void *context, GertModelLoadConfig &config) {
    EXPECT_EQ(context, current);
    current->load_config.rt_session = current->input.rt_session;
    config.dynamic_config = &current->load_config;
    config.external_allocator = current->input.external_allocator;
    current->Trace("dynamic_prepare_load");
    return current->load_status;
  }
  static Status PrepareRun(gert::Om2DynamicApi *, void *context, void *allocator, GertModelRunConfig &config) {
    EXPECT_EQ(context, current);
    ++current->run_count;
    config.external_allocator = allocator;
    return SUCCESS;
  }
  static void Destroy(gert::Om2DynamicApi *, void *context) {
    EXPECT_EQ(context, current);
    ++current->destroy_count;
    current->Trace("dynamic_destroy");
  }

  DynamicApiMock() {
    current = this;
    MOCKER_CPP(&gert::Om2DynamicApi::Create).stubs().will(invoke(Create));
    MOCKER_CPP(&gert::Om2DynamicApi::PrepareConstants).stubs().will(invoke(PrepareConstants));
    MOCKER_CPP(&gert::Om2DynamicApi::PrepareLoad).stubs().will(invoke(PrepareLoad));
    MOCKER_CPP(&gert::Om2DynamicApi::PrepareRun).stubs().will(invoke(PrepareRun));
    MOCKER_CPP(&gert::Om2DynamicApi::Destroy).stubs().will(invoke(Destroy));
  }
  ~DynamicApiMock() {
    GlobalMockObject::verify();
    GlobalMockObject::reset();
    current = nullptr;
  }
};
DynamicApiMock *DynamicApiMock::current = nullptr;

std::string GetParentDir(const std::string &path) {
  const auto pos = path.find_last_of('/');
  if (pos == std::string::npos) {
    return {};
  }
  return path.substr(0, pos);
}

void WriteTextFile(const std::string &file_path, const std::string &content) {
  const auto parent_dir = GetParentDir(file_path);
  ASSERT_FALSE(parent_dir.empty());
  ASSERT_EQ(CreateDir(parent_dir), 0);
  std::ofstream ofs(file_path, std::ios::binary | std::ios::trunc);
  ASSERT_TRUE(ofs.is_open());
  ofs << content;
  ASSERT_TRUE(ofs.good());
}

void WriteBinaryFile(const std::string &file_path, const std::vector<uint8_t> &content) {
  const auto parent_dir = GetParentDir(file_path);
  ASSERT_FALSE(parent_dir.empty());
  ASSERT_EQ(CreateDir(parent_dir), 0);
  std::ofstream ofs(file_path, std::ios::binary | std::ios::trunc);
  ASSERT_TRUE(ofs.is_open());
  ofs.write(reinterpret_cast<const char *>(content.data()), static_cast<std::streamsize>(content.size()));
  ASSERT_TRUE(ofs.good());
}

static std::vector<uint8_t> ReadFileToVector(const std::string &path) {
  std::ifstream ifs(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(ifs), std::istreambuf_iterator<char>()};
}

static bool WriteFileToZip(gert::ZipArchiveWriter &writer, const std::string &entry, const std::string &path,
                           bool compress = true) {
  auto data = ReadFileToVector(path);
  return writer.WriteBytes(entry, data.data(), data.size(), compress);
}

void RunCommandOrAssert(const std::string &command) {
  const std::string wrapped_command =
      "env ASAN_OPTIONS=detect_leaks=0:halt_on_error=0 LSAN_OPTIONS=exitcode=0 " + command;
  ASSERT_EQ(system(wrapped_command.c_str()), 0) << wrapped_command;
}

std::string MakeManifestJson() {
  return R"({
    "atc_command": "",
    "model_num": 1,
    "compatibility": {
      "compiler_version": "1.0",
      "required_executor_version": "",
      "used_features": {}
    }
})";
}

std::string MakeModelMetaJsonWithDynamicBatch() {
  return R"({
    "dynamic_dims": {
      "dynamic_type": 1,
      "user_designate_shape_order": ["data"],
      "gears": [
        {"inputs": [1], "outputs": [[1, 1000]]},
        {"inputs": [2], "outputs": [[2, 1000]]},
        {"inputs": [4], "outputs": [[4, 1000]]},
        {"inputs": [8], "outputs": [[8, 1000]]}
      ]
    },
    "inputs": [
        {
            "data_type": 0,
            "format": 0,
            "index": 0,
            "name": "data",
            "shape": [-1, 3, 224, 224],
            "max_gear_shape": [8, 3, 224, 224],
            "shape_range": [],
            "size": 0
        }
    ],
    "name": "g1",
    "outputs": [
        {
            "data_type": 0,
            "format": 2,
            "index": 0,
            "name": "output",
            "shape": [-1, 1000],
            "shape_range": [],
            "size": 0
        }
    ],
    "work_size": 2048,
    "zero_copy_size": 0
})";
}

std::string MakeModelMetaJsonWithDynamicHW() {
  return R"({
    "dynamic_dims": {
      "dynamic_type": 2,
      "user_designate_shape_order": ["data"],
      "gears": [
        {"inputs": [224, 224], "outputs": [[1, 1000]]},
        {"inputs": [448, 448], "outputs": [[1, 1000]]}
      ]
    },
    "inputs": [
        {
            "data_type": 0,
            "format": 0,
            "index": 0,
            "name": "data",
            "shape": [1, 3, -1, -1],
            "max_gear_shape": [1, 3, 448, 448],
            "shape_range": [],
            "size": 0
        }
    ],
    "name": "g1",
    "outputs": [
        {
            "data_type": 0,
            "format": 2,
            "index": 0,
            "name": "output",
            "shape": [1, 1000],
            "shape_range": [],
            "size": 0
        }
    ],
    "work_size": 2048,
    "zero_copy_size": 0
})";
}

std::string MakeModelMetaJsonWithDynamicDims() {
  return R"({
    "dynamic_dims": {
      "dynamic_type": 3,
      "user_designate_shape_order": ["data"],
      "gears": [
        {"inputs": [1, 128], "outputs": [[1, 128]]},
        {"inputs": [1, 256], "outputs": [[1, 256]]},
        {"inputs": [1, 512], "outputs": [[1, 512]]}
      ]
    },
    "inputs": [
        {
            "data_type": 0,
            "format": 2,
            "index": 0,
            "name": "data",
            "shape": [-1, -1],
            "max_gear_shape": [1, 512],
            "shape_range": [],
            "size": 0
        }
    ],
    "name": "g1",
    "outputs": [
        {
            "data_type": 0,
            "format": 2,
            "index": 0,
            "name": "output",
            "shape": [-1, -1],
            "shape_range": [],
            "size": 0
        }
    ],
    "work_size": 2048,
    "zero_copy_size": 0
})";
}

std::string MakeModelMetaJson() {
  return R"({
    "inputs": [
        {
            "data_type": 0,
            "format": 2,
            "index": 0,
            "name": "data1",
            "shape": [1, 2, 3, 4],
            "shape_range": [],
            "size": 0
        },
        {
            "data_type": 0,
            "format": 0,
            "index": 1,
            "name": "data2",
            "shape": [1, 1, 224, 224],
            "shape_range": [],
            "size": 0
        }
    ],
    "name": "g1",
    "outputs": [
        {
            "data_type": 0,
            "format": 2,
            "index": 0,
            "name": "output_0_reshape1_0",
            "shape": [],
            "shape_range": [],
            "size": 4
        }
    ],
    "work_size": 2048,
    "zero_copy_size": 0
})";
}

std::string MakeModelMetaJsonWithZeroCopySize() {
  return R"({
    "inputs": [
        {
            "data_type": 0,
            "format": 2,
            "index": 0,
            "name": "data1",
            "shape": [1, -1, 3, 4],
            "max_gear_shape": [1, 2, 3, 4],
            "shape_aclmdlGetInputDimsV2": [1, 8, 3, 4],
            "shape_range": [],
            "size": 0
        },
        {
            "data_type": 0,
            "format": 0,
            "index": 1,
            "name": "data2",
            "shape": [1, 1, -1, 224],
            "max_gear_shape": [1, 1, 224, 224],
            "shape_aclmdlGetInputDimsV2": [1, 1, 448, 224],
            "shape_range": [],
            "size": 0
        }
    ],
    "name": "g1",
    "outputs": [
        {
            "data_type": 0,
            "format": 2,
            "index": 0,
            "name": "output_0_reshape1_0",
            "shape": [],
            "shape_range": [],
            "size": 4
        }
    ],
    "work_size": 2048,
    "zero_copy_size": 1024
})";
}

std::string MakeModelMetaJsonWithEmptyInputShape() {
  return R"({
    "inputs": [
        {
            "data_type": 0,
            "format": 2,
            "index": 0,
            "name": "data1",
            "shape": [],
            "shape_range": [],
            "size": 0
        }
    ],
    "name": "g1",
    "outputs": [],
    "work_size": 2048,
    "zero_copy_size": 0,
    "user_designate_shape_order": []
})";
}

// 归档不承载变量元数据（已固化进模型 SO），只在 model_meta.json 里保留 global_shared_var_size
// 与变量初始数据块的基名。两个字段都在取默认值时省略，以覆盖读取侧"字段缺失按 0/空处理"的
// 兼容分支（生产侧序列化恒写 global_shared_var_size，此处省略只为检验读取容错）。
std::string MakeModelMetaJsonWithVarWeight(const std::string &var_weight_file_name,
                                           const uint64_t global_shared_var_size = 0U) {
  if (var_weight_file_name.empty() && (global_shared_var_size == 0U)) {
    return MakeModelMetaJson();
  }
  std::string model_meta = MakeModelMetaJson();
  const std::string old_field = R"("zero_copy_size": 0)";
  std::string new_field = "\"zero_copy_size\": 0";
  if (global_shared_var_size > 0U) {
    new_field += ",\n    \"global_shared_var_size\": " + std::to_string(global_shared_var_size);
  }
  if (!var_weight_file_name.empty()) {
    new_field += ",\n    \"var_weight_file_name\": \"" + var_weight_file_name + "\"";
  }
  const auto pos = model_meta.find(old_field);
  EXPECT_NE(pos, std::string::npos);
  if (pos != std::string::npos) {
    model_meta.replace(pos, old_field.size(), new_field);
  }
  return model_meta;
}

std::string MakeModelMetaJsonWithZeroCopySize(const size_t zero_copy_size) {
  std::string model_meta = MakeModelMetaJson();
  const std::string old_field = R"("zero_copy_size": 0)";
  const std::string new_field = "\"zero_copy_size\": " + std::to_string(zero_copy_size);
  const auto pos = model_meta.find(old_field);
  EXPECT_NE(pos, std::string::npos);
  if (pos != std::string::npos) {
    model_meta.replace(pos, old_field.size(), new_field);
  }
  return model_meta;
}

std::string MakeModelMetaJsonWithoutZeroCopySize() {
  std::string model_meta = MakeModelMetaJson();
  const std::string work_size_field = R"(    "work_size": 2048,
)";
  const std::string work_size_field_without_comma = R"(    "work_size": 2048
)";
  const auto work_size_pos = model_meta.find(work_size_field);
  EXPECT_NE(work_size_pos, std::string::npos);
  if (work_size_pos != std::string::npos) {
    model_meta.replace(work_size_pos, work_size_field.size(), work_size_field_without_comma);
  }
  const std::string field = R"(    "zero_copy_size": 0
)";
  const auto pos = model_meta.find(field);
  EXPECT_NE(pos, std::string::npos);
  if (pos != std::string::npos) {
    model_meta.erase(pos, field.size());
  }
  return model_meta;
}

// 假接口头（interface_header_src）镜像了下列 ABI 类型。真实定义尺寸变动时这里会失败，
// 提示同步镜像，避免假 SO 按过期布局解读执行器传来的结构体。
static_assert(sizeof(::GertVarDesc) == 80U, "mirror of GertVarDesc in interface_header_src drifted");
static_assert(sizeof(::GertVarCommit) == 48U, "mirror of GertVarCommit in interface_header_src drifted");
static_assert(sizeof(::GertModelVarContext) == 56U, "mirror of GertModelVarContext in interface_header_src drifted");

static std::string interface_header_src = R"(#pragma once

#include <cstddef>
#include <cstdint>

typedef void* aclmdlRI;
typedef void* aclrtStream;
typedef void* aclrtEvent;
typedef void* aclrtLabel;
typedef void* aclrtNotify;

namespace gert {
  class Tensor;
}

namespace om2 {
struct FakeModel {
  uint64_t session_id;
};
}
// 以下 4 个类型镜像 om2_model_api.h 的真实定义。假 SO 不能直接 include 真实头：本文件已自行
// 定义 GertModelLoadConfig 等，会重定义冲突。真实定义的布局由 compatibility/om2 的
// struct_layout_check.cpp 冻结；改动真实头时必须同步这里，本文件外的 static_assert 会先报错。
enum GertVarAddrMode : uint32_t {
  GERT_VAR_ADDR_RESOLVE = 0,
  GERT_VAR_ADDR_QUERY_ONLY = 1,
};

struct GertVarDesc {
  uint64_t struct_size = sizeof(GertVarDesc);
  const char *var_key = nullptr;
  uint64_t size = 0;
  uint64_t memory_type = 0;
  uint64_t logic_addr = 0;
  const void *host_data = nullptr;
  uint64_t host_data_size = 0;
  uint32_t device_id = 0;
  uint32_t mode = GERT_VAR_ADDR_RESOLVE;
  void *dev_addr = nullptr;
  uint32_t is_loaded = 0;
  uint32_t abi_pad_0 = 0;
};

struct GertVarCommit {
  uint64_t struct_size = sizeof(GertVarCommit);
  const char *var_key = nullptr;
  const void *host_data = nullptr;
  uint64_t host_data_size = 0;
  uint32_t device_id = 0;
  uint32_t is_loaded = 0;
  void *dev_addr = nullptr;
};

using GetVarAddrFunc = int32_t (*)(void *var_manager_handle, struct GertVarDesc *desc);
using CommitVarDataFunc = int32_t (*)(void *var_manager_handle, struct GertVarCommit *commit);

struct GertModelVarContext {
  uint64_t struct_size = sizeof(GertModelVarContext);
  void *var_manager_handle = nullptr;
  uint32_t device_id = 0;
  uint8_t abi_pad_0[4] = {0};
  const void *var_weight_data = nullptr;
  uint64_t var_weight_data_size = 0;
  GetVarAddrFunc get_var_addr = nullptr;
  CommitVarDataFunc commit_var_data = nullptr;
};

struct GertModelLoadOptions {
  uint64_t struct_size = sizeof(GertModelLoadOptions);
  uint64_t input_fusion_size = 0;
};

struct GertModelLoadConfig {
  uint64_t struct_size = sizeof(GertModelLoadConfig);
  const char **bin_files = nullptr;
  const void **bin_data = nullptr;
  uint64_t *bin_size = nullptr;
  uint64_t bin_num = 0;
  void **constants = nullptr;
  void *var_context = nullptr;  // 实际指向 ::GertModelVarContext
  void *work_ptr = nullptr;
  uint64_t *session_id = nullptr;
  uint64_t model_id = 0; // used for logging
  void *instance_handle = nullptr;
  const struct GertModelLoadCallbacks *callbacks = nullptr;
  int64_t priority = 0;
  uint64_t reuse_zero_copy = 0;
  void *external_rt_model = nullptr;  // 与真实 GertModelLoadConfig 前缀布局对齐：executor 注入的外部 RI
  void **external_streams = nullptr;
  uint64_t external_stream_num = 0;
  void **external_events = nullptr;
  uint64_t external_event_num = 0;
  void **external_labels = nullptr;
  uint64_t external_label_num = 0;
  void **external_notifies = nullptr;
  uint64_t external_notify_num = 0;
  void *external_allocator = nullptr;
  void *dynamic_config = nullptr;
  const struct GertModelLoadOptions *options = nullptr;
};

struct GertModelRunConfig {
  uint64_t struct_size = sizeof(GertModelRunConfig);
  uint64_t input_count = 0;
  gert::Tensor **input_data = nullptr;
  uint64_t output_count = 0;
  gert::Tensor **output_data = nullptr;
  uint64_t stream_sync_timeout_ms = 0;
  const struct GertModelRunCallbacks *run_callbacks = nullptr;
  void *external_allocator = nullptr;
};

struct GertModelUnloadConfig {
  uint64_t struct_size = sizeof(GertModelUnloadConfig);
};

struct GertModelLoadOutput {
  uint64_t struct_size = sizeof(GertModelLoadOutput);
};

struct GertModelRunOutput {
  uint64_t struct_size = sizeof(GertModelRunOutput);
};

struct GertModelUnloadOutput {
  uint64_t struct_size = sizeof(GertModelUnloadOutput);
};

extern "C" {
typedef void *GertModelHandle;

int GertModelLoad(const struct GertModelLoadConfig *config, GertModelHandle *model_handle, struct GertModelLoadOutput *output);

int GertModelRunAsync(GertModelHandle model_handle, void *stream, const struct GertModelRunConfig *config, struct GertModelRunOutput *output);

int GertModelRun(GertModelHandle model_handle, const struct GertModelRunConfig *config, struct GertModelRunOutput *output);

int GertModelUnload(GertModelHandle model_handle, const struct GertModelUnloadConfig *config, struct GertModelUnloadOutput *output);
}
)";

std::string MakeInterfaceHeader() {
  return interface_header_src;
}

std::string MakeLoadAndRunCpp() {
  return R"(#include "g1_interface.h"

#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <new>
#include <string>

namespace {
constexpr uintptr_t kFakeRtModelHandleValue = 0x12345678U;

bool CheckWorkPtr(void *work_ptr) {
  const char *mode = std::getenv("OM2_EXPECT_WORK_PTR_MODE");
  if ((mode == nullptr) || (mode[0] == '\0')) {
    return true;
  }
  const std::string mode_str(mode);
  if (mode_str == "NON_NULL") {
    return work_ptr != nullptr;
  }
  if (mode_str == "NULL") {
    return work_ptr == nullptr;
  }
  if (mode_str == "EQUAL") {
    const char *value = std::getenv("OM2_EXPECT_WORK_PTR_VALUE");
    if (value == nullptr) {
      return false;
    }
    const auto expect_ptr = reinterpret_cast<void *>(std::stoull(value, nullptr, 16));
    return work_ptr == expect_ptr;
  }
  return false;
}

bool CheckConst0(void **constants) {
  const char *mode = std::getenv("OM2_EXPECT_CONST0_MODE");
  if ((mode == nullptr) || (mode[0] == '\0')) {
    return true;
  }
  if ((constants == nullptr) || (constants[0] == nullptr)) {
    return false;
  }
  const char *value = std::getenv("OM2_EXPECT_CONST0_FIRST_BYTE");
  if (value == nullptr) {
    return false;
  }
  const auto expect = static_cast<unsigned char>(std::stoul(value, nullptr, 10));
  return *(static_cast<unsigned char *>(constants[0])) == expect;
}

bool CheckConst0Ptr(void **constants) {
  const char *mode = std::getenv("OM2_EXPECT_CONST0_PTR_MODE");
  if ((mode == nullptr) || (mode[0] == '\0')) {
    return true;
  }
  if ((constants == nullptr) || (constants[0] == nullptr)) {
    return false;
  }
  const std::string mode_str(mode);
  if (mode_str == "EQUAL") {
    const char *value = std::getenv("OM2_EXPECT_CONST0_PTR_VALUE");
    if (value == nullptr) {
      return false;
    }
    const auto expect_ptr = reinterpret_cast<void *>(std::stoull(value, nullptr, 16));
    return constants[0] == expect_ptr;
  }
  return false;
}

bool CheckConstByIndex(void **constants, size_t index, const char *mode_env, const char *value_env) {
  const char *mode = std::getenv(mode_env);
  if ((mode == nullptr) || (mode[0] == '\0')) {
    return true;
  }
  if ((constants == nullptr) || (constants[index] == nullptr)) {
    return false;
  }
  const char *value = std::getenv(value_env);
  if (value == nullptr) {
    return false;
  }
  const auto expect = static_cast<unsigned char>(std::stoul(value, nullptr, 10));
  return *(static_cast<unsigned char *>(constants[index])) == expect;
}

bool CheckConstPtrEqual(void **constants) {
  const char *value = std::getenv("OM2_EXPECT_CONST1_CONST2_PTR_EQUAL");
  if ((value == nullptr) || (value[0] == '\0')) {
    return true;
  }
  if ((constants == nullptr) || (constants[1] == nullptr) || (constants[2] == nullptr)) {
    return false;
  }
  return constants[1] == constants[2];
}

// C5 后执行器不再传地址数组，改传变量上下文；地址解析与初始数据 H2D 移入模型 SO。
// 故此处校验执行器组装的 GertModelVarContext 是否完备。
bool CheckVarContext(void *var_context) {
  const char *mode = std::getenv("OM2_EXPECT_VAR0_MODE");
  if ((mode == nullptr) || (mode[0] == '\0')) {
    return true;
  }
  if ((std::string(mode) != "NON_NULL") || (var_context == nullptr)) {
    return std::string(mode) != "NON_NULL";
  }
  const auto *ctx = static_cast<const GertModelVarContext *>(var_context);
  return (ctx->var_manager_handle != nullptr) && (ctx->get_var_addr != nullptr) &&
         (ctx->commit_var_data != nullptr);
}

uint64_t GetEnvU64(const std::string &name) {
  const char *value = std::getenv(name.c_str());
  if ((value == nullptr) || (value[0] == '\0')) {
    return 0U;
  }
  return static_cast<uint64_t>(std::atoll(value));
}

// 扮演模型 SO 的角色：按环境变量描述的变量回放 get_var_addr，使容器完成地址解析与
// 初始数据 H2D。假 SO 是独立编译单元，与 UT 不共享全局量，故参数只能经环境变量传递。
int32_t ReplayVarPrepare(const void *var_context) {
  if (var_context == nullptr) {
    return 0;
  }
  const auto *ctx = static_cast<const GertModelVarContext *>(var_context);
  if ((ctx->var_manager_handle == nullptr) || (ctx->get_var_addr == nullptr)) {
    return -1;
  }
  const auto num = static_cast<int>(GetEnvU64("OM2_FAKE_VAR_NUM"));
  for (int i = 0; i < num; ++i) {
    const std::string prefix = std::string("OM2_FAKE_VAR") + std::to_string(i) + "_";
    const char *key = std::getenv((prefix + "KEY").c_str());
    if (key == nullptr) {
      return -1;
    }
    GertVarDesc desc{};
    desc.var_key = key;
    desc.size = GetEnvU64(prefix + "SIZE");
    desc.memory_type = 2U;  // RT_MEMORY_HBM
    desc.logic_addr = GetEnvU64(prefix + "LOGIC_ADDR");
    desc.device_id = ctx->device_id;
    desc.mode = GERT_VAR_ADDR_RESOLVE;
    desc.host_data_size = GetEnvU64(prefix + "INIT_SIZE");
    if (desc.host_data_size > 0U) {
      if (ctx->var_weight_data == nullptr) {
        return -1;
      }
      desc.host_data = static_cast<const uint8_t *>(ctx->var_weight_data) + GetEnvU64(prefix + "INIT_OFFSET");
    }
    if (ctx->get_var_addr(ctx->var_manager_handle, &desc) != 0) {
      return -1;
    }
  }
  return 0;
}

bool CheckSessionId(uint64_t *session_id) {
  const char *value = std::getenv("OM2_EXPECT_SESSION_ID");
  if ((value == nullptr) || (value[0] == '\0')) {
    return true;
  }
  if (session_id == nullptr) {
    return false;
  }
  if (std::string(value) == "ANY") {
    return true;
  }
  const auto expect = static_cast<uint64_t>(std::stoull(value, nullptr, 10));
  return *session_id == expect;
}

bool CheckModelId(uint32_t model_id) {
  const char *value = std::getenv("OM2_EXPECT_MODEL_ID");
  if ((value == nullptr) || (value[0] == '\0')) {
    return true;
  }
  const auto expect = static_cast<uint32_t>(std::stoul(value, nullptr, 10));
  return model_id == expect;
}

bool CheckInstanceHandle(void *instance_handle) {
  const char *mode = std::getenv("OM2_EXPECT_INSTANCE_HANDLE_MODE");
  if ((mode == nullptr) || (mode[0] == '\0')) {
    return true;
  }
  return std::string(mode) == "NON_NULL" && instance_handle != nullptr;
}

bool CheckExternalRtModel(void *external_rt_model) {
  const char *mode = std::getenv("OM2_EXPECT_EXTERNAL_RT_MODEL_MODE");
  if ((mode == nullptr) || (mode[0] == '\0')) {
    return true;
  }
  const std::string mode_str(mode);
  if (mode_str == "NON_NULL") {
    return external_rt_model != nullptr;
  }
  if (mode_str == "NULL") {
    return external_rt_model == nullptr;
  }
  return false;
}
}  // namespace

extern "C" int GertModelLoad(const struct GertModelLoadConfig *config, GertModelHandle *model_handle, struct GertModelLoadOutput *output) {
  if ((model_handle == nullptr) || (config == nullptr)) {
    return 1;
  }
  if (!CheckWorkPtr(config->work_ptr) || !CheckConst0(config->constants) || !CheckConst0Ptr(config->constants) ||
      !CheckConstByIndex(config->constants, 1U, "OM2_EXPECT_CONST1_MODE", "OM2_EXPECT_CONST1_FIRST_BYTE") ||
      !CheckConstByIndex(config->constants, 2U, "OM2_EXPECT_CONST2_MODE", "OM2_EXPECT_CONST2_FIRST_BYTE") ||
      !CheckConstPtrEqual(config->constants) || !CheckVarContext(config->var_context) ||
      !CheckSessionId(config->session_id) || !CheckModelId(config->model_id) || !CheckInstanceHandle(config->instance_handle) ||
      !CheckExternalRtModel(config->external_rt_model)) {
    return 1;
  }
  if (ReplayVarPrepare(config->var_context) != 0) {
    return 1;
  }
  const char *source_allocator = std::getenv("OM2_EXPECT_LOAD_ALLOCATOR_COPY");
  if ((source_allocator != nullptr) &&
      ((config->external_allocator == nullptr) ||
       (reinterpret_cast<uintptr_t>(config->external_allocator) == std::stoull(source_allocator, nullptr, 16)))) {
    return 1;
  }
  const char *fusion_size = std::getenv("OM2_EXPECT_INPUT_FUSION_SIZE");
  if ((fusion_size != nullptr) &&
      ((config->struct_size < offsetof(GertModelLoadConfig, options) + sizeof(config->options)) ||
       (config->options == nullptr) ||
       (config->options->input_fusion_size != std::stoull(fusion_size, nullptr, 10)))) {
    return 1;
  }
  const char *reuse_zero_copy = std::getenv("OM2_EXPECT_REUSE_ZERO_COPY");
  if ((reuse_zero_copy != nullptr) &&
      (config->reuse_zero_copy != std::stoul(reuse_zero_copy, nullptr, 10))) {
    return 1;
  }
  auto *model = new (std::nothrow) om2::FakeModel();
  if (model == nullptr) {
    return 1;
  }
  model->session_id = (config->session_id == nullptr) ? 0UL : *config->session_id;
  *model_handle = model;
  const char *trace = std::getenv("OM2_CALL_TRACE");
  if (trace != nullptr) {
    std::ofstream ofs(trace, std::ios::app);
    ofs << "create\n";
    if (std::getenv("OM2_EXPECT_EXTERNAL_RT_MODEL_MODE") != nullptr) {
      ofs << "external_rt_model=0x" << std::hex << reinterpret_cast<uintptr_t>(config->external_rt_model) << "\n";
    }
  }
  return 0;
}

extern "C" int GertModelRunAsync(GertModelHandle model_handle, void *stream, const struct GertModelRunConfig *config, struct GertModelRunOutput *output) {
  if ((model_handle == nullptr) || (config == nullptr) || (config->input_data == nullptr) || (config->output_data == nullptr)) {
    return 1;
  }
  const char *forced_ret = std::getenv("OM2_FAKE_RUN_RET");
  if (forced_ret != nullptr) {
    return std::stoi(forced_ret);
  }
  const char *expected_allocator = std::getenv("OM2_EXPECT_RUN_ALLOCATOR");
  if ((expected_allocator != nullptr) &&
      (reinterpret_cast<uintptr_t>(config->external_allocator) != std::stoull(expected_allocator, nullptr, 16))) {
    return 1;
  }
  return (config->input_count == 2 && config->output_count == 1) ? 0 : 1;
}

extern "C" int GertModelRun(GertModelHandle model_handle, const struct GertModelRunConfig *config, struct GertModelRunOutput *output) {
  if ((model_handle == nullptr) || (config == nullptr) || (config->input_data == nullptr) || (config->output_data == nullptr)) {
    return 1;
  }
  const char *forced_ret = std::getenv("OM2_FAKE_RUN_RET");
  if (forced_ret != nullptr) {
    return std::stoi(forced_ret);
  }
  const char *expected_allocator = std::getenv("OM2_EXPECT_RUN_ALLOCATOR");
  if ((expected_allocator != nullptr) &&
      (reinterpret_cast<uintptr_t>(config->external_allocator) != std::stoull(expected_allocator, nullptr, 16))) {
    return 1;
  }
  return (config->input_count == 2 && config->output_count == 1) ? 0 : 1;
}

extern "C" int GertModelUnload(GertModelHandle model_handle, const struct GertModelUnloadConfig *config, struct GertModelUnloadOutput *output) {
  if (model_handle == nullptr) {
    return 0;
  }
  const char *trace = std::getenv("OM2_CALL_TRACE");
  if (trace != nullptr) {
    std::ofstream ofs(trace, std::ios::app);
    ofs << "unload\n";
  }
  delete static_cast<om2::FakeModel *>(model_handle);
  return 0;
}

extern "C" int32_t GertModelRefreshFeatureMap(GertModelHandle model_handle, uintptr_t base_addr) {
  if ((model_handle == nullptr) || (base_addr == 0U)) {
    return 1;
  }
  return 0;
}
)";
}

std::string MakeEmptyCpp(const std::string &header_name) {
  return "#include \"" + header_name + "\"\n";
}

// fake SO 变体：额外导出 GertModelGetStreamNum/GertModelGetStreamDesc。
// 默认不回填 desc（模拟旧版 SO）；设置环境变量 OM2_FAKE_STREAM_DESC_MODE=FILL 时回填（模拟新版 SO）。
std::string MakeLoadAndRunCppWithStreamDesc() {
  return MakeLoadAndRunCpp() + R"(

namespace {
// 与 executor 侧 GertModelStreamDesc 布局一致（成员偏移 0/8/16/24）
struct FakeStreamDesc {
  uint64_t struct_size;
  void *model_handle;
  void **streams;
  uint64_t stream_num;
};

void *g_fake_streams[2] = {reinterpret_cast<void *>(0x11), reinterpret_cast<void *>(0x22)};
}  // namespace

extern "C" uint64_t GertModelGetStreamNum() {
  return 2U;
}

extern "C" int32_t GertModelGetStreamDesc(uint32_t *stream_flags, uint64_t stream_num, void *extended_attrs) {
  if ((stream_flags == nullptr) || (stream_num != 2U)) {
    return 1;
  }
  stream_flags[0U] = 0U;
  stream_flags[1U] = 0U;
  const char *mode = std::getenv("OM2_FAKE_STREAM_DESC_MODE");
  if ((mode == nullptr) || (std::string(mode) != "FILL") || (extended_attrs == nullptr)) {
    return 0;  // 模拟旧版 SO：忽略 extended_attrs，不回填 desc
  }
  auto *desc = static_cast<FakeStreamDesc *>(extended_attrs);
  if ((desc->struct_size < sizeof(FakeStreamDesc)) || (desc->model_handle == nullptr)) {
    return 1;
  }
  desc->streams = g_fake_streams;
  desc->stream_num = 2U;
  return 0;
}
)";
}

std::string MakeCMakeLists() {
  return R"(cmake_minimum_required(VERSION 3.10)
project(g1_om2 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

include_directories($ENV{ASCEND_HOME_PATH}/include)

add_library(g1_om2 SHARED
  g1_resources.cpp
  g1_kernel_reg.cpp
  g1_load_and_run.cpp
  g1_args_manager.cpp
)

set_target_properties(g1_om2 PROPERTIES
  LIBRARY_OUTPUT_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
)
)";
}

// 统计当前进程中指向 memfd 且名称含 name 的 fd 数量（memfd 的链接目标形如 "/memfd:xxx.so (deleted)"）。
// 只统计 memfd，不受日志文件等其它 fd 活动影响，用于精确断言 SO memfd 是否被释放。
size_t CountMemFds(const std::string &name) {
  size_t count = 0U;
  DIR *dir = opendir("/proc/self/fd");
  if (dir == nullptr) {
    return 0U;
  }
  while (const dirent *entry = readdir(dir)) {
    const std::string name_str(entry->d_name);
    if ((name_str == ".") || (name_str == "..")) {
      continue;
    }
    std::vector<char> target(1024U, '\0');
    const ssize_t len = readlink((std::string("/proc/self/fd/") + name_str).c_str(), target.data(), target.size() - 1U);
    if ((len > 0) && (std::strstr(target.data(), "/memfd:") != nullptr) &&
        (std::strstr(target.data(), name.c_str()) != nullptr)) {
      ++count;
    }
  }
  (void)closedir(dir);
  return count;
}

std::string MakeConstantsConfigJson() {
  return R"({
    "internal_weight_size": 16,
    "consts": {
      "fc1_weight": {
        "file_name": "constant_0",
        "index": 0,
        "type": "INTERNAL",
        "offset": 0,
        "size": 16
      }
    }
  })";
}

std::string MakeIndividualConstantsConfigJson() {
  return R"({
    "internal_weight_size": 0,
    "consts": {
      "fc1_weight": {
        "file_name": "fc.bin",
        "index": 0,
        "type": "INDIVIDUAL",
        "offset": 1,
        "size": 2
      }
    }
  })";
}

std::string MakeIndividualConstantsConfigJsonWithZeroInternalWeightSize() {
  return R"({
    "internal_weight_size": 0,
    "consts": {
      "fc1_weight": {
        "file_name": "fc.bin",
        "index": 0,
        "type": "INDIVIDUAL",
        "offset": 1,
        "size": 2
      }
    }
  })";
}

std::string MakeCombinedConstantsConfigJson() {
  return R"({
    "internal_weight_size": 0,
    "consts": {
      "fc1_weight": {
        "file_name": "combined.bin",
        "index": 0,
        "type": "COMBINED",
        "offset": 1,
        "size": 2
      }
    }
  })";
}

std::string MakeMixedConstantsConfigJson() {
  return R"({
    "internal_weight_size": 16,
    "consts": {
      "fc0_weight": {
        "file_name": "constant_0",
        "index": 0,
        "type": "INTERNAL",
        "offset": 0,
        "size": 16
      },
      "fc1_weight": {
        "file_name": "mixed_fc.bin",
        "index": 1,
        "type": "INDIVIDUAL",
        "offset": 1,
        "size": 2
      },
      "fc2_weight": {
        "file_name": "mixed_combined.bin",
        "index": 2,
        "type": "COMBINED",
        "offset": 1,
        "size": 2
      }
    }
  })";
}

std::string MakeDuplicateIndividualConstantsConfigJson() {
  return R"({
    "internal_weight_size": 0,
    "consts": {
      "fc0_weight": {
        "file_name": "duplicate_fc.bin",
        "index": 0,
        "type": "INDIVIDUAL",
        "offset": 1,
        "size": 2
      },
      "fc1_weight": {
        "file_name": "duplicate_fc.bin",
        "index": 1,
        "type": "INDIVIDUAL",
        "offset": 1,
        "size": 2
      },
      "fc2_weight": {
        "file_name": "duplicate_fc.bin",
        "index": 2,
        "type": "INDIVIDUAL",
        "offset": 1,
        "size": 2
      }
    }
  })";
}

std::string MakeConstIndexOverflowConfigJson() {
  return R"({
    "internal_weight_size": 16,
    "consts": {
      "fc0_weight": {
        "file_name": "constant_0",
        "index": 18446744073709551615,
        "type": "INTERNAL",
        "offset": 0,
        "size": 16
      }
    }
  })";
}

std::string MakeConstIndexOutOfRangeConfigJson() {
  return R"({
    "internal_weight_size": 16,
    "consts": {
      "fc0_weight": {
        "file_name": "constant_0",
        "index": 1,
        "type": "INTERNAL",
        "offset": 0,
        "size": 16
      }
    }
  })";
}

std::string MakeDuplicateConstIndexConfigJson() {
  return R"({
    "internal_weight_size": 16,
    "consts": {
      "fc0_weight": {
        "file_name": "constant_0",
        "index": 0,
        "type": "INTERNAL",
        "offset": 0,
        "size": 8
      },
      "fc1_weight": {
        "file_name": "constant_0",
        "index": 0,
        "type": "INTERNAL",
        "offset": 8,
        "size": 8
      }
    }
  })";
}

std::string MakeDenseConstIndexConfigJson() {
  return R"({
    "internal_weight_size": 16,
    "consts": {
      "fc0_weight": {
        "file_name": "constant_0",
        "index": 0,
        "type": "INTERNAL",
        "offset": 0,
        "size": 8
      },
      "fc1_weight": {
        "file_name": "constant_0",
        "index": 1,
        "type": "INTERNAL",
        "offset": 8,
        "size": 8
      }
    }
  })";
}

std::string MakeConstBoundaryOffsetSizeConfigJson() {
  return R"({
    "internal_weight_size": 16,
    "consts": {
      "fc0_weight": {
        "file_name": "constant_0",
        "index": 0,
        "type": "INTERNAL",
        "offset": 8,
        "size": 8
      }
    }
  })";
}

std::string MakeNegativeConstOffsetConfigJson() {
  return R"({
    "internal_weight_size": 16,
    "consts": {
      "fc0_weight": {
        "file_name": "constant_0",
        "index": 0,
        "type": "INTERNAL",
        "offset": -8,
        "size": 9
      }
    }
  })";
}

std::string MakeNegativeConstSizeConfigJson() {
  return R"({
    "internal_weight_size": 16,
    "consts": {
      "fc0_weight": {
        "file_name": "constant_0",
        "index": 0,
        "type": "INTERNAL",
        "offset": 0,
        "size": -1
      }
    }
  })";
}

static std::string MakeEmptyOpAttrJson() {
  return "{}";
}

std::string PtrToHexString(const void *ptr) {
  std::ostringstream oss;
  oss << std::hex << reinterpret_cast<uintptr_t>(ptr);
  return oss.str();
}

class EnvValueGuard {
 public:
  explicit EnvValueGuard(const char *name) : name_(name) {
    const char *value = std::getenv(name_.c_str());
    if (value != nullptr) {
      old_value_ = value;
      had_value_ = true;
    }
  }

  ~EnvValueGuard() {
    if (had_value_) {
      (void)setenv(name_.c_str(), old_value_.c_str(), 1);
    } else {
      (void)unsetenv(name_.c_str());
    }
  }

 private:
  std::string name_;
  std::string old_value_;
  bool had_value_ = false;
};

class AclRuntimeStubGuard {
 public:
  explicit AclRuntimeStubGuard(AclRuntimeStub *stub) : stub_(stub) {
    AclRuntimeStub::Install(stub_);
  }

  ~AclRuntimeStubGuard() {
    AclRuntimeStub::UnInstall(stub_);
  }

 private:
  AclRuntimeStub *stub_;
};

class VarInitDataRecordingAclRuntimeStub : public AclRuntimeStub {
 public:
  struct MemcpyRecord {
    void *dst = nullptr;
    size_t dest_max = 0U;
    std::vector<uint8_t> data;
    aclrtMemcpyKind kind = ACL_MEMCPY_HOST_TO_DEVICE;
  };

  aclError aclrtMemcpy(void *dst, size_t dest_max, const void *src, size_t count, aclrtMemcpyKind kind) override {
    MemcpyRecord record;
    record.dst = dst;
    record.dest_max = dest_max;
    record.kind = kind;
    if ((src != nullptr) && (count > 0U)) {
      const auto *src_bytes = static_cast<const uint8_t *>(src);
      record.data.assign(src_bytes, src_bytes + count);
    }
    memcpy_records.emplace_back(std::move(record));
    return AclRuntimeStub::aclrtMemcpy(dst, dest_max, src, count, kind);
  }

  std::vector<MemcpyRecord> memcpy_records;
};

class HostWeightRecordingRuntimeStub : public VarInitDataRecordingAclRuntimeStub {
 public:
  aclError aclrtMalloc(void **ptr, size_t size, aclrtMemMallocPolicy policy) override {
    ++device_allocations;
    return AclRuntimeStub::aclrtMalloc(ptr, size, policy);
  }
  aclError aclrtMallocWithCfg(void **ptr, size_t size, aclrtMemMallocPolicy policy, aclrtMallocConfig *cfg) override {
    ++device_allocations;
    return AclRuntimeStub::aclrtMallocWithCfg(ptr, size, policy, cfg);
  }
  size_t device_allocations = 0U;
};

// 调度模式可观测桩：记录 RI 生命周期调用（RI、属性、值及全局调用顺序），支持失败注入。
// 同时写入 OM2_CALL_TRACE，与 fake 模型 SO 的 create/unload 记录合成完整时序，用于断言
// BuildBegin → SetAttribute → GertModelLoad → BuildEnd → GertModelUnload → Destroy 的全局顺序
class SchModeRecordingAclRuntimeStub : public AclRuntimeStub {
 public:
  bool fail_build_begin = false;
  bool fail_set_attribute = false;
  bool fail_build_end = false;
  bool fail_destroy = false;

  aclError aclmdlRIBuildBegin(aclmdlRI *modelRI, uint32_t flag) override {
    if (fail_build_begin) {
      TraceAppend("BuildBegin:fail");
      return ACL_ERROR_FAILURE;
    }
    TraceAppend("BuildBegin");
    return AclRuntimeStub::aclmdlRIBuildBegin(modelRI, flag);
  }

  // schMode 以 int32_t 地址经 value 传入（与 aclmdlSetConfigOpt 的 *_INT32 传值惯例一致），此处解引用记录实际值
  aclError aclmdlRISetAttribute(aclmdlRI modelRI, aclrtModelAttr modelAttrType, void *value) override {
    std::string record = "SetAttribute:schMode=";
    record += std::to_string((value == nullptr) ? -1 : (*static_cast<const int32_t *>(value)));
    TraceAppend(record);
    if (fail_set_attribute) {
      return ACL_ERROR_FAILURE;
    }
    return ACL_SUCCESS;
  }

  aclError aclmdlRIDestroy(aclmdlRI modelRI) override {
    TraceAppend("Destroy");
    if (fail_destroy) {
      return ACL_ERROR_FAILURE;
    }
    return ACL_SUCCESS;
  }

  aclError aclmdlRIBuildEnd(aclmdlRI modelRI, void *reserve) override {
    TraceAppend(fail_build_end ? "BuildEnd:fail" : "BuildEnd");
    if (fail_build_end) {
      return ACL_ERROR_FAILURE;
    }
    return AclRuntimeStub::aclmdlRIBuildEnd(modelRI, reserve);
  }

 private:
  static void TraceAppend(const std::string &line) {
    const char *trace = std::getenv("OM2_CALL_TRACE");
    if (trace == nullptr) {
      return;
    }
    std::ofstream ofs(trace, std::ios::app);
    ofs << line << "\n";
  }
};

// 记录 aclrtSet/GetStreamAttribute 调用的桩，用于流优先级用例
class RecordingStreamAttrStub : public ge::AclRuntimeStub {
 public:
  RecordingStreamAttrStub(const aclError set_ret, const aclError get_ret, const int32_t get_priority)
      : set_ret_(set_ret), get_ret_(get_ret), get_priority_(get_priority) {}

  aclError aclrtSetStreamAttribute(aclrtStream stream, aclrtStreamAttr attr, aclrtStreamAttrValue *value) override {
    (void)attr;
    set_streams_.push_back(stream);
    set_priorities_.push_back(value == nullptr ? -1 : static_cast<int32_t>(value->streamPriority));
    return set_ret_;
  }

  aclError aclrtGetStreamAttribute(aclrtStream stream, aclrtStreamAttr attr, aclrtStreamAttrValue *value) override {
    (void)stream;
    (void)attr;
    if (value != nullptr) {
      value->streamPriority = get_priority_;
    }
    return get_ret_;
  }

  aclError set_ret_;
  aclError get_ret_;
  int32_t get_priority_;
  std::vector<aclrtStream> set_streams_;
  std::vector<int32_t> set_priorities_;
};

gert::Om2ModelLoadArg MakeOm2LoadArg() {
  gert::Om2ModelLoadArg load_arg;
  load_arg.device_id = 0;
  load_arg.model_id = kTestModelId;
  return load_arg;
}

std::vector<std::string> ReadTraceFile(const std::string &trace_file) {
  std::ifstream ifs(trace_file);
  std::vector<std::string> lines;
  std::string line;
  while (std::getline(ifs, line)) {
    lines.push_back(line);
  }
  return lines;
}
}  // namespace

class Om2ModelExecutorUt : public testing::Test {
 protected:
  static void ExpectNoDeterministicWrites(const char *phase) {
    for (const auto &record : AclRuntimeStub::GetInstance()->GetSysParamSetRecords()) {
      EXPECT_NE(record.opt, ACL_OPT_DETERMINISTIC)
          << phase << (record.is_context ? " Context write" : " process write");
    }
  }

  void SetUp() override {
    unsetenv("OM2_EXPECT_WORK_PTR_MODE");
    unsetenv("OM2_EXPECT_WORK_PTR_VALUE");
    unsetenv("OM2_EXPECT_CONST0_MODE");
    unsetenv("OM2_EXPECT_CONST0_FIRST_BYTE");
    unsetenv("OM2_EXPECT_CONST0_PTR_MODE");
    unsetenv("OM2_EXPECT_CONST0_PTR_VALUE");
    unsetenv("OM2_EXPECT_CONST1_MODE");
    unsetenv("OM2_EXPECT_CONST1_FIRST_BYTE");
    unsetenv("OM2_EXPECT_CONST2_MODE");
    unsetenv("OM2_EXPECT_CONST2_FIRST_BYTE");
    unsetenv("OM2_EXPECT_CONST1_CONST2_PTR_EQUAL");
    unsetenv("OM2_EXPECT_VAR0_MODE");
    unsetenv("OM2_EXPECT_SESSION_ID");
    unsetenv("OM2_EXPECT_MODEL_ID");
    unsetenv("OM2_EXPECT_INSTANCE_HANDLE_MODE");
    unsetenv("OM2_EXPECT_EXTERNAL_RT_MODEL_MODE");
    unsetenv("OM2_CALL_TRACE");
    unsetenv("OM2_FAKE_STREAM_DESC_MODE");
    unsetenv("OM2_FAKE_RUN_RET");
    unsetenv("OM2_EXPECT_INPUT_FUSION_SIZE");
  }

  void TearDown() override {
    (void)unsetenv("OM2_FAKE_VAR_NUM");
    unsetenv("OM2_EXPECT_INPUT_FUSION_SIZE");
    unsetenv("OM2_EXPECT_WORK_PTR_MODE");
    unsetenv("OM2_EXPECT_WORK_PTR_VALUE");
    unsetenv("OM2_EXPECT_CONST0_MODE");
    unsetenv("OM2_EXPECT_CONST0_FIRST_BYTE");
    unsetenv("OM2_EXPECT_CONST0_PTR_MODE");
    unsetenv("OM2_EXPECT_CONST0_PTR_VALUE");
    unsetenv("OM2_EXPECT_CONST1_MODE");
    unsetenv("OM2_EXPECT_CONST1_FIRST_BYTE");
    unsetenv("OM2_EXPECT_CONST2_MODE");
    unsetenv("OM2_EXPECT_CONST2_FIRST_BYTE");
    unsetenv("OM2_EXPECT_CONST1_CONST2_PTR_EQUAL");
    unsetenv("OM2_EXPECT_VAR0_MODE");
    unsetenv("OM2_EXPECT_SESSION_ID");
    unsetenv("OM2_EXPECT_MODEL_ID");
    unsetenv("OM2_EXPECT_INSTANCE_HANDLE_MODE");
    unsetenv("OM2_EXPECT_EXTERNAL_RT_MODEL_MODE");
    unsetenv("OM2_CALL_TRACE");
    unsetenv("OM2_FAKE_STREAM_DESC_MODE");
    unsetenv("OM2_FAKE_RUN_RET");
    ge::AclRuntimeStub::Reset();
  }

  static void SetUpTestSuite() {
    test_work_dir_ = EnvPath().GetOrCreateCaseTmpPath("Om2ModelExecutorUt");
    setenv("ASCEND_WORK_PATH", test_work_dir_.c_str(), 1);
    om2_file_path_ = PathUtils::Join({test_work_dir_, std::string(kOm2BaseName) + ".om2"});
    om2_fileconst_file_path_ = PathUtils::Join({test_work_dir_, std::string(kOm2BaseName) + "_fileconst.om2"});
    om2_combined_file_path_ = PathUtils::Join({test_work_dir_, std::string(kOm2BaseName) + "_combined.om2"});
    om2_mixed_file_path_ = PathUtils::Join({test_work_dir_, std::string(kOm2BaseName) + "_mixed.om2"});
    om2_duplicate_individual_file_path_ =
        PathUtils::Join({test_work_dir_, std::string(kOm2BaseName) + "_duplicate_individual.om2"});
    om2_stream_desc_file_path_ = PathUtils::Join({test_work_dir_, std::string(kOm2BaseName) + "_stream_desc.om2"});
    PrepareOm2File();
    PrepareFileConstOm2File();
    PrepareCombinedFileConstOm2File();
    PrepareMixedOm2File();
    PrepareDuplicateIndividualOm2File();
    PrepareStreamDescOm2File();
  }

  static void TearDownTestSuite() {
    unsetenv("ASCEND_WORK_PATH");
    EnvPath().RemoveRfCaseTmpPath("Om2ModelExecutorUt");
  }

  static void PrepareOm2File() {
    std::call_once(prepare_once_, []() {
      const std::string runtime_dir = PathUtils::Join({test_work_dir_, "fake_runtime"});
      const std::string build_dir = PathUtils::Join({runtime_dir, "build"});
      const std::string so_path = PathUtils::Join({runtime_dir, "libg1_om2.so"});
      const std::string archive_constant_path = PathUtils::Join({test_work_dir_, "constant_0"});
      const std::string archive_constant_cfg_path = PathUtils::Join({test_work_dir_, "constants_config.json"});

      (void)PathUtils::RemoveDirectories(runtime_dir);
      ASSERT_EQ(CreateDir(runtime_dir), 0);
      WriteTextFile(PathUtils::Join({runtime_dir, "g1_interface.h"}), MakeInterfaceHeader());
      WriteTextFile(PathUtils::Join({runtime_dir, "g1_resources.cpp"}), MakeEmptyCpp("g1_interface.h"));
      WriteTextFile(PathUtils::Join({runtime_dir, "g1_kernel_reg.cpp"}), MakeEmptyCpp("g1_interface.h"));
      WriteTextFile(PathUtils::Join({runtime_dir, "g1_args_manager.cpp"}), MakeEmptyCpp("g1_interface.h"));
      WriteTextFile(PathUtils::Join({runtime_dir, "g1_load_and_run.cpp"}), MakeLoadAndRunCpp());
      WriteTextFile(PathUtils::Join({runtime_dir, "CMakeLists.txt"}), MakeCMakeLists());

      const std::string cmake_config_cmd = "cmake -S " + runtime_dir + " -B " + build_dir;
      const std::string cmake_build_cmd = "cmake --build " + build_dir + " -j1";
      RunCommandOrAssert(cmake_config_cmd);
      RunCommandOrAssert(cmake_build_cmd);
      ASSERT_EQ(mmAccess2(so_path.c_str(), M_F_OK), EOK);

      WriteBinaryFile(archive_constant_path,
                      std::vector<uint8_t>{1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U, 9U, 10U, 11U, 12U, 13U, 14U, 15U, 16U});
      WriteTextFile(archive_constant_cfg_path, MakeConstantsConfigJson());

      gert::ZipArchiveWriter zip_writer(om2_file_path_);
      ASSERT_TRUE(zip_writer.IsMemFileOpened());
      const auto manifest = MakeManifestJson();
      const auto model_meta = MakeModelMetaJson();
      ASSERT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
      ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false));
      const auto op_attr = MakeEmptyOpAttrJson();
      ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/op_attr.json", op_attr.data(), op_attr.size(), false));
      ASSERT_TRUE(zip_writer.WriteFile("data/model_0/runtime/CMakeLists.txt",
                                       PathUtils::Join({runtime_dir, "CMakeLists.txt"}), false));
      ASSERT_TRUE(zip_writer.WriteFile("data/model_0/runtime/g1_interface.h",
                                       PathUtils::Join({runtime_dir, "g1_interface.h"}), false));
      ASSERT_TRUE(zip_writer.WriteFile("data/model_0/runtime/g1_resources.cpp",
                                       PathUtils::Join({runtime_dir, "g1_resources.cpp"}), false));
      ASSERT_TRUE(zip_writer.WriteFile("data/model_0/runtime/g1_kernel_reg.cpp",
                                       PathUtils::Join({runtime_dir, "g1_kernel_reg.cpp"}), false));
      ASSERT_TRUE(zip_writer.WriteFile("data/model_0/runtime/g1_args_manager.cpp",
                                       PathUtils::Join({runtime_dir, "g1_args_manager.cpp"}), false));
      ASSERT_TRUE(zip_writer.WriteFile("data/model_0/runtime/g1_load_and_run.cpp",
                                       PathUtils::Join({runtime_dir, "g1_load_and_run.cpp"}), false));
      ASSERT_TRUE(zip_writer.WriteFile("data/model_0/runtime/libg1_om2.so", so_path, false));
      ASSERT_TRUE(zip_writer.WriteFile("data/constants/constant_0", archive_constant_path, false));
      ASSERT_TRUE(zip_writer.WriteFile("data/model_0/constants_config.json", archive_constant_cfg_path, false));
      ASSERT_TRUE(zip_writer.SaveModelDataToFile());
      ASSERT_EQ(mmAccess2(om2_file_path_.c_str(), M_F_OK), EOK);
    });
  }

  static void PrepareFileConstOm2File() {
    std::call_once(prepare_fileconst_once_, []() {
      const std::string runtime_dir = PathUtils::Join({test_work_dir_, "fake_runtime_fileconst"});
      const std::string build_dir = PathUtils::Join({runtime_dir, "build"});
      const std::string so_path = PathUtils::Join({runtime_dir, "libg1_om2.so"});
      const std::string archive_constant_cfg_path =
          PathUtils::Join({test_work_dir_, "fileconst_constants_config.json"});
      const std::string weight_dir = PathUtils::Join({test_work_dir_, "weight"});
      const std::string file_const_path = PathUtils::Join({weight_dir, "fc.bin"});

      (void)PathUtils::RemoveDirectories(runtime_dir);
      ASSERT_EQ(CreateDir(runtime_dir), 0);
      WriteTextFile(PathUtils::Join({runtime_dir, "g1_interface.h"}), MakeInterfaceHeader());
      WriteTextFile(PathUtils::Join({runtime_dir, "g1_resources.cpp"}), MakeEmptyCpp("g1_interface.h"));
      WriteTextFile(PathUtils::Join({runtime_dir, "g1_kernel_reg.cpp"}), MakeEmptyCpp("g1_interface.h"));
      WriteTextFile(PathUtils::Join({runtime_dir, "g1_args_manager.cpp"}), MakeEmptyCpp("g1_interface.h"));
      WriteTextFile(PathUtils::Join({runtime_dir, "g1_load_and_run.cpp"}), MakeLoadAndRunCpp());
      WriteTextFile(PathUtils::Join({runtime_dir, "CMakeLists.txt"}), MakeCMakeLists());

      const std::string cmake_config_cmd = "cmake -S " + runtime_dir + " -B " + build_dir;
      const std::string cmake_build_cmd = "cmake --build " + build_dir + " -j1";
      RunCommandOrAssert(cmake_config_cmd);
      RunCommandOrAssert(cmake_build_cmd);
      ASSERT_EQ(mmAccess2(so_path.c_str(), M_F_OK), EOK);

      WriteTextFile(archive_constant_cfg_path, MakeIndividualConstantsConfigJson());
      WriteBinaryFile(file_const_path, {21U, 22U, 23U, 24U});

      gert::ZipArchiveWriter zip_writer(om2_fileconst_file_path_);
      ASSERT_TRUE(zip_writer.IsMemFileOpened());
      const auto manifest = MakeManifestJson();
      const auto model_meta = MakeModelMetaJson();
      ASSERT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
      ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false));
      const auto op_attr = MakeEmptyOpAttrJson();
      ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/op_attr.json", op_attr.data(), op_attr.size(), false));
      ASSERT_TRUE(zip_writer.WriteFile("data/model_0/runtime/CMakeLists.txt",
                                       PathUtils::Join({runtime_dir, "CMakeLists.txt"}), false));
      ASSERT_TRUE(zip_writer.WriteFile("data/model_0/runtime/g1_interface.h",
                                       PathUtils::Join({runtime_dir, "g1_interface.h"}), false));
      ASSERT_TRUE(zip_writer.WriteFile("data/model_0/runtime/g1_resources.cpp",
                                       PathUtils::Join({runtime_dir, "g1_resources.cpp"}), false));
      ASSERT_TRUE(zip_writer.WriteFile("data/model_0/runtime/g1_kernel_reg.cpp",
                                       PathUtils::Join({runtime_dir, "g1_kernel_reg.cpp"}), false));
      ASSERT_TRUE(zip_writer.WriteFile("data/model_0/runtime/g1_args_manager.cpp",
                                       PathUtils::Join({runtime_dir, "g1_args_manager.cpp"}), false));
      ASSERT_TRUE(zip_writer.WriteFile("data/model_0/runtime/g1_load_and_run.cpp",
                                       PathUtils::Join({runtime_dir, "g1_load_and_run.cpp"}), false));
      ASSERT_TRUE(zip_writer.WriteFile("data/model_0/runtime/libg1_om2.so", so_path, false));
      ASSERT_TRUE(zip_writer.WriteFile("data/model_0/constants_config.json", archive_constant_cfg_path, false));
      ASSERT_TRUE(zip_writer.SaveModelDataToFile());
      ASSERT_EQ(mmAccess2(om2_fileconst_file_path_.c_str(), M_F_OK), EOK);
    });
  }

  static void PrepareCombinedFileConstOm2File() {
    std::call_once(prepare_combined_once_, []() {
      const std::string runtime_dir = PathUtils::Join({test_work_dir_, "fake_runtime_combined"});
      const std::string build_dir = PathUtils::Join({runtime_dir, "build"});
      const std::string so_path = PathUtils::Join({runtime_dir, "libg1_om2.so"});
      const std::string archive_constant_cfg_path = PathUtils::Join({test_work_dir_, "combined_constants_config.json"});
      const std::string weight_dir = PathUtils::Join({test_work_dir_, "weight"});
      const std::string file_const_path = PathUtils::Join({weight_dir, "combined.bin"});

      (void)PathUtils::RemoveDirectories(runtime_dir);
      ASSERT_EQ(CreateDir(runtime_dir), 0);
      WriteTextFile(PathUtils::Join({runtime_dir, "g1_interface.h"}), MakeInterfaceHeader());
      WriteTextFile(PathUtils::Join({runtime_dir, "g1_resources.cpp"}), MakeEmptyCpp("g1_interface.h"));
      WriteTextFile(PathUtils::Join({runtime_dir, "g1_kernel_reg.cpp"}), MakeEmptyCpp("g1_interface.h"));
      WriteTextFile(PathUtils::Join({runtime_dir, "g1_args_manager.cpp"}), MakeEmptyCpp("g1_interface.h"));
      WriteTextFile(PathUtils::Join({runtime_dir, "g1_load_and_run.cpp"}), MakeLoadAndRunCpp());
      WriteTextFile(PathUtils::Join({runtime_dir, "CMakeLists.txt"}), MakeCMakeLists());

      const std::string cmake_config_cmd = "cmake -S " + runtime_dir + " -B " + build_dir;
      const std::string cmake_build_cmd = "cmake --build " + build_dir + " -j1";
      RunCommandOrAssert(cmake_config_cmd);
      RunCommandOrAssert(cmake_build_cmd);
      ASSERT_EQ(mmAccess2(so_path.c_str(), M_F_OK), EOK);

      WriteTextFile(archive_constant_cfg_path, MakeCombinedConstantsConfigJson());
      WriteBinaryFile(file_const_path, {41U, 42U, 43U, 44U});

      gert::ZipArchiveWriter zip_writer(om2_combined_file_path_);
      ASSERT_TRUE(zip_writer.IsMemFileOpened());
      const auto manifest = MakeManifestJson();
      const auto model_meta = MakeModelMetaJson();
      ASSERT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
      ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false));
      const auto op_attr = MakeEmptyOpAttrJson();
      ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/op_attr.json", op_attr.data(), op_attr.size(), false));
      ASSERT_TRUE(zip_writer.WriteFile("data/model_0/runtime/CMakeLists.txt",
                                       PathUtils::Join({runtime_dir, "CMakeLists.txt"}), false));
      ASSERT_TRUE(zip_writer.WriteFile("data/model_0/runtime/g1_interface.h",
                                       PathUtils::Join({runtime_dir, "g1_interface.h"}), false));
      ASSERT_TRUE(zip_writer.WriteFile("data/model_0/runtime/g1_resources.cpp",
                                       PathUtils::Join({runtime_dir, "g1_resources.cpp"}), false));
      ASSERT_TRUE(zip_writer.WriteFile("data/model_0/runtime/g1_kernel_reg.cpp",
                                       PathUtils::Join({runtime_dir, "g1_kernel_reg.cpp"}), false));
      ASSERT_TRUE(zip_writer.WriteFile("data/model_0/runtime/g1_args_manager.cpp",
                                       PathUtils::Join({runtime_dir, "g1_args_manager.cpp"}), false));
      ASSERT_TRUE(zip_writer.WriteFile("data/model_0/runtime/g1_load_and_run.cpp",
                                       PathUtils::Join({runtime_dir, "g1_load_and_run.cpp"}), false));
      ASSERT_TRUE(zip_writer.WriteFile("data/model_0/runtime/libg1_om2.so", so_path, false));
      ASSERT_TRUE(zip_writer.WriteFile("data/model_0/constants_config.json", archive_constant_cfg_path, false));
      ASSERT_TRUE(zip_writer.SaveModelDataToFile());
      ASSERT_EQ(mmAccess2(om2_combined_file_path_.c_str(), M_F_OK), EOK);
    });
  }

  static void PrepareMixedOm2File() {
    std::call_once(prepare_mixed_once_, []() {
      const std::string runtime_dir = PathUtils::Join({test_work_dir_, "fake_runtime_mixed"});
      const std::string build_dir = PathUtils::Join({runtime_dir, "build"});
      const std::string so_path = PathUtils::Join({runtime_dir, "libg1_om2.so"});
      const std::string archive_constant_path = PathUtils::Join({test_work_dir_, "constant_mixed_0"});
      const std::string archive_constant_cfg_path = PathUtils::Join({test_work_dir_, "mixed_constants_config.json"});
      const std::string weight_dir = PathUtils::Join({test_work_dir_, "weight"});
      const std::string individual_path = PathUtils::Join({weight_dir, "mixed_fc.bin"});
      const std::string combined_path = PathUtils::Join({weight_dir, "mixed_combined.bin"});

      (void)PathUtils::RemoveDirectories(runtime_dir);
      ASSERT_EQ(CreateDir(runtime_dir), 0);
      WriteTextFile(PathUtils::Join({runtime_dir, "g1_interface.h"}), MakeInterfaceHeader());
      WriteTextFile(PathUtils::Join({runtime_dir, "g1_resources.cpp"}), MakeEmptyCpp("g1_interface.h"));
      WriteTextFile(PathUtils::Join({runtime_dir, "g1_kernel_reg.cpp"}), MakeEmptyCpp("g1_interface.h"));
      WriteTextFile(PathUtils::Join({runtime_dir, "g1_args_manager.cpp"}), MakeEmptyCpp("g1_interface.h"));
      WriteTextFile(PathUtils::Join({runtime_dir, "g1_load_and_run.cpp"}), MakeLoadAndRunCpp());
      WriteTextFile(PathUtils::Join({runtime_dir, "CMakeLists.txt"}), MakeCMakeLists());

      const std::string cmake_config_cmd = "cmake -S " + runtime_dir + " -B " + build_dir;
      const std::string cmake_build_cmd = "cmake --build " + build_dir + " -j1";
      RunCommandOrAssert(cmake_config_cmd);
      RunCommandOrAssert(cmake_build_cmd);
      ASSERT_EQ(mmAccess2(so_path.c_str(), M_F_OK), EOK);

      WriteBinaryFile(archive_constant_path,
                      std::vector<uint8_t>{1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U, 9U, 10U, 11U, 12U, 13U, 14U, 15U, 16U});
      WriteTextFile(archive_constant_cfg_path, MakeMixedConstantsConfigJson());
      WriteBinaryFile(individual_path, {61U, 62U, 63U, 64U});
      WriteBinaryFile(combined_path, {71U, 72U, 73U, 74U});

      gert::ZipArchiveWriter zip_writer(om2_mixed_file_path_);
      ASSERT_TRUE(zip_writer.IsMemFileOpened());
      const auto manifest = MakeManifestJson();
      const auto model_meta = MakeModelMetaJson();
      ASSERT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
      ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false));
      const auto op_attr = MakeEmptyOpAttrJson();
      ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/op_attr.json", op_attr.data(), op_attr.size(), false));
      ASSERT_TRUE(zip_writer.WriteFile("data/model_0/runtime/CMakeLists.txt",
                                       PathUtils::Join({runtime_dir, "CMakeLists.txt"}), false));
      ASSERT_TRUE(zip_writer.WriteFile("data/model_0/runtime/g1_interface.h",
                                       PathUtils::Join({runtime_dir, "g1_interface.h"}), false));
      ASSERT_TRUE(zip_writer.WriteFile("data/model_0/runtime/g1_resources.cpp",
                                       PathUtils::Join({runtime_dir, "g1_resources.cpp"}), false));
      ASSERT_TRUE(zip_writer.WriteFile("data/model_0/runtime/g1_kernel_reg.cpp",
                                       PathUtils::Join({runtime_dir, "g1_kernel_reg.cpp"}), false));
      ASSERT_TRUE(zip_writer.WriteFile("data/model_0/runtime/g1_args_manager.cpp",
                                       PathUtils::Join({runtime_dir, "g1_args_manager.cpp"}), false));
      ASSERT_TRUE(zip_writer.WriteFile("data/model_0/runtime/g1_load_and_run.cpp",
                                       PathUtils::Join({runtime_dir, "g1_load_and_run.cpp"}), false));
      ASSERT_TRUE(zip_writer.WriteFile("data/model_0/runtime/libg1_om2.so", so_path, false));
      ASSERT_TRUE(zip_writer.WriteFile("data/constants/constant_0", archive_constant_path, false));
      ASSERT_TRUE(zip_writer.WriteFile("data/model_0/constants_config.json", archive_constant_cfg_path, false));
      ASSERT_TRUE(zip_writer.SaveModelDataToFile());
      ASSERT_EQ(mmAccess2(om2_mixed_file_path_.c_str(), M_F_OK), EOK);
    });
  }

  static void PrepareDuplicateIndividualOm2File() {
    std::call_once(prepare_duplicate_individual_once_, []() {
      const std::string runtime_dir = PathUtils::Join({test_work_dir_, "fake_runtime_duplicate_individual"});
      const std::string build_dir = PathUtils::Join({runtime_dir, "build"});
      const std::string so_path = PathUtils::Join({runtime_dir, "libg1_om2.so"});
      const std::string archive_constant_cfg_path =
          PathUtils::Join({test_work_dir_, "duplicate_individual_constants_config.json"});
      const std::string weight_dir = PathUtils::Join({test_work_dir_, "weight"});
      const std::string individual_path = PathUtils::Join({weight_dir, "duplicate_fc.bin"});

      (void)PathUtils::RemoveDirectories(runtime_dir);
      ASSERT_EQ(CreateDir(runtime_dir), 0);
      WriteTextFile(PathUtils::Join({runtime_dir, "g1_interface.h"}), MakeInterfaceHeader());
      WriteTextFile(PathUtils::Join({runtime_dir, "g1_resources.cpp"}), MakeEmptyCpp("g1_interface.h"));
      WriteTextFile(PathUtils::Join({runtime_dir, "g1_kernel_reg.cpp"}), MakeEmptyCpp("g1_interface.h"));
      WriteTextFile(PathUtils::Join({runtime_dir, "g1_args_manager.cpp"}), MakeEmptyCpp("g1_interface.h"));
      WriteTextFile(PathUtils::Join({runtime_dir, "g1_load_and_run.cpp"}), MakeLoadAndRunCpp());
      WriteTextFile(PathUtils::Join({runtime_dir, "CMakeLists.txt"}), MakeCMakeLists());

      const std::string cmake_config_cmd = "cmake -S " + runtime_dir + " -B " + build_dir;
      const std::string cmake_build_cmd = "cmake --build " + build_dir + " -j1";
      RunCommandOrAssert(cmake_config_cmd);
      RunCommandOrAssert(cmake_build_cmd);
      ASSERT_EQ(mmAccess2(so_path.c_str(), M_F_OK), EOK);

      WriteTextFile(archive_constant_cfg_path, MakeDuplicateIndividualConstantsConfigJson());
      WriteBinaryFile(individual_path, {101U, 102U, 103U, 104U});

      gert::ZipArchiveWriter zip_writer(om2_duplicate_individual_file_path_);
      ASSERT_TRUE(zip_writer.IsMemFileOpened());
      const auto manifest = MakeManifestJson();
      const auto model_meta = MakeModelMetaJson();
      ASSERT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
      ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false));
      const auto op_attr = MakeEmptyOpAttrJson();
      ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/op_attr.json", op_attr.data(), op_attr.size(), false));
      ASSERT_TRUE(zip_writer.WriteFile("data/model_0/runtime/CMakeLists.txt",
                                       PathUtils::Join({runtime_dir, "CMakeLists.txt"}), false));
      ASSERT_TRUE(zip_writer.WriteFile("data/model_0/runtime/g1_interface.h",
                                       PathUtils::Join({runtime_dir, "g1_interface.h"}), false));
      ASSERT_TRUE(zip_writer.WriteFile("data/model_0/runtime/g1_resources.cpp",
                                       PathUtils::Join({runtime_dir, "g1_resources.cpp"}), false));
      ASSERT_TRUE(zip_writer.WriteFile("data/model_0/runtime/g1_kernel_reg.cpp",
                                       PathUtils::Join({runtime_dir, "g1_kernel_reg.cpp"}), false));
      ASSERT_TRUE(zip_writer.WriteFile("data/model_0/runtime/g1_args_manager.cpp",
                                       PathUtils::Join({runtime_dir, "g1_args_manager.cpp"}), false));
      ASSERT_TRUE(zip_writer.WriteFile("data/model_0/runtime/g1_load_and_run.cpp",
                                       PathUtils::Join({runtime_dir, "g1_load_and_run.cpp"}), false));
      ASSERT_TRUE(zip_writer.WriteFile("data/model_0/runtime/libg1_om2.so", so_path, false));
      ASSERT_TRUE(zip_writer.WriteFile("data/model_0/constants_config.json", archive_constant_cfg_path, false));
      ASSERT_TRUE(zip_writer.SaveModelDataToFile());
      ASSERT_EQ(mmAccess2(om2_duplicate_individual_file_path_.c_str(), M_F_OK), EOK);
    });
  }

  static void PrepareStreamDescOm2File() {
    std::call_once(prepare_stream_desc_once_, []() {
      const std::string runtime_dir = PathUtils::Join({test_work_dir_, "fake_runtime_stream_desc"});
      const std::string build_dir = PathUtils::Join({runtime_dir, "build"});
      const std::string so_path = PathUtils::Join({runtime_dir, "libg1_om2.so"});

      (void)PathUtils::RemoveDirectories(runtime_dir);
      ASSERT_EQ(CreateDir(runtime_dir), 0);
      WriteTextFile(PathUtils::Join({runtime_dir, "g1_interface.h"}), MakeInterfaceHeader());
      WriteTextFile(PathUtils::Join({runtime_dir, "g1_resources.cpp"}), MakeEmptyCpp("g1_interface.h"));
      WriteTextFile(PathUtils::Join({runtime_dir, "g1_kernel_reg.cpp"}), MakeEmptyCpp("g1_interface.h"));
      WriteTextFile(PathUtils::Join({runtime_dir, "g1_args_manager.cpp"}), MakeEmptyCpp("g1_interface.h"));
      WriteTextFile(PathUtils::Join({runtime_dir, "g1_load_and_run.cpp"}), MakeLoadAndRunCppWithStreamDesc());
      WriteTextFile(PathUtils::Join({runtime_dir, "CMakeLists.txt"}), MakeCMakeLists());

      const std::string cmake_config_cmd = "cmake -S " + runtime_dir + " -B " + build_dir;
      const std::string cmake_build_cmd = "cmake --build " + build_dir + " -j1";
      RunCommandOrAssert(cmake_config_cmd);
      RunCommandOrAssert(cmake_build_cmd);
      ASSERT_EQ(mmAccess2(so_path.c_str(), M_F_OK), EOK);

      gert::ZipArchiveWriter zip_writer(om2_stream_desc_file_path_);
      ASSERT_TRUE(zip_writer.IsMemFileOpened());
      const auto manifest = MakeManifestJson();
      const auto model_meta = MakeModelMetaJson();
      ASSERT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
      ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false));
      const auto op_attr = MakeEmptyOpAttrJson();
      ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/op_attr.json", op_attr.data(), op_attr.size(), false));
      ASSERT_TRUE(zip_writer.WriteFile("data/model_0/runtime/CMakeLists.txt",
                                       PathUtils::Join({runtime_dir, "CMakeLists.txt"}), false));
      ASSERT_TRUE(zip_writer.WriteFile("data/model_0/runtime/g1_interface.h",
                                       PathUtils::Join({runtime_dir, "g1_interface.h"}), false));
      ASSERT_TRUE(zip_writer.WriteFile("data/model_0/runtime/g1_resources.cpp",
                                       PathUtils::Join({runtime_dir, "g1_resources.cpp"}), false));
      ASSERT_TRUE(zip_writer.WriteFile("data/model_0/runtime/g1_kernel_reg.cpp",
                                       PathUtils::Join({runtime_dir, "g1_kernel_reg.cpp"}), false));
      ASSERT_TRUE(zip_writer.WriteFile("data/model_0/runtime/g1_args_manager.cpp",
                                       PathUtils::Join({runtime_dir, "g1_args_manager.cpp"}), false));
      ASSERT_TRUE(zip_writer.WriteFile("data/model_0/runtime/g1_load_and_run.cpp",
                                       PathUtils::Join({runtime_dir, "g1_load_and_run.cpp"}), false));
      ASSERT_TRUE(zip_writer.WriteFile("data/model_0/runtime/libg1_om2.so", so_path, false));
      const std::string constants_config = "{}";
      ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/constants_config.json", constants_config.data(),
                                        constants_config.size(), false));
      ASSERT_TRUE(zip_writer.SaveModelDataToFile());
      ASSERT_EQ(mmAccess2(om2_stream_desc_file_path_.c_str(), M_F_OK), EOK);
    });
  }

  static ModelDataHolder LoadValidModelData() {
    PrepareOm2File();
    uint32_t model_buf_size = 0U;
    auto model_buf = GetBinDataFromFile(om2_file_path_, model_buf_size);
    EXPECT_NE(model_buf, nullptr);
    EXPECT_GT(model_buf_size, 0U);

    ModelDataHolder holder;
    holder.model_data.model_data = model_buf.get();
    holder.model_data.model_len = model_buf_size;
    holder.model_data.om_path = om2_file_path_;
    holder.buffer = std::move(model_buf);
    return holder;
  }

  // work_size=2048、zero_copy_size=1024 的模型，用于外部工作内存校验口径测试
  static ModelDataHolder LoadValidZeroCopyModelData() {
    PrepareOm2File();
    gert::GertBuffer model_buf;
    const std::string om2_mem_path = PathUtils::Join({test_work_dir_, "zero_copy_model.om2"});
    const std::string runtime_dir = PathUtils::Join({test_work_dir_, "fake_runtime"});
    const std::string so_path = PathUtils::Join({runtime_dir, "libg1_om2.so"});

    gert::ZipArchiveWriter zip_writer(om2_mem_path);
    EXPECT_TRUE(zip_writer.IsMemFileOpened());
    const auto manifest = MakeManifestJson();
    const auto model_meta = MakeModelMetaJsonWithZeroCopySize();
    EXPECT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
    EXPECT_TRUE(zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false));
    const auto op_attr = MakeEmptyOpAttrJson();
    EXPECT_TRUE(zip_writer.WriteBytes("data/model_0/op_attr.json", op_attr.data(), op_attr.size(), false));
    const std::string constants_config = "{}";
    EXPECT_TRUE(zip_writer.WriteBytes("data/model_0/constants_config.json", constants_config.data(),
                                      constants_config.size(), false));
    EXPECT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/libg1_om2.so", so_path, false));
    EXPECT_TRUE(zip_writer.SaveModelData(model_buf, false));
    EXPECT_NE(model_buf.data, nullptr);
    EXPECT_GT(model_buf.length, 0U);

    ModelDataHolder holder;
    holder.model_data.model_data = model_buf.data.get();
    holder.model_data.model_len = model_buf.length;
    holder.model_data.om_path = om2_mem_path;
    holder.shared_buffer = model_buf.data;
    return holder;
  }

  static ModelDataHolder LoadValidFileConstModelData() {
    PrepareFileConstOm2File();
    uint32_t model_buf_size = 0U;
    auto model_buf = GetBinDataFromFile(om2_fileconst_file_path_, model_buf_size);
    EXPECT_NE(model_buf, nullptr);
    EXPECT_GT(model_buf_size, 0U);

    ModelDataHolder holder;
    holder.model_data.model_data = model_buf.get();
    holder.model_data.model_len = model_buf_size;
    holder.model_data.om_path = om2_fileconst_file_path_;
    holder.buffer = std::move(model_buf);
    return holder;
  }

  static ModelDataHolder LoadValidCombinedModelData() {
    PrepareCombinedFileConstOm2File();
    uint32_t model_buf_size = 0U;
    auto model_buf = GetBinDataFromFile(om2_combined_file_path_, model_buf_size);
    EXPECT_NE(model_buf, nullptr);
    EXPECT_GT(model_buf_size, 0U);

    ModelDataHolder holder;
    holder.model_data.model_data = model_buf.get();
    holder.model_data.model_len = model_buf_size;
    holder.model_data.om_path = om2_combined_file_path_;
    holder.buffer = std::move(model_buf);
    return holder;
  }

  static ModelDataHolder LoadValidMixedModelData() {
    PrepareMixedOm2File();
    uint32_t model_buf_size = 0U;
    auto model_buf = GetBinDataFromFile(om2_mixed_file_path_, model_buf_size);
    EXPECT_NE(model_buf, nullptr);
    EXPECT_GT(model_buf_size, 0U);

    ModelDataHolder holder;
    holder.model_data.model_data = model_buf.get();
    holder.model_data.model_len = model_buf_size;
    holder.model_data.om_path = om2_mixed_file_path_;
    holder.buffer = std::move(model_buf);
    return holder;
  }

  static ModelDataHolder LoadValidDuplicateIndividualModelData() {
    PrepareDuplicateIndividualOm2File();
    uint32_t model_buf_size = 0U;
    auto model_buf = GetBinDataFromFile(om2_duplicate_individual_file_path_, model_buf_size);
    EXPECT_NE(model_buf, nullptr);
    EXPECT_GT(model_buf_size, 0U);

    ModelDataHolder holder;
    holder.model_data.model_data = model_buf.get();
    holder.model_data.model_len = model_buf_size;
    holder.model_data.om_path = om2_duplicate_individual_file_path_;
    holder.buffer = std::move(model_buf);
    return holder;
  }

  static void ConstructIoTensors(std::vector<gert::Tensor> &input_tensors, std::vector<gert::Tensor> &output_tensors,
                                 std::vector<gert::Tensor *> &inputs, std::vector<gert::Tensor *> &outputs) {
    input_tensors.resize(2);
    output_tensors.resize(1);
    TensorCheckUtils::ConstructGertTensor(input_tensors[0], {2, 16}, DataType::DT_FLOAT, Format::FORMAT_ND);
    TensorCheckUtils::ConstructGertTensor(input_tensors[1], {2, 16}, DataType::DT_FLOAT, Format::FORMAT_ND);
    TensorCheckUtils::ConstructGertTensor(output_tensors[0], {2, 16}, DataType::DT_FLOAT, Format::FORMAT_ND);

    inputs = {&input_tensors[0], &input_tensors[1]};
    outputs = {&output_tensors[0]};
  }

  // 输入0、输出0 的大小（字节数）由参数指定，按 float 类型构造；输入1 沿用默认大小
  static void ConstructIoTensorsWithSize(std::vector<gert::Tensor> &input_tensors,
                                         std::vector<gert::Tensor> &output_tensors, std::vector<gert::Tensor *> &inputs,
                                         std::vector<gert::Tensor *> &outputs, const size_t input0_size,
                                         const size_t output0_size) {
    input_tensors.resize(2);
    output_tensors.resize(1);
    TensorCheckUtils::ConstructGertTensor(input_tensors[0], {static_cast<int64_t>(input0_size / 4U)},
                                          DataType::DT_FLOAT, Format::FORMAT_ND);
    TensorCheckUtils::ConstructGertTensor(input_tensors[1], {2, 16}, DataType::DT_FLOAT, Format::FORMAT_ND);
    TensorCheckUtils::ConstructGertTensor(output_tensors[0], {static_cast<int64_t>(output0_size / 4U)},
                                          DataType::DT_FLOAT, Format::FORMAT_ND);

    inputs = {&input_tensors[0], &input_tensors[1]};
    outputs = {&output_tensors[0]};
  }

  // 使用指定 model_meta 的归档，其余条目与默认归档一致
  static ModelDataHolder MakeArchiveModelData(const std::string &case_suffix, const std::string &model_meta) {
    PrepareOm2File();
    gert::GertBuffer model_buf;
    const auto om_path = PathUtils::Join({test_work_dir_, "meta_" + case_suffix + ".om2"});
    const auto so_path = PathUtils::Join({test_work_dir_, "fake_runtime", "libg1_om2.so"});
    gert::ZipArchiveWriter zip_writer(om_path);
    EXPECT_TRUE(zip_writer.IsMemFileOpened());
    EXPECT_TRUE(zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false));
    const auto op_attr = MakeEmptyOpAttrJson();
    EXPECT_TRUE(zip_writer.WriteBytes("data/model_0/op_attr.json", op_attr.data(), op_attr.size(), false));
    EXPECT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/libg1_om2.so", so_path, false));
    const auto manifest = MakeManifestJson();
    EXPECT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
    const std::string constants_config = "{}";
    EXPECT_TRUE(zip_writer.WriteBytes("data/model_0/constants_config.json", constants_config.data(),
                                      constants_config.size(), false));
    EXPECT_TRUE(zip_writer.SaveModelData(model_buf, false));

    ModelDataHolder holder;
    holder.model_data.model_data = model_buf.data.get();
    holder.model_data.model_len = model_buf.length;
    holder.model_data.om_path = om_path;
    holder.shared_buffer = model_buf.data;
    return holder;
  }

  // 输入0、输出0 的模型大小分别为 input_size、output_size 字节，输入1 的大小保持未知（0）
  static ModelDataHolder MakeIoSizeArchiveModelData(const std::string &case_suffix, const size_t input_size,
                                                    const size_t output_size) {
    std::string model_meta = MakeModelMetaJson();
    const std::string input_size_field = R"("size": 0)";
    const auto input_size_pos = model_meta.find(input_size_field);
    EXPECT_NE(input_size_pos, std::string::npos);
    if (input_size_pos != std::string::npos) {
      model_meta.replace(input_size_pos, input_size_field.size(), "\"size\": " + std::to_string(input_size));
    }
    const std::string output_size_field = R"("size": 4)";
    const auto output_size_pos = model_meta.find(output_size_field);
    EXPECT_NE(output_size_pos, std::string::npos);
    if (output_size_pos != std::string::npos) {
      model_meta.replace(output_size_pos, output_size_field.size(), "\"size\": " + std::to_string(output_size));
    }
    return MakeArchiveModelData(case_suffix, model_meta);
  }

  // 变量初始数据块经 model_meta.json 的 var_weight_file_name 按名寻址（归档里没有独立的变量配置文件）。
  // declare_weight_file 为真时在 model_meta 里声明块名；配合 var_weight_data 为空可构造
  // "声明了名字但归档内无该条目"的损坏包场景。
  static ModelDataHolder MakeVariableArchiveModelData(const std::string &case_suffix,
                                                      const std::vector<uint8_t> *var_weight_data,
                                                      const bool declare_weight_file = true) {
    PrepareOm2File();
    gert::GertBuffer model_buf;
    const auto om_path = PathUtils::Join({test_work_dir_, "variable_archive_" + case_suffix + ".om2"});
    const auto so_path = PathUtils::Join({test_work_dir_, "fake_runtime", "libg1_om2.so"});
    gert::ZipArchiveWriter zip_writer(om_path);
    EXPECT_TRUE(zip_writer.IsMemFileOpened());
    const auto model_meta = MakeModelMetaJsonWithVarWeight(declare_weight_file ? "var_weight_data_0" : "");
    EXPECT_TRUE(zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false));
    const auto op_attr = MakeEmptyOpAttrJson();
    EXPECT_TRUE(zip_writer.WriteBytes("data/model_0/op_attr.json", op_attr.data(), op_attr.size(), false));
    EXPECT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/libg1_om2.so", so_path, false));
    const auto manifest = MakeManifestJson();
    EXPECT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
    const std::string constants_config = "{}";
    EXPECT_TRUE(zip_writer.WriteBytes("data/model_0/constants_config.json", constants_config.data(),
                                      constants_config.size(), false));
    if (var_weight_data != nullptr) {
      EXPECT_TRUE(zip_writer.WriteBytes("data/variables/var_weight_data_0", var_weight_data->data(),
                                        var_weight_data->size(), false));
    }
    EXPECT_TRUE(zip_writer.SaveModelData(model_buf, false));

    ModelDataHolder holder;
    holder.model_data.model_data = model_buf.data.get();
    holder.model_data.model_len = model_buf.length;
    holder.model_data.om_path = om_path;
    holder.shared_buffer = model_buf.data;
    return holder;
  }

  static ModelDataHolder MakeConstantsArchiveModelData(const std::string &case_suffix,
                                                       const std::string &constants_config_json) {
    PrepareOm2File();
    gert::GertBuffer model_buf;
    const auto om_path = PathUtils::Join({test_work_dir_, "const_index_" + case_suffix + ".om2"});
    const auto so_path = PathUtils::Join({test_work_dir_, "fake_runtime", "libg1_om2.so"});
    gert::ZipArchiveWriter zip_writer(om_path);
    EXPECT_TRUE(zip_writer.IsMemFileOpened());
    const auto model_meta = MakeModelMetaJson();
    EXPECT_TRUE(zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false));
    const auto op_attr = MakeEmptyOpAttrJson();
    EXPECT_TRUE(zip_writer.WriteBytes("data/model_0/op_attr.json", op_attr.data(), op_attr.size(), false));
    EXPECT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/libg1_om2.so", so_path, false));
    const auto manifest = MakeManifestJson();
    EXPECT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
    EXPECT_TRUE(zip_writer.WriteBytes("data/model_0/constants_config.json", constants_config_json.data(),
                                      constants_config_json.size(), false));
    const std::vector<uint8_t> constant_blob{1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U, 9U, 10U, 11U, 12U, 13U, 14U, 15U, 16U};
    EXPECT_TRUE(zip_writer.WriteBytes("data/constants/constant_0", constant_blob.data(), constant_blob.size(), false));
    EXPECT_TRUE(zip_writer.SaveModelData(model_buf, false));

    ModelDataHolder holder;
    holder.model_data.model_data = model_buf.data.get();
    holder.model_data.model_len = model_buf.length;
    holder.model_data.om_path = om_path;
    holder.shared_buffer = model_buf.data;
    return holder;
  }

  // 在常量模型基础上追加一个自定义算子共享库条目（data/custom_ops/shared_libs/*.so），
  // 用于覆盖自定义算子 SO 的 memfd/dlopen 生命周期管理
  static ModelDataHolder MakeCustomOpLibArchiveModelData() {
    PrepareOm2File();
    gert::GertBuffer model_buf;
    const auto om_path = PathUtils::Join({test_work_dir_, "custom_op_lib.om2"});
    const auto so_path = PathUtils::Join({test_work_dir_, "fake_runtime", "libg1_om2.so"});
    gert::ZipArchiveWriter zip_writer(om_path);
    EXPECT_TRUE(zip_writer.IsMemFileOpened());
    const auto model_meta = MakeModelMetaJson();
    EXPECT_TRUE(zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false));
    const auto op_attr = MakeEmptyOpAttrJson();
    EXPECT_TRUE(zip_writer.WriteBytes("data/model_0/op_attr.json", op_attr.data(), op_attr.size(), false));
    EXPECT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/libg1_om2.so", so_path, false));
    EXPECT_TRUE(WriteFileToZip(zip_writer, "data/custom_ops/shared_libs/libcust_op.so", so_path, false));
    const auto manifest = MakeManifestJson();
    EXPECT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
    const auto constants_config = MakeConstantsConfigJson();
    EXPECT_TRUE(zip_writer.WriteBytes("data/model_0/constants_config.json", constants_config.data(),
                                      constants_config.size(), false));
    const std::vector<uint8_t> constant_blob{1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U, 9U, 10U, 11U, 12U, 13U, 14U, 15U, 16U};
    EXPECT_TRUE(zip_writer.WriteBytes("data/constants/constant_0", constant_blob.data(), constant_blob.size(), false));
    EXPECT_TRUE(zip_writer.SaveModelData(model_buf, false));

    ModelDataHolder holder;
    holder.model_data.model_data = model_buf.data.get();
    holder.model_data.model_len = model_buf.length;
    holder.model_data.om_path = om_path;
    holder.shared_buffer = model_buf.data;
    return holder;
  }

  static ModelDataHolder LoadStreamDescModelData() {
    PrepareStreamDescOm2File();
    uint32_t model_buf_size = 0U;
    auto model_buf = GetBinDataFromFile(om2_stream_desc_file_path_, model_buf_size);
    EXPECT_NE(model_buf, nullptr);
    EXPECT_GT(model_buf_size, 0U);

    ModelDataHolder holder;
    holder.model_data.model_data = model_buf.get();
    holder.model_data.model_len = model_buf_size;
    holder.model_data.om_path = om2_stream_desc_file_path_;
    holder.buffer = std::move(model_buf);
    return holder;
  }

  static std::string test_work_dir_;
  static std::string om2_file_path_;
  static std::string om2_fileconst_file_path_;
  static std::string om2_combined_file_path_;
  static std::string om2_mixed_file_path_;
  static std::string om2_duplicate_individual_file_path_;
  static std::string om2_stream_desc_file_path_;
  static std::once_flag prepare_once_;
  static std::once_flag prepare_fileconst_once_;
  static std::once_flag prepare_combined_once_;
  static std::once_flag prepare_mixed_once_;
  static std::once_flag prepare_duplicate_individual_once_;
  static std::once_flag prepare_stream_desc_once_;
};

std::string Om2ModelExecutorUt::test_work_dir_;
std::string Om2ModelExecutorUt::om2_file_path_;
std::string Om2ModelExecutorUt::om2_fileconst_file_path_;
std::string Om2ModelExecutorUt::om2_combined_file_path_;
std::string Om2ModelExecutorUt::om2_mixed_file_path_;
std::string Om2ModelExecutorUt::om2_duplicate_individual_file_path_;
std::string Om2ModelExecutorUt::om2_stream_desc_file_path_;
std::once_flag Om2ModelExecutorUt::prepare_once_;
std::once_flag Om2ModelExecutorUt::prepare_fileconst_once_;
std::once_flag Om2ModelExecutorUt::prepare_combined_once_;
std::once_flag Om2ModelExecutorUt::prepare_mixed_once_;
std::once_flag Om2ModelExecutorUt::prepare_duplicate_individual_once_;
std::once_flag Om2ModelExecutorUt::prepare_stream_desc_once_;

TEST_F(Om2ModelExecutorUt, load_invalid_model_data) {
  gert::Om2ModelExecutor executor;
  ModelData invalid_model_data{};
  auto load_arg = MakeOm2LoadArg();
  EXPECT_NE(executor.Load(invalid_model_data, load_arg, 1U), SUCCESS);
}

TEST_F(Om2ModelExecutorUt, load_ok) {
  auto model_data_holder = LoadValidModelData();
  gert::Om2ModelExecutor executor;
  auto load_arg = MakeOm2LoadArg();
  AclRuntimeStub::GetInstance()->ClearDeterministicConfigStub();
  EXPECT_EQ(executor.Load(model_data_holder.model_data, load_arg, 1U), SUCCESS);
  ExpectNoDeterministicWrites("Load");
}

TEST_F(Om2ModelExecutorUt, load_passes_input_fusion_size_through_load_options) {
  EnvValueGuard fusion_guard("OM2_EXPECT_INPUT_FUSION_SIZE");
  (void)setenv("OM2_EXPECT_INPUT_FUSION_SIZE", "4096", 1);
  auto model_data_holder = LoadValidModelData();
  gert::Om2ModelExecutor executor;
  auto load_arg = MakeOm2LoadArg();
  load_arg.input_fusion_size = 4096U;
  EXPECT_EQ(executor.Load(model_data_holder.model_data, load_arg, 1U), SUCCESS);
}

TEST_F(Om2ModelExecutorUt, load_exposes_disabled_input_fusion_options_by_default) {
  EnvValueGuard fusion_guard("OM2_EXPECT_INPUT_FUSION_SIZE");
  (void)setenv("OM2_EXPECT_INPUT_FUSION_SIZE", "0", 1);
  auto model_data_holder = LoadValidModelData();
  gert::Om2ModelExecutor executor;
  auto load_arg = MakeOm2LoadArg();
  EXPECT_EQ(executor.Load(model_data_holder.model_data, load_arg, 1U), SUCCESS);
}

TEST_F(Om2ModelExecutorUt, ModelManagerForwardsLoadStreamToExistingLoader) {
  auto holder = LoadValidModelData();
  gert::GertModelData data;
  ASSERT_EQ(gert::DeserializeGertModelData(static_cast<const uint8_t *>(holder.model_data.model_data),
                                           holder.model_data.model_len, &data),
            SUCCESS);
  auto &manager = Om2ModelManager::GetInstance();
  const auto model_id = manager.GenModelId();
  int stream_token = 0;
  ASSERT_EQ(manager.LoadModel(model_id, data, MakeOm2LoadArg(), 123U, &stream_token), SUCCESS);
  EXPECT_EQ(manager.UnloadModel(model_id), SUCCESS);
}

TEST_F(Om2ModelExecutorUt, ExecuteGraph_FourArgumentLoadIgnoresStream) {
  auto holder = LoadValidModelData();
  gert::GertModelData data;
  ASSERT_EQ(gert::DeserializeGertModelData(static_cast<const uint8_t *>(holder.model_data.model_data),
                                           holder.model_data.model_len, &data),
            SUCCESS);
  gert::Om2ModelExecutor executor;
  int stream_token = 0;
  ASSERT_EQ(executor.Load(data, MakeOm2LoadArg(), 123U, &stream_token), SUCCESS);
  std::vector<gert::Tensor> input_tensors;
  std::vector<gert::Tensor> output_tensors;
  std::vector<gert::Tensor *> inputs;
  std::vector<gert::Tensor *> outputs;
  ConstructIoTensors(input_tensors, output_tensors, inputs, outputs);
  EXPECT_EQ(executor.Run(inputs, outputs, gert::Om2ModelRunArg{}), SUCCESS);
  gert::Om2ModelExecutor archive_executor;
  EXPECT_EQ(archive_executor.Load(holder.model_data, MakeOm2LoadArg(), 124U), SUCCESS);
}

TEST_F(Om2ModelExecutorUt, load_ok_with_zip_archive_writer_base_name_prefix) {
  PrepareOm2File();
  gert::GertBuffer model_buf;
  const std::string om2_mem_path = PathUtils::Join({test_work_dir_, "load_with_base_prefix.om2"});
  const std::string runtime_dir = PathUtils::Join({test_work_dir_, "fake_runtime"});
  const std::string so_path = PathUtils::Join({runtime_dir, "libg1_om2.so"});
  const std::string archive_constant_path = PathUtils::Join({test_work_dir_, "constant_0"});
  const std::string archive_constant_cfg_path = PathUtils::Join({test_work_dir_, "base_prefix_constants_config.json"});
  WriteTextFile(archive_constant_cfg_path, MakeConstantsConfigJson());

  gert::ZipArchiveWriter zip_writer(om2_mem_path);
  ASSERT_TRUE(zip_writer.IsMemFileOpened());
  const auto manifest = MakeManifestJson();
  const auto model_meta = MakeModelMetaJson();
  ASSERT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false));
  ASSERT_TRUE(zip_writer.WriteFile("data/model_0/runtime/libg1_om2.so", so_path, false));
  const auto op_attr = MakeEmptyOpAttrJson();
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/op_attr.json", op_attr.data(), op_attr.size(), false));
  ASSERT_TRUE(zip_writer.WriteFile("data/constants/constant_0", archive_constant_path, false));
  ASSERT_TRUE(zip_writer.WriteFile("data/model_0/constants_config.json", archive_constant_cfg_path, false));
  ASSERT_TRUE(zip_writer.SaveModelData(model_buf, false));
  ASSERT_NE(model_buf.data, nullptr);
  ASSERT_GT(model_buf.length, 0U);

  ModelDataHolder holder;
  holder.model_data.model_data = model_buf.data.get();
  holder.model_data.model_len = model_buf.length;
  holder.model_data.om_path = om2_mem_path;
  holder.shared_buffer = model_buf.data;

  gert::Om2ModelExecutor executor;
  const auto load_arg = MakeOm2LoadArg();
  EXPECT_EQ(executor.Load(holder.model_data, load_arg, 1U), SUCCESS);
}

// 假模型 SO 是独立编译单元，与 UT 不共享全局量，故回放 get_var_addr 所需的
// 变量描述只能经环境变量传递（该 fake 源码已大量使用 OM2_EXPECT_* 同一通道）。
void SetFakeVarNum(const int num) {
  (void)setenv("OM2_FAKE_VAR_NUM", std::to_string(num).c_str(), 1);
}

void SetFakeVarDesc(const int index, const std::string &var_key, const uint64_t size, const uint64_t logic_addr,
                    const uint64_t init_offset, const uint64_t init_size) {
  const std::string prefix = std::string("OM2_FAKE_VAR") + std::to_string(index) + "_";
  (void)setenv((prefix + "KEY").c_str(), var_key.c_str(), 1);
  (void)setenv((prefix + "SIZE").c_str(), std::to_string(size).c_str(), 1);
  (void)setenv((prefix + "LOGIC_ADDR").c_str(), std::to_string(logic_addr).c_str(), 1);
  (void)setenv((prefix + "INIT_OFFSET").c_str(), std::to_string(init_offset).c_str(), 1);
  (void)setenv((prefix + "INIT_SIZE").c_str(), std::to_string(init_size).c_str(), 1);
}

TEST_F(Om2ModelExecutorUt, load_passes_var_weight_block_to_model_so) {
  const std::vector<uint8_t> weight{1U, 2U, 3U, 4U};
  auto holder = MakeVariableArchiveModelData("weight_found", &weight);
  ASSERT_EQ(setenv("OM2_EXPECT_VAR0_MODE", "NON_NULL", 1), 0);
  SetFakeVarNum(1);
  SetFakeVarDesc(0, "var_00_0", 4U, 0U, 0U, 4U);
  VarInitDataRecordingAclRuntimeStub runtime_stub;
  AclRuntimeStubGuard runtime_stub_guard(&runtime_stub);
  gert::Om2ModelExecutor executor;
  ASSERT_EQ(executor.Load(holder.model_data, MakeOm2LoadArg(), 1001U), SUCCESS);
  // 执行器按 model_meta.var_weight_file_name 找到数据块并整块交给 SO，
  // SO 用编译期固化的偏移切片后交回容器做 H2D
  ASSERT_EQ(runtime_stub.memcpy_records.size(), 1U);
  EXPECT_EQ(runtime_stub.memcpy_records[0].dest_max, weight.size());
  EXPECT_EQ(runtime_stub.memcpy_records[0].data, weight);
  EXPECT_EQ(runtime_stub.memcpy_records[0].kind, ACL_MEMCPY_HOST_TO_DEVICE);
}

// model_meta 声明了数据块名但归档内无该条目：包已损坏，加载必须失败而非静默传空指针
TEST_F(Om2ModelExecutorUt, load_fails_when_declared_var_weight_missing) {
  auto holder = MakeVariableArchiveModelData("weight_missing", nullptr);
  ASSERT_EQ(setenv("OM2_EXPECT_VAR0_MODE", "NON_NULL", 1), 0);
  SetFakeVarNum(1);
  SetFakeVarDesc(0, "var_00_0", 4U, 0U, 0U, 4U);
  VarInitDataRecordingAclRuntimeStub runtime_stub;
  AclRuntimeStubGuard runtime_stub_guard(&runtime_stub);
  gert::Om2ModelExecutor executor;
  EXPECT_NE(executor.Load(holder.model_data, MakeOm2LoadArg(), 1003U), SUCCESS);
  EXPECT_TRUE(runtime_stub.memcpy_records.empty());
}

// 无初始数据块属正常情况：model_meta 不声明块名、归档内无条目，加载成功且不发生 H2D
TEST_F(Om2ModelExecutorUt, load_succeeds_without_var_weight_block) {
  auto holder = MakeVariableArchiveModelData("weight_absent", nullptr, false);
  ASSERT_EQ(setenv("OM2_EXPECT_VAR0_MODE", "NON_NULL", 1), 0);
  SetFakeVarNum(1);
  SetFakeVarDesc(0, "var_00_0", 4U, 0U, 0U, 0U);
  VarInitDataRecordingAclRuntimeStub runtime_stub;
  AclRuntimeStubGuard runtime_stub_guard(&runtime_stub);
  gert::Om2ModelExecutor executor;
  ASSERT_EQ(executor.Load(holder.model_data, MakeOm2LoadArg(), 1004U), SUCCESS);
  EXPECT_TRUE(runtime_stub.memcpy_records.empty());
}

TEST_F(Om2ModelExecutorUt, load_preserves_zero_copy_and_origin_input_dims_from_model_meta) {
  PrepareOm2File();
  gert::GertBuffer model_buf;
  const std::string om2_mem_path = PathUtils::Join({test_work_dir_, "load_with_zero_copy.om2"});
  const std::string runtime_dir = PathUtils::Join({test_work_dir_, "fake_runtime"});
  const std::string so_path = PathUtils::Join({runtime_dir, "libg1_om2.so"});

  gert::ZipArchiveWriter zip_writer(om2_mem_path);
  ASSERT_TRUE(zip_writer.IsMemFileOpened());
  const auto manifest = MakeManifestJson();
  const auto model_meta = MakeModelMetaJsonWithZeroCopySize();
  ASSERT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false));
  const auto op_attr = MakeEmptyOpAttrJson();
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/op_attr.json", op_attr.data(), op_attr.size(), false));
  const std::string constants_config = "{}";
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/constants_config.json", constants_config.data(),
                                    constants_config.size(), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/libg1_om2.so", so_path, false));
  ASSERT_TRUE(zip_writer.SaveModelData(model_buf, false));
  ASSERT_NE(model_buf.data, nullptr);
  ASSERT_GT(model_buf.length, 0U);

  ModelDataHolder holder;
  holder.model_data.model_data = model_buf.data.get();
  holder.model_data.model_len = model_buf.length;
  holder.model_data.om_path = om2_mem_path;
  holder.shared_buffer = model_buf.data;

  gert::Om2ModelExecutor executor;
  auto load_arg{MakeOm2LoadArg()};
  load_arg.reuse_zero_copy = true;
  std::vector<uint8_t> external_work(1024U, 0U);
  load_arg.work_ptr = external_work.data();
  load_arg.work_size = external_work.size();
  ASSERT_EQ(executor.Load(holder.model_data, load_arg, 1U), SUCCESS);

  const std::vector<gert::GertTensorDesc> *input_desc = nullptr;
  const std::vector<gert::GertTensorDesc> *output_desc = nullptr;
  ASSERT_EQ(executor.GetModelDescInfo(input_desc, output_desc, false), SUCCESS);
  ASSERT_NE(input_desc, nullptr);
  ASSERT_EQ(input_desc->size(), 2U);
  EXPECT_EQ((*input_desc)[0].shape, std::vector<int64_t>({1, 2, 3, 4}));
  EXPECT_EQ((*input_desc)[1].shape, std::vector<int64_t>({1, 1, 224, 224}));

  const std::vector<gert::GertTensorDesc> *input_desc_v2 = nullptr;
  const std::vector<gert::GertTensorDesc> *output_desc_v2 = nullptr;
  ASSERT_EQ(executor.GetModelDescInfo(input_desc_v2, output_desc_v2, true), SUCCESS);
  ASSERT_NE(input_desc_v2, nullptr);
  ASSERT_EQ(input_desc_v2->size(), 2U);
  EXPECT_EQ((*input_desc_v2)[0].shape, std::vector<int64_t>({1, 8, 3, 4}));
  EXPECT_EQ((*input_desc_v2)[1].shape, std::vector<int64_t>({1, 1, 448, 224}));

  const auto &origin_input_dims = executor.GetOriginInputDims();
  ASSERT_EQ(origin_input_dims.size(), 2U);
  EXPECT_EQ(origin_input_dims[0], std::vector<int64_t>({1, -1, 3, 4}));
  EXPECT_EQ(origin_input_dims[1], std::vector<int64_t>({1, 1, -1, 224}));
}

TEST_F(Om2ModelExecutorUt, load_uses_external_work_ptr_when_size_is_enough) {
  auto model_data_holder = LoadValidModelData();
  gert::Om2ModelExecutor executor;
  auto load_arg = MakeOm2LoadArg();
  std::vector<uint8_t> external_work(4096U, 0U);
  load_arg.work_ptr = external_work.data();
  load_arg.work_size = external_work.size();

  EnvValueGuard guard_mode("OM2_EXPECT_WORK_PTR_MODE");
  EnvValueGuard guard_value("OM2_EXPECT_WORK_PTR_VALUE");
  ASSERT_EQ(setenv("OM2_EXPECT_WORK_PTR_MODE", "EQUAL", 1), 0);
  const std::string expected_ptr = PtrToHexString(external_work.data());
  ASSERT_EQ(setenv("OM2_EXPECT_WORK_PTR_VALUE", expected_ptr.c_str(), 1), 0);

  EXPECT_EQ(executor.Load(model_data_holder.model_data, load_arg, 1U), SUCCESS);
}

TEST_F(Om2ModelExecutorUt, load_runtime_so_without_creating_workspace) {
  auto model_data_holder = LoadValidModelData();
  const std::string ascend_work_path = PathUtils::Join({test_work_dir_, "load_without_workspace"});
  const std::string workspace_root = PathUtils::Join({ascend_work_path, ".ascend_temp/.tmp_om2_workspace"});
  (void)PathUtils::RemoveDirectories(ascend_work_path);
  ASSERT_EQ(CreateDir(ascend_work_path), 0);

  EnvValueGuard ascend_work_path_guard("ASCEND_WORK_PATH");
  ASSERT_EQ(setenv("ASCEND_WORK_PATH", ascend_work_path.c_str(), 1), 0);

  gert::Om2ModelExecutor executor;
  auto load_arg = MakeOm2LoadArg();
  ASSERT_EQ(executor.Load(model_data_holder.model_data, load_arg, 1U), SUCCESS);
  EXPECT_NE(mmAccess2(workspace_root.c_str(), M_F_OK), EOK);
}
TEST_F(Om2ModelExecutorUt, load_calls_model_load_after_model_create) {
  auto model_data_holder = LoadValidModelData();
  gert::Om2ModelExecutor executor;
  auto load_arg = MakeOm2LoadArg();
  const auto trace_file = PathUtils::Join({test_work_dir_, "dump_call_trace.txt"});
  (void)std::remove(trace_file.c_str());
  ASSERT_EQ(setenv("OM2_CALL_TRACE", trace_file.c_str(), 1), 0);

  EXPECT_EQ(executor.Load(model_data_holder.model_data, load_arg, 1U), SUCCESS);

  EXPECT_EQ(ReadTraceFile(trace_file), std::vector<std::string>({"create"}));
}

TEST_F(Om2ModelExecutorUt, load_fallbacks_root_graph_name_to_model_name_when_meta_missing) {
  const std::string om2_file_path = PathUtils::Join({test_work_dir_, "missing_root_graph_name.om2"});
  gert::ZipArchiveWriter zip_writer(om2_file_path);
  ASSERT_TRUE(zip_writer.IsMemFileOpened());
  const auto manifest = MakeManifestJson();
  const auto model_meta = MakeModelMetaJson();
  ASSERT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false));
  ASSERT_TRUE(zip_writer.WriteFile("data/model_0/runtime/libg1_om2.so",
                                   PathUtils::Join({test_work_dir_, "fake_runtime", "libg1_om2.so"}), false));
  const auto op_attr = MakeEmptyOpAttrJson();
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/op_attr.json", op_attr.data(), op_attr.size(), false));
  const std::string constants_config = "{}";
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/constants_config.json", constants_config.data(),
                                    constants_config.size(), false));
  ASSERT_TRUE(zip_writer.SaveModelDataToFile());
  uint32_t model_buf_size = 0U;
  auto model_buf = GetBinDataFromFile(om2_file_path, model_buf_size);
  ASSERT_NE(model_buf, nullptr);
  ModelDataHolder holder;
  holder.model_data.model_data = model_buf.get();
  holder.model_data.model_len = model_buf_size;
  holder.model_data.om_path = om2_file_path;
  holder.buffer = std::move(model_buf);

  gert::Om2ModelExecutor executor;
  auto load_arg = MakeOm2LoadArg();
  EXPECT_EQ(executor.Load(holder.model_data, load_arg, 1U), SUCCESS);
}

TEST_F(Om2ModelExecutorUt, load_ok_when_input_shape_is_empty) {
  const std::string om2_file_path = PathUtils::Join({test_work_dir_, "empty_input_shape.om2"});
  gert::ZipArchiveWriter zip_writer(om2_file_path);
  ASSERT_TRUE(zip_writer.IsMemFileOpened());
  const auto manifest = MakeManifestJson();
  // 标量输入（shape 为空数组）应正常反序列化并加载
  const auto model_meta = MakeModelMetaJsonWithEmptyInputShape();
  ASSERT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false));
  const auto op_attr = MakeEmptyOpAttrJson();
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/op_attr.json", op_attr.data(), op_attr.size(), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/libg1_om2.so",
                             PathUtils::Join({test_work_dir_, "fake_runtime", "libg1_om2.so"}), false));
  const std::string constants_config = "{}";
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/constants_config.json", constants_config.data(),
                                    constants_config.size(), false));
  ASSERT_TRUE(zip_writer.SaveModelDataToFile());
  uint32_t model_buf_size = 0U;
  auto model_buf = GetBinDataFromFile(om2_file_path, model_buf_size);
  ASSERT_NE(model_buf, nullptr);
  ModelDataHolder holder;
  holder.model_data.model_data = model_buf.get();
  holder.model_data.model_len = model_buf_size;
  holder.model_data.om_path = om2_file_path;
  holder.buffer = std::move(model_buf);

  gert::Om2ModelExecutor executor;
  auto load_arg = MakeOm2LoadArg();
  EXPECT_EQ(executor.Load(holder.model_data, load_arg, 1U), SUCCESS);
}

TEST_F(Om2ModelExecutorUt, load_generates_session_id_when_session_id_unset) {
  auto model_data_holder = LoadValidModelData();
  auto load_arg = MakeOm2LoadArg();
  ge::Status error_code = SUCCESS;
  ASSERT_EQ(setenv("OM2_EXPECT_SESSION_ID", "ANY", 1), 0);
  auto executor = gert::LoadOm2ExecutorFromData(model_data_holder.model_data, load_arg, error_code);
  EXPECT_EQ(error_code, SUCCESS);
  ASSERT_NE(executor, nullptr);
}

TEST_F(Om2ModelExecutorUt, load_uses_provided_session_id_when_not_zero) {
  auto model_data_holder = LoadValidModelData();
  auto load_arg = MakeOm2LoadArg();
  gert::Om2SessionContext session_ctx;
  session_ctx.session_id = 9527U;
  load_arg.session_ctx = &session_ctx;
  ge::Status error_code = SUCCESS;
  ASSERT_EQ(setenv("OM2_EXPECT_SESSION_ID", "9527", 1), 0);
  auto executor = gert::LoadOm2ExecutorFromData(model_data_holder.model_data, load_arg, error_code);
  EXPECT_EQ(error_code, SUCCESS);
  ASSERT_NE(executor, nullptr);
}

TEST_F(Om2ModelExecutorUt, load_passes_model_id_and_instance_handle_to_create) {
  auto model_data_holder = LoadValidModelData();
  auto load_arg = MakeOm2LoadArg();
  ge::Status error_code = SUCCESS;
  const auto expected_model_id = std::to_string(kTestModelId);
  ASSERT_EQ(setenv("OM2_EXPECT_MODEL_ID", expected_model_id.c_str(), 1), 0);
  ASSERT_EQ(setenv("OM2_EXPECT_INSTANCE_HANDLE_MODE", "NON_NULL", 1), 0);
  auto executor = gert::LoadOm2ExecutorFromData(model_data_holder.model_data, load_arg, error_code);
  EXPECT_EQ(error_code, SUCCESS);
  ASSERT_NE(executor, nullptr);
  EXPECT_EQ(executor->GetModelId(), kTestModelId);
}

TEST_F(Om2ModelExecutorUt, load_host_internal_weights_passes_constants_without_device_allocation_or_h2d) {
  auto holder = LoadValidModelData();
  gert::GertModelData data;
  ASSERT_EQ(gert::DeserializeGertModelData(static_cast<const uint8_t *>(holder.model_data.model_data),
                                           holder.model_data.model_len, &data),
            SUCCESS);
  data.models[0]->execution_type = gert::GertModelExecutionType::kDynamic;
  auto &config = *data.models[0]->constants_config;
  config.internal_weight_size = 5U;
  ASSERT_EQ(config.consts.size(), 1U);
  config.consts[0]->placement = gert::GertModelDataConstPlacement::kHost;
  config.consts[0]->size = 2;
  data.constants->constants_data[0]->data = gert::GertMakeFileData("ab", 2U);
  data.constants->constants_data[0]->data_size = 2U;
  auto meta = std::make_unique<gert::GertModelDataConstMeta>();
  meta->type = gert::GertMakeStr("INTERNAL");
  meta->placement = gert::GertModelDataConstPlacement::kHost;
  meta->index = 1U;
  meta->size = 3;
  meta->file_name = gert::GertMakeStr("constant_2");
  config.consts.emplace_back(std::move(meta));
  auto file = std::make_unique<gert::GertModelDataFile>();
  file->file_name = gert::GertMakeStr("constant_2");
  file->data = gert::GertMakeFileData("xyz", 3U);
  file->data_size = 3U;
  data.constants->constants_data.emplace_back(std::move(file));
  EnvValueGuard expect_first("OM2_EXPECT_CONST0_MODE");
  ASSERT_EQ(setenv("OM2_EXPECT_CONST0_MODE", "NON_NULL", 1), 0);
  EnvValueGuard first_byte("OM2_EXPECT_CONST0_FIRST_BYTE");
  ASSERT_EQ(setenv("OM2_EXPECT_CONST0_FIRST_BYTE", "97", 1), 0);
  EnvValueGuard expect_second("OM2_EXPECT_CONST1_MODE");
  ASSERT_EQ(setenv("OM2_EXPECT_CONST1_MODE", "NON_NULL", 1), 0);
  EnvValueGuard second_byte("OM2_EXPECT_CONST1_FIRST_BYTE");
  ASSERT_EQ(setenv("OM2_EXPECT_CONST1_FIRST_BYTE", "120", 1), 0);
  HostWeightRecordingRuntimeStub runtime_stub;
  AclRuntimeStubGuard guard(&runtime_stub);
  gert::Om2ModelExecutor executor;
  ASSERT_EQ(executor.Load(data, MakeOm2LoadArg(), 123U), SUCCESS);
  EXPECT_EQ(runtime_stub.device_allocations, 0U);
  EXPECT_TRUE(runtime_stub.memcpy_records.empty());
}

TEST_F(Om2ModelExecutorUt, load_failed_when_device_id_is_not_set) {
  auto model_data_holder = LoadValidModelData();
  gert::Om2ModelExecutor executor;
  auto load_arg = MakeOm2LoadArg();
  load_arg.device_id = -1;
  EXPECT_NE(executor.Load(model_data_holder.model_data, load_arg, 1U), SUCCESS);
}

TEST_F(Om2ModelExecutorUt, load_ok_with_external_work_ptr_and_internal_weight_from_archive) {
  auto model_data_holder = LoadValidModelData();
  gert::Om2ModelExecutor executor;
  auto load_arg = MakeOm2LoadArg();
  load_arg.work_ptr = reinterpret_cast<void *>(0x12345);
  load_arg.work_size = 2048U;
  ASSERT_EQ(setenv("OM2_EXPECT_WORK_PTR_MODE", "EQUAL", 1), 0);
  ASSERT_EQ(setenv("OM2_EXPECT_WORK_PTR_VALUE", PtrToHexString(load_arg.work_ptr).c_str(), 1), 0);
  ASSERT_EQ(setenv("OM2_EXPECT_CONST0_MODE", "NON_NULL", 1), 0);
  ASSERT_EQ(setenv("OM2_EXPECT_CONST0_FIRST_BYTE", "1", 1), 0);
  EXPECT_EQ(executor.Load(model_data_holder.model_data, load_arg, 1U), SUCCESS);
}

TEST_F(Om2ModelExecutorUt, load_failed_when_external_work_size_is_insufficient) {
  auto model_data_holder = LoadValidModelData();
  gert::Om2ModelExecutor executor;
  auto load_arg = MakeOm2LoadArg();
  load_arg.work_ptr = reinterpret_cast<void *>(0x12345);
  load_arg.work_size = 1024U;
  EXPECT_EQ(executor.Load(model_data_holder.model_data, load_arg, 1U), ACL_ERROR_GE_PARAM_INVALID);
}

// 与 OM1 口径对齐：不配置 ACL_MDL_WORKSPACE_MEM_OPTIMIZE（reuse_zero_copy=false）时，
// 校验基准也固定为 work_size - zero_copy_size，无需全额 work_size
TEST_F(Om2ModelExecutorUt, load_ok_without_reuse_zero_copy_when_work_size_covers_deducted_size) {
  auto model_data_holder = LoadValidZeroCopyModelData();
  gert::Om2ModelExecutor executor;
  auto load_arg = MakeOm2LoadArg();
  load_arg.work_ptr = reinterpret_cast<void *>(0x12345);
  load_arg.work_size = 1024U;  // == work_size(2048) - zero_copy_size(1024)
  EXPECT_EQ(executor.Load(model_data_holder.model_data, load_arg, 1U), SUCCESS);
}

TEST_F(Om2ModelExecutorUt, load_failed_when_external_work_size_below_deducted_size) {
  auto model_data_holder = LoadValidZeroCopyModelData();
  gert::Om2ModelExecutor executor;
  auto load_arg = MakeOm2LoadArg();
  load_arg.work_ptr = reinterpret_cast<void *>(0x12345);
  load_arg.work_size = 1023U;  // < work_size(2048) - zero_copy_size(1024)
  EXPECT_EQ(executor.Load(model_data_holder.model_data, load_arg, 1U), ACL_ERROR_GE_PARAM_INVALID);
}

TEST_F(Om2ModelExecutorUt, load_ok_with_internal_work_ptr_and_external_device_weight) {
  auto model_data_holder = LoadValidModelData();
  gert::Om2ModelExecutor executor;
  std::vector<uint8_t> device_weight(16U, 0U);
  auto load_arg = MakeOm2LoadArg();
  load_arg.weight_ptr = device_weight.data();
  load_arg.weight_size = device_weight.size();
  ASSERT_EQ(setenv("OM2_EXPECT_WORK_PTR_MODE", "NULL", 1), 0);
  ASSERT_EQ(setenv("OM2_EXPECT_CONST0_MODE", "NON_NULL", 1), 0);
  ASSERT_EQ(setenv("OM2_EXPECT_CONST0_FIRST_BYTE", "1", 1), 0);
  ASSERT_EQ(setenv("OM2_EXPECT_CONST0_PTR_MODE", "EQUAL", 1), 0);
  ASSERT_EQ(setenv("OM2_EXPECT_CONST0_PTR_VALUE", PtrToHexString(load_arg.weight_ptr).c_str(), 1), 0);
  EXPECT_EQ(executor.Load(model_data_holder.model_data, load_arg, 1U), SUCCESS);
}

TEST_F(Om2ModelExecutorUt, load_failed_when_external_device_weight_size_too_small) {
  auto model_data_holder = LoadValidModelData();
  gert::Om2ModelExecutor executor;
  std::vector<uint8_t> device_weight(8U, 0U);
  auto load_arg = MakeOm2LoadArg();
  load_arg.weight_ptr = device_weight.data();
  load_arg.weight_size = device_weight.size();
  EXPECT_NE(executor.Load(model_data_holder.model_data, load_arg, 1U), SUCCESS);
}

TEST_F(Om2ModelExecutorUt, load_ok_with_individual_fileconst_from_file) {
  auto model_data_holder = LoadValidFileConstModelData();
  gert::Om2ModelExecutor executor;
  auto load_arg = MakeOm2LoadArg();
  ASSERT_EQ(setenv("OM2_EXPECT_CONST0_MODE", "NON_NULL", 1), 0);
  ASSERT_EQ(setenv("OM2_EXPECT_CONST0_FIRST_BYTE", "22", 1), 0);
  EXPECT_EQ(executor.Load(model_data_holder.model_data, load_arg, 1U), SUCCESS);
}

TEST_F(Om2ModelExecutorUt, load_ok_with_individual_fileconst_from_user_mem) {
  auto model_data_holder = LoadValidFileConstModelData();
  gert::Om2ModelExecutor executor;
  std::vector<uint8_t> user_mem{31U, 32U, 33U, 34U};
  auto load_arg = MakeOm2LoadArg();
  load_arg.file_constant_mems.push_back({"fc.bin", user_mem.data(), user_mem.size()});
  ASSERT_EQ(setenv("OM2_EXPECT_CONST0_MODE", "NON_NULL", 1), 0);
  ASSERT_EQ(setenv("OM2_EXPECT_CONST0_FIRST_BYTE", "32", 1), 0);
  EXPECT_EQ(executor.Load(model_data_holder.model_data, load_arg, 1U), SUCCESS);
}

TEST_F(Om2ModelExecutorUt, load_ok_with_combined_fileconst_from_file) {
  auto model_data_holder = LoadValidCombinedModelData();
  gert::Om2ModelExecutor executor;
  auto load_arg = MakeOm2LoadArg();
  ASSERT_EQ(setenv("OM2_EXPECT_CONST0_MODE", "NON_NULL", 1), 0);
  ASSERT_EQ(setenv("OM2_EXPECT_CONST0_FIRST_BYTE", "42", 1), 0);
  EXPECT_EQ(executor.Load(model_data_holder.model_data, load_arg, 1U), SUCCESS);
}

TEST_F(Om2ModelExecutorUt, load_ok_with_combined_fileconst_from_user_mem) {
  auto model_data_holder = LoadValidCombinedModelData();
  gert::Om2ModelExecutor executor;
  std::vector<uint8_t> user_mem{51U, 52U, 53U, 54U};
  auto load_arg = MakeOm2LoadArg();
  load_arg.file_constant_mems.push_back({"combined.bin", user_mem.data(), user_mem.size()});
  ASSERT_EQ(setenv("OM2_EXPECT_CONST0_MODE", "NON_NULL", 1), 0);
  ASSERT_EQ(setenv("OM2_EXPECT_CONST0_FIRST_BYTE", "52", 1), 0);
  EXPECT_EQ(executor.Load(model_data_holder.model_data, load_arg, 1U), SUCCESS);
}

TEST_F(Om2ModelExecutorUt, load_ok_with_mixed_consts_from_file) {
  auto model_data_holder = LoadValidMixedModelData();
  gert::Om2ModelExecutor executor;
  auto load_arg = MakeOm2LoadArg();
  ASSERT_EQ(setenv("OM2_EXPECT_CONST0_MODE", "NON_NULL", 1), 0);
  ASSERT_EQ(setenv("OM2_EXPECT_CONST0_FIRST_BYTE", "1", 1), 0);
  ASSERT_EQ(setenv("OM2_EXPECT_CONST1_MODE", "NON_NULL", 1), 0);
  ASSERT_EQ(setenv("OM2_EXPECT_CONST1_FIRST_BYTE", "62", 1), 0);
  ASSERT_EQ(setenv("OM2_EXPECT_CONST2_MODE", "NON_NULL", 1), 0);
  ASSERT_EQ(setenv("OM2_EXPECT_CONST2_FIRST_BYTE", "72", 1), 0);
  EXPECT_EQ(executor.Load(model_data_holder.model_data, load_arg, 1U), SUCCESS);
}

TEST_F(Om2ModelExecutorUt, load_ok_with_mixed_consts_and_external_resources) {
  auto model_data_holder = LoadValidMixedModelData();
  gert::Om2ModelExecutor executor;
  std::vector<uint8_t> device_weight(16U, 0U);
  std::vector<uint8_t> individual_mem{80U, 81U, 82U, 83U};
  std::vector<uint8_t> combined_mem{90U, 91U, 92U, 93U};
  auto load_arg = MakeOm2LoadArg();
  load_arg.work_ptr = reinterpret_cast<void *>(0x34567);
  load_arg.work_size = 2048U;
  load_arg.weight_ptr = device_weight.data();
  load_arg.weight_size = device_weight.size();
  load_arg.file_constant_mems.push_back({"mixed_fc.bin", individual_mem.data(), individual_mem.size()});
  load_arg.file_constant_mems.push_back({"mixed_combined.bin", combined_mem.data(), combined_mem.size()});
  ASSERT_EQ(setenv("OM2_EXPECT_WORK_PTR_MODE", "EQUAL", 1), 0);
  ASSERT_EQ(setenv("OM2_EXPECT_WORK_PTR_VALUE", PtrToHexString(load_arg.work_ptr).c_str(), 1), 0);
  ASSERT_EQ(setenv("OM2_EXPECT_CONST0_MODE", "NON_NULL", 1), 0);
  ASSERT_EQ(setenv("OM2_EXPECT_CONST0_FIRST_BYTE", "1", 1), 0);
  ASSERT_EQ(setenv("OM2_EXPECT_CONST0_PTR_MODE", "EQUAL", 1), 0);
  ASSERT_EQ(setenv("OM2_EXPECT_CONST0_PTR_VALUE", PtrToHexString(load_arg.weight_ptr).c_str(), 1), 0);
  ASSERT_EQ(setenv("OM2_EXPECT_CONST1_MODE", "NON_NULL", 1), 0);
  ASSERT_EQ(setenv("OM2_EXPECT_CONST1_FIRST_BYTE", "81", 1), 0);
  ASSERT_EQ(setenv("OM2_EXPECT_CONST2_MODE", "NON_NULL", 1), 0);
  ASSERT_EQ(setenv("OM2_EXPECT_CONST2_FIRST_BYTE", "91", 1), 0);
  EXPECT_EQ(executor.Load(model_data_holder.model_data, load_arg, 1U), SUCCESS);
}

TEST_F(Om2ModelExecutorUt, load_reuses_duplicate_individual_fileconst_in_same_load) {
  auto model_data_holder = LoadValidDuplicateIndividualModelData();
  gert::Om2ModelExecutor executor;
  auto load_arg = MakeOm2LoadArg();
  ASSERT_EQ(setenv("OM2_EXPECT_CONST1_MODE", "NON_NULL", 1), 0);
  ASSERT_EQ(setenv("OM2_EXPECT_CONST1_FIRST_BYTE", "102", 1), 0);
  ASSERT_EQ(setenv("OM2_EXPECT_CONST2_MODE", "NON_NULL", 1), 0);
  ASSERT_EQ(setenv("OM2_EXPECT_CONST2_FIRST_BYTE", "102", 1), 0);
  ASSERT_EQ(setenv("OM2_EXPECT_CONST1_CONST2_PTR_EQUAL", "1", 1), 0);
  EXPECT_EQ(executor.Load(model_data_holder.model_data, load_arg, 1U), SUCCESS);
}

TEST_F(Om2ModelExecutorUt, load_rejects_const_index_overflow) {
  auto model_data_holder = MakeConstantsArchiveModelData("overflow", MakeConstIndexOverflowConfigJson());
  gert::Om2ModelExecutor executor;
  auto load_arg = MakeOm2LoadArg();
  EXPECT_EQ(executor.Load(model_data_holder.model_data, load_arg, 1U), ACL_ERROR_GE_PARAM_INVALID);
}

TEST_F(Om2ModelExecutorUt, load_rejects_const_index_out_of_range) {
  auto model_data_holder = MakeConstantsArchiveModelData("out_of_range", MakeConstIndexOutOfRangeConfigJson());
  gert::Om2ModelExecutor executor;
  auto load_arg = MakeOm2LoadArg();
  EXPECT_EQ(executor.Load(model_data_holder.model_data, load_arg, 1U), ACL_ERROR_GE_PARAM_INVALID);
}

TEST_F(Om2ModelExecutorUt, load_rejects_duplicate_const_index) {
  auto model_data_holder = MakeConstantsArchiveModelData("duplicate_index", MakeDuplicateConstIndexConfigJson());
  gert::Om2ModelExecutor executor;
  auto load_arg = MakeOm2LoadArg();
  EXPECT_EQ(executor.Load(model_data_holder.model_data, load_arg, 1U), ACL_ERROR_GE_PARAM_INVALID);
}

TEST_F(Om2ModelExecutorUt, load_ok_with_dense_const_index) {
  auto model_data_holder = MakeConstantsArchiveModelData("dense", MakeDenseConstIndexConfigJson());
  gert::Om2ModelExecutor executor;
  auto load_arg = MakeOm2LoadArg();
  ASSERT_EQ(setenv("OM2_EXPECT_CONST0_MODE", "NON_NULL", 1), 0);
  ASSERT_EQ(setenv("OM2_EXPECT_CONST0_FIRST_BYTE", "1", 1), 0);
  ASSERT_EQ(setenv("OM2_EXPECT_CONST1_MODE", "NON_NULL", 1), 0);
  ASSERT_EQ(setenv("OM2_EXPECT_CONST1_FIRST_BYTE", "9", 1), 0);
  EXPECT_EQ(executor.Load(model_data_holder.model_data, load_arg, 1U), SUCCESS);
}

TEST_F(Om2ModelExecutorUt, load_rejects_negative_const_offset) {
  auto model_data_holder = MakeConstantsArchiveModelData("neg_offset", MakeNegativeConstOffsetConfigJson());
  gert::Om2ModelExecutor executor;
  auto load_arg = MakeOm2LoadArg();
  EXPECT_EQ(executor.Load(model_data_holder.model_data, load_arg, 1U), ge::PARAM_INVALID);
}

TEST_F(Om2ModelExecutorUt, load_rejects_negative_const_size) {
  auto model_data_holder = MakeConstantsArchiveModelData("neg_size", MakeNegativeConstSizeConfigJson());
  gert::Om2ModelExecutor executor;
  auto load_arg = MakeOm2LoadArg();
  EXPECT_EQ(executor.Load(model_data_holder.model_data, load_arg, 1U), ge::PARAM_INVALID);
}

TEST_F(Om2ModelExecutorUt, load_ok_with_boundary_internal_const_offset_size) {
  auto model_data_holder =
      MakeConstantsArchiveModelData("boundary_offset_size", MakeConstBoundaryOffsetSizeConfigJson());
  gert::Om2ModelExecutor executor;
  auto load_arg = MakeOm2LoadArg();
  ASSERT_EQ(setenv("OM2_EXPECT_CONST0_MODE", "NON_NULL", 1), 0);
  ASSERT_EQ(setenv("OM2_EXPECT_CONST0_FIRST_BYTE", "9", 1), 0);
  EXPECT_EQ(executor.Load(model_data_holder.model_data, load_arg, 1U), SUCCESS);
}

// 归档路径下 DeserializeWeight 已交叉校验 internal_weight_size 与 constant_0 字节数；
// 此处直接篡改已反序列化的 GertModelData，验证 executor 自身不信任元数据长度（纵深防御）。
TEST_F(Om2ModelExecutorUt, load_rejects_internal_weight_size_exceeding_actual_file_size) {
  auto holder = LoadValidModelData();
  gert::GertModelData data;
  ASSERT_EQ(gert::DeserializeGertModelData(static_cast<const uint8_t *>(holder.model_data.model_data),
                                           holder.model_data.model_len, &data),
            SUCCESS);
  ASSERT_EQ(data.models[0]->constants_config->internal_weight_size, 16U);
  ASSERT_NE(data.constants->constants_data[0], nullptr);
  ASSERT_EQ(data.constants->constants_data[0]->data_size, 16U);
  data.models[0]->constants_config->internal_weight_size = 1024U;
  gert::Om2ModelExecutor executor;
  EXPECT_EQ(executor.Load(data, MakeOm2LoadArg(), 1U), ge::PARAM_INVALID);
}

TEST_F(Om2ModelExecutorUt, load_rejects_null_const_meta_entry) {
  auto holder = LoadValidModelData();
  gert::GertModelData data;
  ASSERT_EQ(gert::DeserializeGertModelData(static_cast<const uint8_t *>(holder.model_data.model_data),
                                           holder.model_data.model_len, &data),
            SUCCESS);
  ASSERT_EQ(data.models[0]->constants_config->consts.size(), 1U);
  data.models[0]->constants_config->consts[0].reset();
  gert::Om2ModelExecutor executor;
  EXPECT_EQ(executor.Load(data, MakeOm2LoadArg(), 1U), ge::PARAM_INVALID);
}

TEST_F(Om2ModelExecutorUt, load_rejects_null_variables_container_when_var_weight_required) {
  auto holder = LoadValidModelData();
  gert::GertModelData data;
  ASSERT_EQ(gert::DeserializeGertModelData(static_cast<const uint8_t *>(holder.model_data.model_data),
                                           holder.model_data.model_len, &data),
            SUCCESS);
  data.models[0]->model_meta->var_weight_file_name = gert::GertMakeStr("var_weight_data_0");
  data.variables.reset();
  gert::Om2ModelExecutor executor;
  EXPECT_EQ(executor.Load(data, MakeOm2LoadArg(), 1U), ge::PARAM_INVALID);
}

TEST_F(Om2ModelExecutorUt, destructor_releases_custom_op_shared_lib_memfd) {
  auto holder = MakeCustomOpLibArchiveModelData();
  gert::GertModelData data;
  ASSERT_EQ(gert::DeserializeGertModelData(static_cast<const uint8_t *>(holder.model_data.model_data),
                                           holder.model_data.model_len, &data),
            SUCCESS);
  ASSERT_EQ(data.custom_ops->libraries.size(), 1U);
  const auto main_so_fd_before = CountMemFds("libg1_om2.so");
  const auto cust_so_fd_before = CountMemFds("libcust_op.so");
  {
    gert::Om2ModelExecutor executor;
    ASSERT_EQ(executor.Load(data, MakeOm2LoadArg(), 1U), SUCCESS);
    // 自定义算子 SO 与模型 SO 各通过一个 memfd 承载
    EXPECT_EQ(CountMemFds("libcust_op.so"), cust_so_fd_before + 1U);
    EXPECT_GE(CountMemFds("libg1_om2.so"), main_so_fd_before + 1U);
  }
  // 析构（Cleanup）后不得残留自定义算子 SO 与模型 SO 的 memfd
  EXPECT_EQ(CountMemFds("libcust_op.so"), cust_so_fd_before);
  EXPECT_EQ(CountMemFds("libg1_om2.so"), main_so_fd_before);
}

namespace {
std::string MakeSchModeTraceFile(const std::string &trace_file) {
  (void)std::remove(trace_file.c_str());
  return trace_file;
}

gert::Om2ModelLoadArg MakeSchModeLoadArg(const int32_t sch_mode) {
  auto load_arg = MakeOm2LoadArg();
  load_arg.sch_mode_configured = true;
  load_arg.sch_mode = sch_mode;
  return load_arg;
}
}  // namespace

TEST_F(Om2ModelExecutorUt, load_sch_mode_exclusive_full_sequence_and_injection) {
  // 显式 exclusive：BuildBegin → SetAttribute(schMode=1) → GertModelLoad（注入非空 RI，且与 executor 创建的 RI
  // 为同一对象）→ 卸载时先 GertModelUnload 后 Destroy。
  auto model_data_holder = LoadValidModelData();
  SchModeRecordingAclRuntimeStub runtime_stub;
  AclRuntimeStubGuard runtime_stub_guard(&runtime_stub);
  const auto trace_file = MakeSchModeTraceFile(PathUtils::Join({test_work_dir_, "sch_mode_exclusive_trace.txt"}));
  ASSERT_EQ(setenv("OM2_CALL_TRACE", trace_file.c_str(), 1), 0);
  ASSERT_EQ(setenv("OM2_EXPECT_EXTERNAL_RT_MODEL_MODE", "NON_NULL", 1), 0);
  const auto load_arg = MakeSchModeLoadArg(1);
  {
    gert::Om2ModelExecutor executor;
    EXPECT_EQ(executor.Load(model_data_holder.model_data, load_arg, 1U), SUCCESS);
  }
  EXPECT_EQ(ReadTraceFile(trace_file),
            std::vector<std::string>({"BuildBegin", "SetAttribute:schMode=1", "create", "external_rt_model=0x1",
                                      "BuildEnd", "unload", "Destroy"}));
}

TEST_F(Om2ModelExecutorUt, debug_unregister_and_free_before_rt_model_destroy) {
  class DestroyStub : public SchModeRecordingAclRuntimeStub, public RuntimeStub {
   public:
    DestroyStub() {
      RuntimeStub::Install(this);
    }
    ~DestroyStub() override {
      RuntimeStub::UnInstall(this);
      dump::DumpConfig::Instance().Reset();
    }
    rtError_t rtDebugRegister(rtModel_t, uint32_t, const void *addr, uint32_t *, uint32_t *) override {
      debug_addr = addr;
      return RT_ERROR_NONE;
    }
    rtError_t rtDebugUnRegister(rtModel_t) override {
      events.emplace_back("unregister");
      return RT_ERROR_NONE;
    }
    aclError aclmdlRIDestroy(aclmdlRI) override {
      events.emplace_back("destroy");
      return ACL_SUCCESS;
    }
    aclError aclrtFree(void *ptr) override {
      if ((ptr != nullptr) && (ptr == debug_addr)) {
        events.emplace_back("free");
      }
      return AclRuntimeStub::aclrtFree(ptr);
    }
    const void *debug_addr = nullptr;
    std::vector<std::string> events;
  } stub;
  AclRuntimeStubGuard guard(&stub);
  auto holder = LoadValidModelData();
  {
    gert::Om2ModelExecutor executor;
    ASSERT_EQ(executor.Load(holder.model_data, MakeSchModeLoadArg(1), 1U), SUCCESS);
    auto *manager = static_cast<dump::ModelDumpManager *>(executor.GetModelDumpManager());
    ASSERT_NE(manager, nullptr);
    dump::DumpConfig::Instance().SetOverflowDumpEnabled(true);
    dump::ModelDumpInfo model{};
    model.model_id = kTestModelId;
    model.rt_model_handle = reinterpret_cast<void *>(kFakeRtModelHandleValue);
    ASSERT_EQ(manager->SetModelDumpInfo(model), SUCCESS);
    ASSERT_NE(stub.debug_addr, nullptr);
  }
  EXPECT_EQ(stub.events, (std::vector<std::string>{"unregister", "free", "destroy"}));
}

TEST_F(Om2ModelExecutorUt, load_sch_mode_explicit_normal_still_creates_rt_model) {
  // 显式 normal（0）也必须创建外部 RI：是否走外部 RI 链路由"是否配置"决定，禁止以值推断。
  auto model_data_holder = LoadValidModelData();
  SchModeRecordingAclRuntimeStub runtime_stub;
  AclRuntimeStubGuard runtime_stub_guard(&runtime_stub);
  const auto trace_file = MakeSchModeTraceFile(PathUtils::Join({test_work_dir_, "sch_mode_normal_trace.txt"}));
  ASSERT_EQ(setenv("OM2_CALL_TRACE", trace_file.c_str(), 1), 0);
  ASSERT_EQ(setenv("OM2_EXPECT_EXTERNAL_RT_MODEL_MODE", "NON_NULL", 1), 0);
  const auto load_arg = MakeSchModeLoadArg(0);
  {
    gert::Om2ModelExecutor executor;
    EXPECT_EQ(executor.Load(model_data_holder.model_data, load_arg, 1U), SUCCESS);
  }
  EXPECT_EQ(ReadTraceFile(trace_file),
            std::vector<std::string>({"BuildBegin", "SetAttribute:schMode=0", "create", "external_rt_model=0x1",
                                      "BuildEnd", "unload", "Destroy"}));
}

TEST_F(Om2ModelExecutorUt, load_without_sch_mode_keeps_legacy_path) {
  // 未配置调度模式：不创建外部 RI、不调用 SetAttribute、不销毁 RI，模型 SO 收到空 external_rt_model
  auto model_data_holder = LoadValidModelData();
  SchModeRecordingAclRuntimeStub runtime_stub;
  AclRuntimeStubGuard runtime_stub_guard(&runtime_stub);
  const auto trace_file = MakeSchModeTraceFile(PathUtils::Join({test_work_dir_, "sch_mode_unconfigured_trace.txt"}));
  ASSERT_EQ(setenv("OM2_CALL_TRACE", trace_file.c_str(), 1), 0);
  ASSERT_EQ(setenv("OM2_EXPECT_EXTERNAL_RT_MODEL_MODE", "NULL", 1), 0);
  auto load_arg = MakeOm2LoadArg();
  {
    gert::Om2ModelExecutor executor;
    EXPECT_EQ(executor.Load(model_data_holder.model_data, load_arg, 1U), SUCCESS);
  }
  EXPECT_EQ(ReadTraceFile(trace_file), std::vector<std::string>({"create", "external_rt_model=0x0", "unload"}));
}

TEST_F(Om2ModelExecutorUt, load_sch_mode_dynamic_shape_does_not_run_schedule_mode_validation) {
  // 当前 OM2 仅支持静态图，动态 shape 校验作为遗留问题暂不处理。
  const std::string so_path = PathUtils::Join({test_work_dir_, "fake_runtime/libg1_om2.so"});
  const std::string om2_dynamic_path = PathUtils::Join({test_work_dir_, "sch_mode_dynamic_batch.om2"});
  gert::ZipArchiveWriter zip_writer(om2_dynamic_path);
  ASSERT_TRUE(zip_writer.IsMemFileOpened());
  const auto manifest = MakeManifestJson();
  const auto model_meta = MakeModelMetaJsonWithDynamicBatch();
  ASSERT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false));
  const auto op_attr = MakeEmptyOpAttrJson();
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/op_attr.json", op_attr.data(), op_attr.size(), false));
  const std::string constants_config = "{}";
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/constants_config.json", constants_config.data(),
                                    constants_config.size(), false));
  ASSERT_TRUE(zip_writer.WriteFile("data/model_0/runtime/libg1_om2.so", so_path, false));
  ASSERT_TRUE(zip_writer.SaveModelDataToFile());
  uint32_t model_buf_size = 0U;
  auto model_buf = GetBinDataFromFile(om2_dynamic_path, model_buf_size);
  ASSERT_NE(model_buf, nullptr);
  ModelDataHolder holder;
  holder.model_data.model_data = model_buf.get();
  holder.model_data.model_len = model_buf_size;
  holder.buffer = std::move(model_buf);

  SchModeRecordingAclRuntimeStub runtime_stub;
  AclRuntimeStubGuard runtime_stub_guard(&runtime_stub);
  const auto trace_file = MakeSchModeTraceFile(PathUtils::Join({test_work_dir_, "sch_mode_dynamic_trace.txt"}));
  ASSERT_EQ(setenv("OM2_CALL_TRACE", trace_file.c_str(), 1), 0);
  ASSERT_EQ(setenv("OM2_EXPECT_EXTERNAL_RT_MODEL_MODE", "NON_NULL", 1), 0);
  const auto load_arg = MakeSchModeLoadArg(1);
  {
    gert::Om2ModelExecutor executor;
    EXPECT_EQ(executor.Load(holder.model_data, load_arg, 1U), SUCCESS);
  }
  EXPECT_EQ(ReadTraceFile(trace_file),
            std::vector<std::string>({"BuildBegin", "SetAttribute:schMode=1", "create", "external_rt_model=0x1",
                                      "BuildEnd", "unload", "Destroy"}));
}

TEST_F(Om2ModelExecutorUt, load_sch_mode_build_end_fail_unloads_before_destroy) {
  auto model_data_holder = LoadValidModelData();
  SchModeRecordingAclRuntimeStub runtime_stub;
  runtime_stub.fail_build_end = true;
  AclRuntimeStubGuard runtime_stub_guard(&runtime_stub);
  const auto trace_file = MakeSchModeTraceFile(PathUtils::Join({test_work_dir_, "sch_mode_buildend_fail_trace.txt"}));
  ASSERT_EQ(setenv("OM2_CALL_TRACE", trace_file.c_str(), 1), 0);
  ASSERT_EQ(setenv("OM2_EXPECT_EXTERNAL_RT_MODEL_MODE", "NON_NULL", 1), 0);
  const auto load_arg = MakeSchModeLoadArg(1);
  {
    gert::Om2ModelExecutor executor;
    EXPECT_NE(executor.Load(model_data_holder.model_data, load_arg, 1U), SUCCESS);
  }
  EXPECT_EQ(ReadTraceFile(trace_file),
            std::vector<std::string>({"BuildBegin", "SetAttribute:schMode=1", "create", "external_rt_model=0x1",
                                      "BuildEnd:fail", "unload", "Destroy"}));
}

// SetAttribute 失败回滚用例（load_sch_mode_set_attribute_fail_destroys_rt_model_once）暂移除，
// 待 RTS 联调通过后恢复：断言 BuildBegin → SetAttribute 失败 → Destroy（恰好一次）且不调用模型 SO。

TEST_F(Om2ModelExecutorUt, load_sch_mode_build_begin_fail_skips_set_and_so) {
  // BuildBegin 失败：直接返回 RTS 错误码，不调用 SetAttribute、不调用模型 SO、无 RI 需要销毁
  auto model_data_holder = LoadValidModelData();
  SchModeRecordingAclRuntimeStub runtime_stub;
  runtime_stub.fail_build_begin = true;
  AclRuntimeStubGuard runtime_stub_guard(&runtime_stub);
  const auto trace_file = MakeSchModeTraceFile(PathUtils::Join({test_work_dir_, "sch_mode_buildbegin_fail_trace.txt"}));
  ASSERT_EQ(setenv("OM2_CALL_TRACE", trace_file.c_str(), 1), 0);
  const auto load_arg = MakeSchModeLoadArg(1);
  {
    gert::Om2ModelExecutor executor;
    EXPECT_NE(executor.Load(model_data_holder.model_data, load_arg, 1U), SUCCESS);
  }
  EXPECT_EQ(ReadTraceFile(trace_file), std::vector<std::string>({"BuildBegin:fail"}));
}

TEST_F(Om2ModelExecutorUt, run_before_load_failed) {
  gert::Om2ModelExecutor executor;
  std::vector<gert::Tensor> input_tensors;
  std::vector<gert::Tensor> output_tensors;
  std::vector<gert::Tensor *> inputs;
  std::vector<gert::Tensor *> outputs;
  ConstructIoTensors(input_tensors, output_tensors, inputs, outputs);
  EXPECT_NE(executor.Run(inputs, outputs, gert::Om2ModelRunArg{}), SUCCESS);
}

TEST_F(Om2ModelExecutorUt, run_ok_after_load) {
  auto model_data_holder = LoadValidModelData();
  gert::Om2ModelExecutor executor;
  auto load_arg = MakeOm2LoadArg();
  AclRuntimeStub::GetInstance()->ClearDeterministicConfigStub();
  ASSERT_EQ(executor.Load(model_data_holder.model_data, load_arg, 1U), SUCCESS);
  ExpectNoDeterministicWrites("Load");

  std::vector<gert::Tensor> input_tensors;
  std::vector<gert::Tensor> output_tensors;
  std::vector<gert::Tensor *> inputs;
  std::vector<gert::Tensor *> outputs;
  ConstructIoTensors(input_tensors, output_tensors, inputs, outputs);
  EXPECT_EQ(executor.Run(inputs, outputs, gert::Om2ModelRunArg{}), SUCCESS);
  ExpectNoDeterministicWrites("Run");
}

TEST_F(Om2ModelExecutorUt, run_async_before_load_failed) {
  gert::Om2ModelExecutor executor;
  std::vector<gert::Tensor> input_tensors;
  std::vector<gert::Tensor> output_tensors;
  std::vector<gert::Tensor *> inputs;
  std::vector<gert::Tensor *> outputs;
  ConstructIoTensors(input_tensors, output_tensors, inputs, outputs);
  EXPECT_NE(executor.RunAsync(nullptr, inputs, outputs, gert::Om2ModelRunArg{}), SUCCESS);
}

TEST_F(Om2ModelExecutorUt, run_async_ok_after_load) {
  auto model_data_holder = LoadValidModelData();
  gert::Om2ModelExecutor executor;
  auto load_arg = MakeOm2LoadArg();
  AclRuntimeStub::GetInstance()->ClearDeterministicConfigStub();
  ASSERT_EQ(executor.Load(model_data_holder.model_data, load_arg, 1U), SUCCESS);
  ExpectNoDeterministicWrites("Load");

  std::vector<gert::Tensor> input_tensors;
  std::vector<gert::Tensor> output_tensors;
  std::vector<gert::Tensor *> inputs;
  std::vector<gert::Tensor *> outputs;
  ConstructIoTensors(input_tensors, output_tensors, inputs, outputs);
  EXPECT_EQ(executor.RunAsync(nullptr, inputs, outputs, gert::Om2ModelRunArg{}), SUCCESS);
  ExpectNoDeterministicWrites("RunAsync");
}

TEST_F(Om2ModelExecutorUt, set_get_stream_priority_before_load_failed) {
  gert::Om2ModelExecutor executor;
  EXPECT_NE(executor.SetStreamPriority(3), SUCCESS);
  int32_t priority = -1;
  EXPECT_NE(executor.GetStreamPriority(&priority), SUCCESS);
}

TEST_F(Om2ModelExecutorUt, set_stream_priority_invalid_range_returns_param_invalid) {
  auto model_data_holder = LoadValidModelData();
  gert::Om2ModelExecutor executor;
  ASSERT_EQ(executor.Load(model_data_holder.model_data, MakeOm2LoadArg(), 1U), SUCCESS);
  // executor 侧 [0,7] 兜底校验，对齐 V1
  EXPECT_EQ(executor.SetStreamPriority(8), ge::PARAM_INVALID);
  EXPECT_EQ(executor.SetStreamPriority(-1), ge::PARAM_INVALID);
}

TEST_F(Om2ModelExecutorUt, set_get_stream_priority_ancient_so_no_symbols_returns_not_support) {
  // 默认 fake SO 无 GertModelGetStreamNum/GertModelGetStreamDesc 符号（极旧 SO），静默降级
  auto model_data_holder = LoadValidModelData();
  gert::Om2ModelExecutor executor;
  ASSERT_EQ(executor.Load(model_data_holder.model_data, MakeOm2LoadArg(), 1U), SUCCESS);
  EXPECT_EQ(executor.SetStreamPriority(3), ACL_ERROR_API_NOT_SUPPORT);
  int32_t priority = -1;
  EXPECT_EQ(executor.GetStreamPriority(&priority), ACL_ERROR_API_NOT_SUPPORT);
}

TEST_F(Om2ModelExecutorUt, set_get_stream_priority_old_so_desc_not_filled_returns_not_support) {
  // SO 导出两个符号但不回填 desc（旧版 SO 行为）：desc.stream_num 保持 0，静默降级
  auto model_data_holder = LoadStreamDescModelData();
  gert::Om2ModelExecutor executor;
  ASSERT_EQ(executor.Load(model_data_holder.model_data, MakeOm2LoadArg(), 1U), SUCCESS);
  EXPECT_EQ(executor.SetStreamPriority(3), ACL_ERROR_API_NOT_SUPPORT);
  int32_t priority = -1;
  EXPECT_EQ(executor.GetStreamPriority(&priority), ACL_ERROR_API_NOT_SUPPORT);
}

TEST_F(Om2ModelExecutorUt, set_and_get_stream_priority_with_new_so_ok) {
  // 新版 SO 回填 desc：Set 遍历全部流下发优先级，Get 从首条流读回
  auto model_data_holder = LoadStreamDescModelData();
  gert::Om2ModelExecutor executor;
  ASSERT_EQ(executor.Load(model_data_holder.model_data, MakeOm2LoadArg(), 1U), SUCCESS);
  setenv("OM2_FAKE_STREAM_DESC_MODE", "FILL", 1);
  auto stub = std::make_shared<RecordingStreamAttrStub>(ACL_SUCCESS, ACL_SUCCESS, 6);
  ge::AclRuntimeStub::SetInstance(stub);
  EXPECT_EQ(executor.SetStreamPriority(3), SUCCESS);
  ASSERT_EQ(stub->set_streams_.size(), 2U);  // fake SO 导出 2 条流
  EXPECT_EQ(stub->set_priorities_[0], 3);
  EXPECT_EQ(stub->set_priorities_[1], 3);
  int32_t priority = -1;
  EXPECT_EQ(executor.GetStreamPriority(&priority), SUCCESS);
  EXPECT_EQ(priority, 6);
}

TEST_F(Om2ModelExecutorUt, set_get_stream_priority_feature_not_support_tolerated) {
  // RTS 返回 FEATURE_NOT_SUPPORT：Set 告警容忍整体成功；Get 回退加载期优先级
  auto model_data_holder = LoadStreamDescModelData();
  gert::Om2ModelExecutor executor;
  auto load_arg = MakeOm2LoadArg();
  load_arg.priority = 2;
  ASSERT_EQ(executor.Load(model_data_holder.model_data, load_arg, 1U), SUCCESS);
  setenv("OM2_FAKE_STREAM_DESC_MODE", "FILL", 1);
  auto stub =
      std::make_shared<RecordingStreamAttrStub>(ACL_ERROR_RT_FEATURE_NOT_SUPPORT, ACL_ERROR_RT_FEATURE_NOT_SUPPORT, 0);
  ge::AclRuntimeStub::SetInstance(stub);
  EXPECT_EQ(executor.SetStreamPriority(5), SUCCESS);
  ASSERT_EQ(stub->set_streams_.size(), 1U);  // 首条流 NOT_SUPPORT 即短路，剩余流不再下发
  int32_t priority = -1;
  EXPECT_EQ(executor.GetStreamPriority(&priority), SUCCESS);
  EXPECT_EQ(priority, 2);  // 回退 load_priority（最近已知值）
}

TEST_F(Om2ModelExecutorUt, set_stream_priority_rt_failed_returns_failed) {
  // RTS 返回其他错误：立即失败，已设置的流不回滚
  auto model_data_holder = LoadStreamDescModelData();
  gert::Om2ModelExecutor executor;
  ASSERT_EQ(executor.Load(model_data_holder.model_data, MakeOm2LoadArg(), 1U), SUCCESS);
  setenv("OM2_FAKE_STREAM_DESC_MODE", "FILL", 1);
  auto stub = std::make_shared<RecordingStreamAttrStub>(ACL_ERROR_RT_INTERNAL_ERROR, ACL_SUCCESS, 0);
  ge::AclRuntimeStub::SetInstance(stub);
  EXPECT_EQ(executor.SetStreamPriority(5), ge::FAILED);
  ASSERT_EQ(stub->set_streams_.size(), 1U);  // 首条流失败即返回，不继续
}

TEST_F(Om2ModelExecutorUt, get_model_desc_info_ok) {
  auto model_data_holder = LoadValidModelData();
  gert::Om2ModelExecutor executor;
  auto load_arg = MakeOm2LoadArg();
  ASSERT_EQ(executor.Load(model_data_holder.model_data, load_arg, 1U), SUCCESS);

  const std::vector<gert::GertTensorDesc> *input_desc = nullptr;
  const std::vector<gert::GertTensorDesc> *output_desc = nullptr;
  EXPECT_EQ(executor.GetModelDescInfo(input_desc, output_desc, false), SUCCESS);
  ASSERT_NE(input_desc, nullptr);
  ASSERT_NE(output_desc, nullptr);
  ASSERT_EQ(input_desc->size(), 2U);
  ASSERT_EQ(output_desc->size(), 1U);
  EXPECT_EQ(std::string(gert::GertGetStr((*input_desc)[0].name)), "data1");
  EXPECT_EQ(std::string(gert::GertGetStr((*input_desc)[1].name)), "data2");
  EXPECT_EQ(std::string(gert::GertGetStr((*output_desc)[0].name)), "output_0_reshape1_0");

  const std::vector<gert::GertTensorDesc> *input_desc_v2 = nullptr;
  const std::vector<gert::GertTensorDesc> *output_desc_v2 = nullptr;
  EXPECT_EQ(executor.GetModelDescInfo(input_desc_v2, output_desc_v2, true), SUCCESS);
  ASSERT_NE(input_desc_v2, nullptr);
  ASSERT_NE(output_desc_v2, nullptr);
  EXPECT_EQ(input_desc_v2->size(), input_desc->size());
  EXPECT_EQ(output_desc_v2->size(), output_desc->size());
}

TEST_F(Om2ModelExecutorUt, get_model_attrs_ok) {
  auto model_data_holder = LoadValidModelData();
  gert::Om2ModelExecutor executor;
  auto load_arg = MakeOm2LoadArg();
  ASSERT_EQ(executor.Load(model_data_holder.model_data, load_arg, 1U), SUCCESS);

  std::vector<std::string> dynamic_output_shape;
  EXPECT_EQ(executor.GetModelAttrs(dynamic_output_shape), SUCCESS);
  EXPECT_TRUE(dynamic_output_shape.empty());
}

TEST_F(Om2ModelExecutorUt, get_dynamic_batch_info_ok) {
  auto model_data_holder = LoadValidModelData();
  gert::Om2ModelExecutor executor;
  auto load_arg = MakeOm2LoadArg();
  ASSERT_EQ(executor.Load(model_data_holder.model_data, load_arg, 1U), SUCCESS);

  std::vector<std::vector<int64_t>> dynamic_batch_info;
  int32_t dynamic_type = -1;
  EXPECT_EQ(executor.GetDynamicBatchInfo(dynamic_batch_info, dynamic_type), SUCCESS);
  EXPECT_TRUE(dynamic_batch_info.empty());
  EXPECT_EQ(dynamic_type, 0);
}

TEST_F(Om2ModelExecutorUt, get_user_designate_shape_order_ok) {
  auto model_data_holder = LoadValidModelData();
  gert::Om2ModelExecutor executor;
  auto load_arg = MakeOm2LoadArg();
  ASSERT_EQ(executor.Load(model_data_holder.model_data, load_arg, 1U), SUCCESS);

  std::vector<std::string> user_designate_shape_order;
  EXPECT_EQ(executor.GetUserDesignateShapeOrder(user_designate_shape_order), SUCCESS);
  EXPECT_TRUE(user_designate_shape_order.empty());
}

TEST_F(Om2ModelExecutorUt, IsOm2Model_Ok_FromDataMultiSceneTest) {
  // invalid model data
  bool is_support = false;
  EXPECT_EQ(gert::IsOm2Model(nullptr, 10, is_support), ACL_ERROR_GE_PARAM_INVALID);

  // data size is too small
  const uint8_t data[] = {0x50, 0x4B};
  is_support = false;
  EXPECT_EQ(gert::IsOm2Model(data, 2, is_support), ACL_ERROR_GE_EXEC_MODEL_DATA_SIZE_INVALID);

  // valid magic
  const uint8_t valid_data[] = {0x50, 0x4B, 0x03, 0x04};
  is_support = false;
  EXPECT_EQ(gert::IsOm2Model(valid_data, 4, is_support), SUCCESS);
  EXPECT_TRUE(is_support);

  // invalid magic
  constexpr uint8_t invalid_data[] = {0x00, 0x00, 0x00, 0x00};
  is_support = false;
  EXPECT_EQ(gert::IsOm2Model(invalid_data, 4, is_support), SUCCESS);
  EXPECT_FALSE(is_support);
}

TEST_F(Om2ModelExecutorUt, IsOm2Model_Ok_FromFileMultiScene) {
  // file is not exist
  bool is_support = false;
  EXPECT_EQ(gert::IsOm2Model("/non/existent/file.om2", is_support), ACL_ERROR_GE_EXEC_MODEL_PATH_INVALID);

  // file size too small
  const std::string test_file = PathUtils::Join({test_work_dir_, "small_file.om2"});
  WriteBinaryFile(test_file, {0x50, 0x4B});
  is_support = false;
  EXPECT_EQ(gert::IsOm2Model(test_file.c_str(), is_support), ACL_ERROR_GE_EXEC_MODEL_DATA_SIZE_INVALID);

  // valid_magic
  PrepareOm2File();
  is_support = false;
  EXPECT_EQ(gert::IsOm2Model(om2_file_path_.c_str(), is_support), SUCCESS);
  EXPECT_TRUE(is_support);

  // invalid_magic
  const std::string test_file_invalid = PathUtils::Join({test_work_dir_, "invalid_magic.om2"});
  WriteBinaryFile(test_file, {0x00, 0x00, 0x00, 0x00});

  is_support = false;
  EXPECT_EQ(gert::IsOm2Model(test_file.c_str(), is_support), SUCCESS);
  EXPECT_FALSE(is_support);
}

TEST_F(Om2ModelExecutorUt, get_mem_and_weight_size_from_file_ok) {
  PrepareOm2File();
  size_t work_size = 0U;
  size_t weight_size = 0U;
  EXPECT_EQ(gert::GetOm2MemAndWeightSize(om2_file_path_, work_size, weight_size), SUCCESS);
  EXPECT_EQ(work_size, 2048U);
  EXPECT_EQ(weight_size, 16U);
}

TEST_F(Om2ModelExecutorUt, get_mem_and_weight_size_external_only_with_zero_internal_weight_size_ok) {
  const std::string om2_file_path =
      PathUtils::Join({test_work_dir_, "external_only_with_zero_internal_weight_size.om2"});
  gert::ZipArchiveWriter zip_writer(om2_file_path);
  ASSERT_TRUE(zip_writer.IsMemFileOpened());
  const auto manifest = MakeManifestJson();
  const auto constants_config = MakeIndividualConstantsConfigJsonWithZeroInternalWeightSize();
  const auto model_meta = MakeModelMetaJson();
  ASSERT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/constants_config.json", constants_config.data(),
                                    constants_config.size(), false));
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false));
  const auto op_attr = MakeEmptyOpAttrJson();
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/op_attr.json", op_attr.data(), op_attr.size(), false));
  ASSERT_TRUE(zip_writer.SaveModelDataToFile());

  size_t work_size = 0U;
  size_t weight_size = 1024U;
  EXPECT_EQ(gert::GetOm2MemAndWeightSize(om2_file_path, work_size, weight_size), SUCCESS);
  EXPECT_EQ(work_size, 2048U);
  EXPECT_EQ(weight_size, 0U);
}

TEST_F(Om2ModelExecutorUt, get_mem_and_weight_size_from_mem_ok) {
  auto model_data_holder = LoadValidModelData();
  size_t work_size = 0U;
  size_t weight_size = 0U;
  EXPECT_EQ(gert::GetOm2MemAndWeightSize(model_data_holder.model_data.model_data,
                                         model_data_holder.model_data.model_len, work_size, weight_size),
            SUCCESS);
  EXPECT_EQ(work_size, 2048U);
  EXPECT_EQ(weight_size, 16U);
}

TEST_F(Om2ModelExecutorUt, get_workspace_size_from_file_default_ok) {
  PrepareOm2File();
  size_t work_size = 0U;
  size_t zero_copy_size = 1024U;
  EXPECT_EQ(gert::GetOm2WorkspaceSize(om2_file_path_, false, work_size, zero_copy_size), SUCCESS);
  EXPECT_EQ(work_size, 2048U);
  EXPECT_EQ(zero_copy_size, 0U);
}

TEST_F(Om2ModelExecutorUt, get_workspace_size_from_file_with_zero_copy_size_ok) {
  const std::string om2_file_path = PathUtils::Join({test_work_dir_, "workspace_zero_copy.om2"});
  gert::ZipArchiveWriter zip_writer(om2_file_path);
  ASSERT_TRUE(zip_writer.IsMemFileOpened());
  const auto manifest = MakeManifestJson();
  const auto model_meta = MakeModelMetaJsonWithZeroCopySize(512U);
  ASSERT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false));
  ASSERT_TRUE(zip_writer.SaveModelDataToFile());

  size_t work_size = 0U;
  size_t zero_copy_size = 0U;
  EXPECT_EQ(gert::GetOm2WorkspaceSize(om2_file_path, true, work_size, zero_copy_size), SUCCESS);
  EXPECT_EQ(work_size, 2048U);
  EXPECT_EQ(zero_copy_size, 512U);
}

TEST_F(Om2ModelExecutorUt, get_workspace_size_missing_zero_copy_size_ok) {
  const std::string om2_file_path = PathUtils::Join({test_work_dir_, "workspace_missing_zero_copy.om2"});
  gert::ZipArchiveWriter zip_writer(om2_file_path);
  ASSERT_TRUE(zip_writer.IsMemFileOpened());
  const auto manifest = MakeManifestJson();
  const auto model_meta = MakeModelMetaJsonWithoutZeroCopySize();
  ASSERT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false));
  ASSERT_TRUE(zip_writer.SaveModelDataToFile());

  size_t work_size = 0U;
  size_t zero_copy_size = 1024U;
  EXPECT_EQ(gert::GetOm2WorkspaceSize(om2_file_path, true, work_size, zero_copy_size), SUCCESS);
  EXPECT_EQ(work_size, 2048U);
  EXPECT_EQ(zero_copy_size, 0U);
}

TEST_F(Om2ModelExecutorUt, get_workspace_size_failed_when_zero_copy_size_overflows_work_size) {
  const std::string om2_file_path = PathUtils::Join({test_work_dir_, "workspace_zero_copy_overflow.om2"});
  gert::ZipArchiveWriter zip_writer(om2_file_path);
  ASSERT_TRUE(zip_writer.IsMemFileOpened());
  const auto manifest = MakeManifestJson();
  const auto model_meta = MakeModelMetaJsonWithZeroCopySize(4096U);
  ASSERT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false));
  ASSERT_TRUE(zip_writer.SaveModelDataToFile());

  size_t work_size = 0U;
  size_t zero_copy_size = 0U;
  EXPECT_EQ(gert::GetOm2WorkspaceSize(om2_file_path, true, work_size, zero_copy_size), ACL_ERROR_GE_PARAM_INVALID);
}

// 辅助函数：生成带属性的op_attr.json
static std::string MakeOpAttrJson() {
  return R"({"test_op":{"_datadump_original_op_names":{"type":"LIST_STRING","value":["original_op1","original_op2"]}}})";
}

// 辅助函数：生成无效的JSON
static std::string MakeInvalidOpAttrJson() {
  return "invalid json content";
}

// 辅助函数：生成多个算子属性的op_attr.json
static std::string MakeMultipleOpAttrJson() {
  return R"({"op1":{"_datadump_original_op_names":{"type":"LIST_STRING","value":["orig1","orig2"]},"_another_attr":{"type":"STRING","value":"test_value"}},"op2":{"_datadump_original_op_names":{"type":"LIST_STRING","value":["orig3"]}}})";
}

TEST_F(Om2ModelExecutorUt, GetOpAttr_ValidOpAttrJson_ReturnsParsedMap) {
  // slow_test_limit = 2000
  // so 编译耗时较大
  // 创建包含op_attr.json的OM2文件
  const std::string om2_with_attr = PathUtils::Join({test_work_dir_, "om2_with_op_attr.om2"});
  const std::string runtime_dir = PathUtils::Join({test_work_dir_, "fake_runtime_attr"});
  const std::string build_dir = PathUtils::Join({runtime_dir, "build"});
  const std::string so_path = PathUtils::Join({runtime_dir, "libg1_om2.so"});

  (void)PathUtils::RemoveDirectories(runtime_dir);
  ASSERT_EQ(CreateDir(runtime_dir), 0);
  WriteTextFile(PathUtils::Join({runtime_dir, "g1_interface.h"}), MakeInterfaceHeader());
  WriteTextFile(PathUtils::Join({runtime_dir, "g1_resources.cpp"}), MakeEmptyCpp("g1_interface.h"));
  WriteTextFile(PathUtils::Join({runtime_dir, "g1_kernel_reg.cpp"}), MakeEmptyCpp("g1_interface.h"));
  WriteTextFile(PathUtils::Join({runtime_dir, "g1_args_manager.cpp"}), MakeEmptyCpp("g1_interface.h"));
  WriteTextFile(PathUtils::Join({runtime_dir, "g1_load_and_run.cpp"}), MakeLoadAndRunCpp());
  WriteTextFile(PathUtils::Join({runtime_dir, "CMakeLists.txt"}), MakeCMakeLists());

  const std::string cmake_config_cmd = "cmake -S " + runtime_dir + " -B " + build_dir;
  const std::string cmake_build_cmd = "cmake --build " + build_dir + " -j1";
  RunCommandOrAssert(cmake_config_cmd);
  RunCommandOrAssert(cmake_build_cmd);
  ASSERT_EQ(mmAccess2(so_path.c_str(), M_F_OK), EOK);

  gert::ZipArchiveWriter zip_writer(om2_with_attr);
  ASSERT_TRUE(zip_writer.IsMemFileOpened());
  const auto manifest = MakeManifestJson();
  const auto model_meta = MakeModelMetaJson();
  const auto op_attr = MakeOpAttrJson();
  ASSERT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false));
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/op_attr.json", op_attr.data(), op_attr.size(), false));
  const std::string constants_config = "{}";
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/constants_config.json", constants_config.data(),
                                    constants_config.size(), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/CMakeLists.txt",
                             PathUtils::Join({runtime_dir, "CMakeLists.txt"}), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/g1_interface.h",
                             PathUtils::Join({runtime_dir, "g1_interface.h"}), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/g1_resources.cpp",
                             PathUtils::Join({runtime_dir, "g1_resources.cpp"}), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/g1_kernel_reg.cpp",
                             PathUtils::Join({runtime_dir, "g1_kernel_reg.cpp"}), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/g1_args_manager.cpp",
                             PathUtils::Join({runtime_dir, "g1_args_manager.cpp"}), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/g1_load_and_run.cpp",
                             PathUtils::Join({runtime_dir, "g1_load_and_run.cpp"}), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/libg1_om2.so", so_path, false));
  ASSERT_TRUE(zip_writer.SaveModelDataToFile());

  uint32_t model_buf_size = 0U;
  auto model_buf = GetBinDataFromFile(om2_with_attr, model_buf_size);
  ASSERT_NE(model_buf, nullptr);
  ASSERT_GT(model_buf_size, 0U);

  ModelDataHolder holder;
  holder.model_data.model_data = model_buf.get();
  holder.model_data.model_len = model_buf_size;
  holder.model_data.om_path = om2_with_attr;
  holder.buffer = std::move(model_buf);

  auto load_arg = MakeOm2LoadArg();
  ge::Status status;
  auto executor = gert::LoadOm2ExecutorFromData(holder.model_data, load_arg, status);
  ASSERT_EQ(status, SUCCESS);

  std::map<std::string, std::map<std::string, std::string>> op_attr_map;
  status = executor->GetOpAttr(op_attr_map);
  EXPECT_EQ(status, SUCCESS);

  // 验证map内容
  EXPECT_FALSE(op_attr_map.empty());
  EXPECT_TRUE(op_attr_map.find("test_op") != op_attr_map.end());
  EXPECT_TRUE(op_attr_map["test_op"].find("_datadump_original_op_names") != op_attr_map["test_op"].end());

  const std::string &value_str = op_attr_map["test_op"]["_datadump_original_op_names"];
  // value应该是[N]value格式，与OM1 DavinciModel::GetNodeAttr一致
  EXPECT_EQ(value_str, "[12]original_op1[12]original_op2");
}

TEST_F(Om2ModelExecutorUt, GetOpAttr_EmptyOpAttrJson_ReturnsEmptyMap) {
  // slow_test_limit = 2000
  // so 编译耗时较大
  // 创建包含空op_attr.json的OM2文件
  const std::string om2_empty_attr = PathUtils::Join({test_work_dir_, "om2_empty_op_attr.om2"});
  const std::string runtime_dir = PathUtils::Join({test_work_dir_, "fake_runtime_empty_attr"});
  const std::string build_dir = PathUtils::Join({runtime_dir, "build"});
  const std::string so_path = PathUtils::Join({runtime_dir, "libg1_om2.so"});

  (void)PathUtils::RemoveDirectories(runtime_dir);
  ASSERT_EQ(CreateDir(runtime_dir), 0);
  WriteTextFile(PathUtils::Join({runtime_dir, "g1_interface.h"}), MakeInterfaceHeader());
  WriteTextFile(PathUtils::Join({runtime_dir, "g1_resources.cpp"}), MakeEmptyCpp("g1_interface.h"));
  WriteTextFile(PathUtils::Join({runtime_dir, "g1_kernel_reg.cpp"}), MakeEmptyCpp("g1_interface.h"));
  WriteTextFile(PathUtils::Join({runtime_dir, "g1_args_manager.cpp"}), MakeEmptyCpp("g1_interface.h"));
  WriteTextFile(PathUtils::Join({runtime_dir, "g1_load_and_run.cpp"}), MakeLoadAndRunCpp());
  WriteTextFile(PathUtils::Join({runtime_dir, "CMakeLists.txt"}), MakeCMakeLists());

  const std::string cmake_config_cmd = "cmake -S " + runtime_dir + " -B " + build_dir;
  const std::string cmake_build_cmd = "cmake --build " + build_dir + " -j1";
  RunCommandOrAssert(cmake_config_cmd);
  RunCommandOrAssert(cmake_build_cmd);
  ASSERT_EQ(mmAccess2(so_path.c_str(), M_F_OK), EOK);

  gert::ZipArchiveWriter zip_writer(om2_empty_attr);
  ASSERT_TRUE(zip_writer.IsMemFileOpened());
  const auto manifest = MakeManifestJson();
  const auto model_meta = MakeModelMetaJson();
  const auto op_attr = MakeEmptyOpAttrJson();
  ASSERT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false));
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/op_attr.json", op_attr.data(), op_attr.size(), false));
  const std::string constants_config = "{}";
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/constants_config.json", constants_config.data(),
                                    constants_config.size(), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/CMakeLists.txt",
                             PathUtils::Join({runtime_dir, "CMakeLists.txt"}), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/g1_interface.h",
                             PathUtils::Join({runtime_dir, "g1_interface.h"}), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/g1_resources.cpp",
                             PathUtils::Join({runtime_dir, "g1_resources.cpp"}), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/g1_kernel_reg.cpp",
                             PathUtils::Join({runtime_dir, "g1_kernel_reg.cpp"}), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/g1_args_manager.cpp",
                             PathUtils::Join({runtime_dir, "g1_args_manager.cpp"}), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/g1_load_and_run.cpp",
                             PathUtils::Join({runtime_dir, "g1_load_and_run.cpp"}), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/libg1_om2.so", so_path, false));
  ASSERT_TRUE(zip_writer.SaveModelDataToFile());

  // 加载模型并验证GetOpAttr返回空map
  uint32_t model_buf_size = 0U;
  auto model_buf = GetBinDataFromFile(om2_empty_attr, model_buf_size);
  ASSERT_NE(model_buf, nullptr);
  ASSERT_GT(model_buf_size, 0U);

  ModelDataHolder holder;
  holder.model_data.model_data = model_buf.get();
  holder.model_data.model_len = model_buf_size;
  holder.model_data.om_path = om2_empty_attr;
  holder.buffer = std::move(model_buf);

  auto load_arg = MakeOm2LoadArg();
  ge::Status status;
  auto executor = gert::LoadOm2ExecutorFromData(holder.model_data, load_arg, status);
  ASSERT_EQ(status, SUCCESS);

  std::map<std::string, std::map<std::string, std::string>> op_attr_map;
  status = executor->GetOpAttr(op_attr_map);
  EXPECT_EQ(status, SUCCESS);
  EXPECT_TRUE(op_attr_map.empty());
}

TEST_F(Om2ModelExecutorUt, GetOpAttr_MissingOpAttrJson_ReturnsEmptyMap) {
  // 使用现有的om2_file_path_（不包含op_attr.json）
  PrepareOm2File();

  auto load_arg = MakeOm2LoadArg();
  ge::Status status;
  auto model_data_holder = LoadValidModelData();
  auto handle = gert::LoadOm2ExecutorFromData(model_data_holder.model_data, load_arg, status);
  ASSERT_EQ(status, SUCCESS);

  std::map<std::string, std::map<std::string, std::string>> op_attr_map;
  status = handle->GetOpAttr(op_attr_map);
  // 无op_attr.json时不报错，返回空map（fallback机制）
  EXPECT_EQ(status, SUCCESS);
  EXPECT_TRUE(op_attr_map.empty());
}

TEST_F(Om2ModelExecutorUt, GetOpAttr_InvalidOpAttrJson_ReturnsEmptyMap) {
  // slow_test_limit = 2000
  // so 编译耗时较大
  // 创建包含无效JSON的OM2文件
  const std::string om2_invalid_attr = PathUtils::Join({test_work_dir_, "om2_invalid_op_attr.om2"});
  const std::string runtime_dir = PathUtils::Join({test_work_dir_, "fake_runtime_invalid_attr"});
  const std::string build_dir = PathUtils::Join({runtime_dir, "build"});
  const std::string so_path = PathUtils::Join({runtime_dir, "libg1_om2.so"});

  (void)PathUtils::RemoveDirectories(runtime_dir);
  ASSERT_EQ(CreateDir(runtime_dir), 0);
  WriteTextFile(PathUtils::Join({runtime_dir, "g1_interface.h"}), MakeInterfaceHeader());
  WriteTextFile(PathUtils::Join({runtime_dir, "g1_resources.cpp"}), MakeEmptyCpp("g1_interface.h"));
  WriteTextFile(PathUtils::Join({runtime_dir, "g1_kernel_reg.cpp"}), MakeEmptyCpp("g1_interface.h"));
  WriteTextFile(PathUtils::Join({runtime_dir, "g1_args_manager.cpp"}), MakeEmptyCpp("g1_interface.h"));
  WriteTextFile(PathUtils::Join({runtime_dir, "g1_load_and_run.cpp"}), MakeLoadAndRunCpp());
  WriteTextFile(PathUtils::Join({runtime_dir, "CMakeLists.txt"}), MakeCMakeLists());

  const std::string cmake_config_cmd = "cmake -S " + runtime_dir + " -B " + build_dir;
  const std::string cmake_build_cmd = "cmake --build " + build_dir + " -j1";
  RunCommandOrAssert(cmake_config_cmd);
  RunCommandOrAssert(cmake_build_cmd);
  ASSERT_EQ(mmAccess2(so_path.c_str(), M_F_OK), EOK);

  gert::ZipArchiveWriter zip_writer(om2_invalid_attr);
  ASSERT_TRUE(zip_writer.IsMemFileOpened());
  const auto manifest = MakeManifestJson();
  const auto model_meta = MakeModelMetaJson();
  const auto op_attr = MakeInvalidOpAttrJson();
  ASSERT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false));
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/op_attr.json", op_attr.data(), op_attr.size(), false));
  const std::string constants_config = "{}";
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/constants_config.json", constants_config.data(),
                                    constants_config.size(), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/CMakeLists.txt",
                             PathUtils::Join({runtime_dir, "CMakeLists.txt"}), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/g1_interface.h",
                             PathUtils::Join({runtime_dir, "g1_interface.h"}), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/g1_resources.cpp",
                             PathUtils::Join({runtime_dir, "g1_resources.cpp"}), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/g1_kernel_reg.cpp",
                             PathUtils::Join({runtime_dir, "g1_kernel_reg.cpp"}), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/g1_args_manager.cpp",
                             PathUtils::Join({runtime_dir, "g1_args_manager.cpp"}), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/g1_load_and_run.cpp",
                             PathUtils::Join({runtime_dir, "g1_load_and_run.cpp"}), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/libg1_om2.so", so_path, false));
  ASSERT_TRUE(zip_writer.SaveModelDataToFile());

  // 加载模型，无效JSON时fallback到空map
  uint32_t model_buf_size = 0U;
  auto model_buf = GetBinDataFromFile(om2_invalid_attr, model_buf_size);
  ASSERT_NE(model_buf, nullptr);
  ASSERT_GT(model_buf_size, 0U);

  ModelDataHolder holder;
  holder.model_data.model_data = model_buf.get();
  holder.model_data.model_len = model_buf_size;
  holder.model_data.om_path = om2_invalid_attr;
  holder.buffer = std::move(model_buf);

  auto load_arg = MakeOm2LoadArg();
  ge::Status status;
  auto handle = gert::LoadOm2ExecutorFromData(holder.model_data, load_arg, status);
  ASSERT_EQ(status, SUCCESS);

  std::map<std::string, std::map<std::string, std::string>> op_attr_map;
  status = handle->GetOpAttr(op_attr_map);
  EXPECT_EQ(status, SUCCESS);
  EXPECT_TRUE(op_attr_map.empty());
}

TEST_F(Om2ModelExecutorUt, ParseOpAttrJsonToMapInternal_MultipleAttrs_ParsesAllAttrs) {
  // slow_test_limit = 2000
  // so 编译耗时较大
  // 创建包含多个算子多个属性的OM2文件
  const std::string om2_multi_attr = PathUtils::Join({test_work_dir_, "om2_multi_op_attr.om2"});
  const std::string runtime_dir = PathUtils::Join({test_work_dir_, "fake_runtime_multi_attr"});
  const std::string build_dir = PathUtils::Join({runtime_dir, "build"});
  const std::string so_path = PathUtils::Join({runtime_dir, "libg1_om2.so"});

  (void)PathUtils::RemoveDirectories(runtime_dir);
  ASSERT_EQ(CreateDir(runtime_dir), 0);
  WriteTextFile(PathUtils::Join({runtime_dir, "g1_interface.h"}), MakeInterfaceHeader());
  WriteTextFile(PathUtils::Join({runtime_dir, "g1_resources.cpp"}), MakeEmptyCpp("g1_interface.h"));
  WriteTextFile(PathUtils::Join({runtime_dir, "g1_kernel_reg.cpp"}), MakeEmptyCpp("g1_interface.h"));
  WriteTextFile(PathUtils::Join({runtime_dir, "g1_args_manager.cpp"}), MakeEmptyCpp("g1_interface.h"));
  WriteTextFile(PathUtils::Join({runtime_dir, "g1_load_and_run.cpp"}), MakeLoadAndRunCpp());
  WriteTextFile(PathUtils::Join({runtime_dir, "CMakeLists.txt"}), MakeCMakeLists());

  const std::string cmake_config_cmd = "cmake -S " + runtime_dir + " -B " + build_dir;
  const std::string cmake_build_cmd = "cmake --build " + build_dir + " -j1";
  RunCommandOrAssert(cmake_config_cmd);
  RunCommandOrAssert(cmake_build_cmd);
  ASSERT_EQ(mmAccess2(so_path.c_str(), M_F_OK), EOK);

  gert::ZipArchiveWriter zip_writer(om2_multi_attr);
  ASSERT_TRUE(zip_writer.IsMemFileOpened());
  const auto manifest = MakeManifestJson();
  const auto model_meta = MakeModelMetaJson();
  const auto op_attr = MakeMultipleOpAttrJson();
  ASSERT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false));
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/op_attr.json", op_attr.data(), op_attr.size(), false));
  const std::string constants_config = "{}";
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/constants_config.json", constants_config.data(),
                                    constants_config.size(), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/CMakeLists.txt",
                             PathUtils::Join({runtime_dir, "CMakeLists.txt"}), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/g1_interface.h",
                             PathUtils::Join({runtime_dir, "g1_interface.h"}), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/g1_resources.cpp",
                             PathUtils::Join({runtime_dir, "g1_resources.cpp"}), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/g1_kernel_reg.cpp",
                             PathUtils::Join({runtime_dir, "g1_kernel_reg.cpp"}), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/g1_args_manager.cpp",
                             PathUtils::Join({runtime_dir, "g1_args_manager.cpp"}), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/g1_load_and_run.cpp",
                             PathUtils::Join({runtime_dir, "g1_load_and_run.cpp"}), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/libg1_om2.so", so_path, false));
  ASSERT_TRUE(zip_writer.SaveModelDataToFile());

  // 加载模型并验证所有属性都被解析
  uint32_t model_buf_size = 0U;
  auto model_buf = GetBinDataFromFile(om2_multi_attr, model_buf_size);
  ASSERT_NE(model_buf, nullptr);
  ASSERT_GT(model_buf_size, 0U);

  ModelDataHolder holder;
  holder.model_data.model_data = model_buf.get();
  holder.model_data.model_len = model_buf_size;
  holder.model_data.om_path = om2_multi_attr;
  holder.buffer = std::move(model_buf);

  auto load_arg = MakeOm2LoadArg();
  ge::Status status;
  auto handle = gert::LoadOm2ExecutorFromData(holder.model_data, load_arg, status);
  ASSERT_EQ(status, SUCCESS);

  std::map<std::string, std::map<std::string, std::string>> op_attr_map;
  status = handle->GetOpAttr(op_attr_map);
  EXPECT_EQ(status, SUCCESS);

  // 验证包含2个算子
  EXPECT_EQ(op_attr_map.size(), 2U);
  EXPECT_TRUE(op_attr_map.find("op1") != op_attr_map.end());
  EXPECT_TRUE(op_attr_map.find("op2") != op_attr_map.end());

  // op1有2个属性
  EXPECT_EQ(op_attr_map["op1"].size(), 2U);
  EXPECT_TRUE(op_attr_map["op1"].find("_datadump_original_op_names") != op_attr_map["op1"].end());
  EXPECT_EQ(op_attr_map["op1"]["_datadump_original_op_names"], "[5]orig1[5]orig2");

  // op2有1个属性
  EXPECT_EQ(op_attr_map["op2"].size(), 1U);
  EXPECT_EQ(op_attr_map["op2"]["_datadump_original_op_names"], "[5]orig3");
}

TEST_F(Om2ModelExecutorUt, GetOpAttr_BeforeLoad_ReturnsError) {
  // 未加载模型前调用GetOpAttr应该返回错误
  auto executor = std::make_unique<gert::Om2ModelExecutor>();

  std::map<std::string, std::map<std::string, std::string>> op_attr_map;
  ge::Status status = executor->GetOpAttr(op_attr_map);
  // 未初始化，应该返回错误
  EXPECT_NE(status, SUCCESS);
  EXPECT_TRUE(op_attr_map.empty());
}

// ========== SetDynamicSize 和 GetCurrentShape 测试用例 ==========

TEST_F(Om2ModelExecutorUt, SetDynamicSize_BeforeLoad_ReturnsError) {
  auto executor = std::make_unique<gert::Om2ModelExecutor>();
  std::vector<uint64_t> batch_num = {1, 2, 4};
  int32_t dynamic_type = 1;  // DYNAMIC_BATCH

  ge::Status status = executor->SetDynamicSize(batch_num, dynamic_type);
  EXPECT_NE(status, SUCCESS);
}

TEST_F(Om2ModelExecutorUt, SetDynamicSize_TypeMismatch_ReturnsError) {
  auto model_data_holder = LoadValidModelData();
  gert::Om2ModelExecutor executor;
  auto load_arg = MakeOm2LoadArg();
  ASSERT_EQ(executor.Load(model_data_holder.model_data, load_arg, 1U), SUCCESS);

  // 静态模型 dynamic_type=0，尝试设置 DYNAMIC_BATCH=1 应该失败
  std::vector<uint64_t> batch_num = {1};
  int32_t dynamic_type = 1;  // DYNAMIC_BATCH

  ge::Status status = executor.SetDynamicSize(batch_num, dynamic_type);
  EXPECT_NE(status, SUCCESS);
}

TEST_F(Om2ModelExecutorUt, SetDynamicSize_InvalidGear_ReturnsError) {
  // 创建包含动态 batch 信息的模型
  const std::string so_path = PathUtils::Join({test_work_dir_, "fake_runtime/libg1_om2.so"});
  const std::string om2_dynamic_path = PathUtils::Join({test_work_dir_, "dynamic_batch.om2"});

  gert::ZipArchiveWriter zip_writer(om2_dynamic_path);
  ASSERT_TRUE(zip_writer.IsMemFileOpened());
  const auto manifest = MakeManifestJson();
  const auto model_meta = MakeModelMetaJsonWithDynamicBatch();
  ASSERT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false));
  const auto op_attr = MakeEmptyOpAttrJson();
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/op_attr.json", op_attr.data(), op_attr.size(), false));
  const std::string constants_config = "{}";
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/constants_config.json", constants_config.data(),
                                    constants_config.size(), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/libg1_om2.so", so_path, false));
  ASSERT_TRUE(zip_writer.SaveModelDataToFile());

  // 加载模型
  uint32_t model_buf_size = 0U;
  auto model_buf = GetBinDataFromFile(om2_dynamic_path, model_buf_size);
  ASSERT_NE(model_buf, nullptr);
  ASSERT_GT(model_buf_size, 0U);

  ModelData model_data{};
  model_data.model_data = model_buf.get();
  model_data.model_len = model_buf_size;

  gert::Om2ModelExecutor executor;
  auto load_arg = MakeOm2LoadArg();
  ASSERT_EQ(executor.Load(model_data, load_arg, 1U), SUCCESS);

  // 尝试设置不存在的档位（模型支持 1,2,4,8）
  std::vector<uint64_t> invalid_batch = {3};
  int32_t dynamic_type = 1;  // DYNAMIC_BATCH

  ge::Status status = executor.SetDynamicSize(invalid_batch, dynamic_type);
  EXPECT_NE(status, SUCCESS);
}

TEST_F(Om2ModelExecutorUt, SetDynamicSize_ValidGear_Success) {
  // 创建包含动态 batch 信息的模型
  const std::string so_path = PathUtils::Join({test_work_dir_, "fake_runtime/libg1_om2.so"});
  const std::string om2_dynamic_path = PathUtils::Join({test_work_dir_, "dynamic_batch_valid.om2"});

  gert::ZipArchiveWriter zip_writer(om2_dynamic_path);
  ASSERT_TRUE(zip_writer.IsMemFileOpened());
  const auto manifest = MakeManifestJson();
  const auto model_meta = MakeModelMetaJsonWithDynamicBatch();
  ASSERT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false));
  const auto op_attr = MakeEmptyOpAttrJson();
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/op_attr.json", op_attr.data(), op_attr.size(), false));
  const std::string constants_config = "{}";
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/constants_config.json", constants_config.data(),
                                    constants_config.size(), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/libg1_om2.so", so_path, false));
  ASSERT_TRUE(zip_writer.SaveModelDataToFile());

  uint32_t model_buf_size = 0U;
  auto model_buf = GetBinDataFromFile(om2_dynamic_path, model_buf_size);
  ASSERT_NE(model_buf, nullptr);
  ASSERT_GT(model_buf_size, 0U);

  ModelData model_data{};
  model_data.model_data = model_buf.get();
  model_data.model_len = model_buf_size;

  gert::Om2ModelExecutor executor;
  auto load_arg = MakeOm2LoadArg();
  ASSERT_EQ(executor.Load(model_data, load_arg, 1U), SUCCESS);

  // 设置有效档位 batch=4
  std::vector<uint64_t> batch_num = {4};
  int32_t dynamic_type = 1;  // DYNAMIC_BATCH

  ge::Status status = executor.SetDynamicSize(batch_num, dynamic_type);
  EXPECT_EQ(status, SUCCESS);

  // 验证 GetCurrentShape 返回正确的值
  std::vector<int64_t> current_shape;
  int32_t current_type = 0;
  status = executor.GetCurrentShape(current_shape, current_type);
  EXPECT_EQ(status, SUCCESS);
  EXPECT_EQ(current_shape.size(), 1U);
  EXPECT_EQ(current_shape[0], 4);
  EXPECT_EQ(current_type, dynamic_type);
}

TEST_F(Om2ModelExecutorUt, SetDynamicSize_DynamicHW_Success) {
  const std::string so_path = PathUtils::Join({test_work_dir_, "fake_runtime/libg1_om2.so"});
  const std::string om2_dynamic_path = PathUtils::Join({test_work_dir_, "dynamic_hw.om2"});

  gert::ZipArchiveWriter zip_writer(om2_dynamic_path);
  ASSERT_TRUE(zip_writer.IsMemFileOpened());
  const auto manifest = MakeManifestJson();
  const auto model_meta = MakeModelMetaJsonWithDynamicHW();
  ASSERT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false));
  const auto op_attr = MakeEmptyOpAttrJson();
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/op_attr.json", op_attr.data(), op_attr.size(), false));
  const std::string constants_config = "{}";
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/constants_config.json", constants_config.data(),
                                    constants_config.size(), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/libg1_om2.so", so_path, false));
  ASSERT_TRUE(zip_writer.SaveModelDataToFile());

  uint32_t model_buf_size = 0U;
  auto model_buf = GetBinDataFromFile(om2_dynamic_path, model_buf_size);
  ASSERT_NE(model_buf, nullptr);
  ASSERT_GT(model_buf_size, 0U);

  ModelData model_data{};
  model_data.model_data = model_buf.get();
  model_data.model_len = model_buf_size;

  gert::Om2ModelExecutor executor;
  auto load_arg = MakeOm2LoadArg();
  ASSERT_EQ(executor.Load(model_data, load_arg, 1U), SUCCESS);

  // 设置有效档位 H=448, W=448
  std::vector<uint64_t> hw_num = {448, 448};
  int32_t dynamic_type = 2;  // DYNAMIC_IMAGE

  ge::Status status = executor.SetDynamicSize(hw_num, dynamic_type);
  EXPECT_EQ(status, SUCCESS);

  std::vector<int64_t> current_shape;
  int32_t current_type = 0;
  status = executor.GetCurrentShape(current_shape, current_type);
  EXPECT_EQ(status, SUCCESS);
  EXPECT_EQ(current_shape.size(), 2U);
  EXPECT_EQ(current_shape[0], 448);
  EXPECT_EQ(current_shape[1], 448);
  EXPECT_EQ(current_type, dynamic_type);
}

TEST_F(Om2ModelExecutorUt, SetDynamicSize_DynamicDims_Success) {
  const std::string so_path = PathUtils::Join({test_work_dir_, "fake_runtime/libg1_om2.so"});
  const std::string om2_dynamic_path = PathUtils::Join({test_work_dir_, "dynamic_dims.om2"});

  gert::ZipArchiveWriter zip_writer(om2_dynamic_path);
  ASSERT_TRUE(zip_writer.IsMemFileOpened());
  const auto manifest = MakeManifestJson();
  const auto model_meta = MakeModelMetaJsonWithDynamicDims();
  ASSERT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false));
  const auto op_attr = MakeEmptyOpAttrJson();
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/op_attr.json", op_attr.data(), op_attr.size(), false));
  const std::string constants_config = "{}";
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/constants_config.json", constants_config.data(),
                                    constants_config.size(), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/libg1_om2.so", so_path, false));
  ASSERT_TRUE(zip_writer.SaveModelDataToFile());

  uint32_t model_buf_size = 0U;
  auto model_buf = GetBinDataFromFile(om2_dynamic_path, model_buf_size);
  ASSERT_NE(model_buf, nullptr);
  ASSERT_GT(model_buf_size, 0U);

  ModelData model_data{};
  model_data.model_data = model_buf.get();
  model_data.model_len = model_buf_size;

  gert::Om2ModelExecutor executor;
  auto load_arg = MakeOm2LoadArg();
  ASSERT_EQ(executor.Load(model_data, load_arg, 1U), SUCCESS);

  // 设置有效档位 [1, 256]
  std::vector<uint64_t> dims_num = {1, 256};
  int32_t dynamic_type = 3;  // DYNAMIC_DIMS

  ge::Status status = executor.SetDynamicSize(dims_num, dynamic_type);
  EXPECT_EQ(status, SUCCESS);

  std::vector<int64_t> current_shape;
  int32_t current_type = 0;
  status = executor.GetCurrentShape(current_shape, current_type);
  EXPECT_EQ(status, SUCCESS);
  EXPECT_EQ(current_shape.size(), 2U);
  EXPECT_EQ(current_shape[0], 1);
  EXPECT_EQ(current_shape[1], 256);
  EXPECT_EQ(current_type, dynamic_type);
}

TEST_F(Om2ModelExecutorUt, GetCurrentShape_BeforeSet_ReturnsFixed) {
  auto model_data_holder = LoadValidModelData();
  gert::Om2ModelExecutor executor;
  auto load_arg = MakeOm2LoadArg();
  ASSERT_EQ(executor.Load(model_data_holder.model_data, load_arg, 1U), SUCCESS);

  // 未调用 SetDynamicSize 时，GetCurrentShape 应该返回 FIXED 类型
  std::vector<int64_t> current_shape;
  int32_t current_type = -1;
  ge::Status status = executor.GetCurrentShape(current_shape, current_type);
  EXPECT_EQ(status, SUCCESS);
  EXPECT_TRUE(current_shape.empty());
  EXPECT_EQ(current_type, 0);  // FIXED = 0
}

TEST_F(Om2ModelExecutorUt, SetDynamicSize_EmptyBatchNum_ReturnsError) {
  // 创建包含动态 batch 信息的模型
  const std::string so_path = PathUtils::Join({test_work_dir_, "fake_runtime/libg1_om2.so"});
  const std::string om2_path = PathUtils::Join({test_work_dir_, "dynamic_batch_empty.om2"});

  gert::ZipArchiveWriter zip_writer(om2_path);
  ASSERT_TRUE(zip_writer.IsMemFileOpened());
  const auto manifest = MakeManifestJson();
  const auto model_meta = MakeModelMetaJsonWithDynamicBatch();
  ASSERT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false));
  const auto op_attr = MakeEmptyOpAttrJson();
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/op_attr.json", op_attr.data(), op_attr.size(), false));
  const std::string constants_config = "{}";
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/constants_config.json", constants_config.data(),
                                    constants_config.size(), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/libg1_om2.so", so_path, false));
  ASSERT_TRUE(zip_writer.SaveModelDataToFile());

  uint32_t model_buf_size = 0U;
  auto model_buf = GetBinDataFromFile(om2_path, model_buf_size);
  ASSERT_NE(model_buf, nullptr);
  ASSERT_GT(model_buf_size, 0U);

  ModelData model_data{};
  model_data.model_data = model_buf.get();
  model_data.model_len = model_buf_size;

  gert::Om2ModelExecutor executor;
  auto load_arg = MakeOm2LoadArg();
  ASSERT_EQ(executor.Load(model_data, load_arg, 1U), SUCCESS);

  // 空 batch_num 应该返回错误（type 匹配但无有效档位）
  std::vector<uint64_t> empty_batch;
  int32_t dynamic_type = 1;  // DYNAMIC_BATCH
  ge::Status status = executor.SetDynamicSize(empty_batch, dynamic_type);
  EXPECT_NE(status, SUCCESS);
}

// 辅助 lambda：创建并加载包含动态 batch 信息的模型
static bool LoadDynamicBatchModel(const std::string &test_work_dir, const std::string &om2_suffix,
                                  gert::Om2ModelExecutor &executor) {
  const std::string so_path = PathUtils::Join({test_work_dir, "fake_runtime/libg1_om2.so"});
  const std::string om2_path = PathUtils::Join({test_work_dir, "dynamic_batch_" + om2_suffix + ".om2"});

  gert::ZipArchiveWriter zip_writer(om2_path);
  if (!zip_writer.IsMemFileOpened()) return false;
  const auto manifest = MakeManifestJson();
  const auto model_meta = MakeModelMetaJsonWithDynamicBatch();
  if (!zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false)) return false;
  if (!zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false)) return false;
  const auto op_attr = MakeEmptyOpAttrJson();
  if (!zip_writer.WriteBytes("data/model_0/op_attr.json", op_attr.data(), op_attr.size(), false)) return false;
  const std::string constants_config = "{}";
  if (!zip_writer.WriteBytes("data/model_0/constants_config.json", constants_config.data(), constants_config.size(),
                             false))
    return false;
  if (!WriteFileToZip(zip_writer, "data/model_0/runtime/libg1_om2.so", so_path, false)) return false;
  if (!zip_writer.SaveModelDataToFile()) return false;

  uint32_t model_buf_size = 0U;
  auto model_buf = GetBinDataFromFile(om2_path, model_buf_size);
  if (!model_buf || model_buf_size == 0U) return false;

  ModelData model_data{};
  model_data.model_data = model_buf.get();
  model_data.model_len = model_buf_size;

  auto load_arg = MakeOm2LoadArg();
  return executor.Load(model_data, load_arg, 1U) == SUCCESS;
}

TEST_F(Om2ModelExecutorUt, SetDynamicSize_MultipleUpdates_UpdatesCorrectly) {
  gert::Om2ModelExecutor executor;
  ASSERT_TRUE(LoadDynamicBatchModel(test_work_dir_, "multi", executor));

  // 第一次设置 batch=1
  std::vector<uint64_t> batch1 = {1};
  int32_t dynamic_type = 1;  // DYNAMIC_BATCH
  ge::Status status = executor.SetDynamicSize(batch1, dynamic_type);
  EXPECT_EQ(status, SUCCESS);

  std::vector<int64_t> current_shape;
  int32_t current_type = -1;
  status = executor.GetCurrentShape(current_shape, current_type);
  EXPECT_EQ(status, SUCCESS);
  EXPECT_EQ(current_shape.size(), 1U);
  EXPECT_EQ(current_shape[0], 1);
  EXPECT_EQ(current_type, dynamic_type);

  // 第二次设置 batch=2
  std::vector<uint64_t> batch2 = {2};
  status = executor.SetDynamicSize(batch2, dynamic_type);
  EXPECT_EQ(status, SUCCESS);

  current_shape.clear();
  current_type = -1;
  status = executor.GetCurrentShape(current_shape, current_type);
  EXPECT_EQ(status, SUCCESS);
  EXPECT_EQ(current_shape.size(), 1U);
  EXPECT_EQ(current_shape[0], 2);
  EXPECT_EQ(current_type, dynamic_type);
}

TEST_F(Om2ModelExecutorUt, SetDynamicSize_AllValidGears_Success) {
  gert::Om2ModelExecutor executor;
  ASSERT_TRUE(LoadDynamicBatchModel(test_work_dir_, "all_gears", executor));

  // 测试所有有效档位 [1, 2, 4, 8]
  std::vector<std::vector<uint64_t>> valid_gears = {{1}, {2}, {4}, {8}};
  int32_t dynamic_type = 1;  // DYNAMIC_BATCH

  for (const auto &gear : valid_gears) {
    ge::Status status = executor.SetDynamicSize(gear, dynamic_type);
    EXPECT_EQ(status, SUCCESS) << "Failed for gear size " << gear[0];

    std::vector<int64_t> current_shape;
    int32_t current_type = -1;
    status = executor.GetCurrentShape(current_shape, current_type);
    EXPECT_EQ(status, SUCCESS);
    EXPECT_EQ(current_shape.size(), 1U);
    EXPECT_EQ(current_shape[0], static_cast<int64_t>(gear[0]));
    EXPECT_EQ(current_type, dynamic_type);
  }
}

TEST_F(Om2ModelExecutorUt, SetDynamicSize_InvalidGears_AllFail) {
  gert::Om2ModelExecutor executor;
  ASSERT_TRUE(LoadDynamicBatchModel(test_work_dir_, "invalid", executor));

  // 测试所有无效档位 [3, 5, 6, 7, 9, 10]
  std::vector<std::vector<uint64_t>> invalid_gears = {{3}, {5}, {6}, {7}, {9}, {10}};
  int32_t dynamic_type = 1;  // DYNAMIC_BATCH

  for (const auto &gear : invalid_gears) {
    ge::Status status = executor.SetDynamicSize(gear, dynamic_type);
    EXPECT_NE(status, SUCCESS) << "Should fail for invalid gear size " << gear[0];
  }
}

TEST_F(Om2ModelExecutorUt, SetDynamicSize_TypeMismatch_AllTypes) {
  gert::Om2ModelExecutor executor;
  ASSERT_TRUE(LoadDynamicBatchModel(test_work_dir_, "mismatch", executor));

  // 模型是 DYNAMIC_BATCH (type=1)，测试其他类型不匹配
  std::vector<uint64_t> batch = {1};

  // FIXED (type=0)
  ge::Status status = executor.SetDynamicSize(batch, 0);
  EXPECT_NE(status, SUCCESS);

  // DYNAMIC_IMAGE (type=2)
  status = executor.SetDynamicSize(batch, 2);
  EXPECT_NE(status, SUCCESS);

  // DYNAMIC_DIMS (type=3)
  status = executor.SetDynamicSize(batch, 3);
  EXPECT_NE(status, SUCCESS);
}

TEST_F(Om2ModelExecutorUt, GetCurrentShape_AfterFailedSet_ReturnsEmpty) {
  gert::Om2ModelExecutor executor;
  ASSERT_TRUE(LoadDynamicBatchModel(test_work_dir_, "fail_shape", executor));

  // 设置失败后，GetCurrentShape 应该仍然返回空
  std::vector<uint64_t> invalid_batch = {3};
  int32_t dynamic_type = 1;  // DYNAMIC_BATCH
  ge::Status status = executor.SetDynamicSize(invalid_batch, dynamic_type);
  EXPECT_NE(status, SUCCESS);

  std::vector<int64_t> current_shape;
  int32_t current_type = -1;
  status = executor.GetCurrentShape(current_shape, current_type);
  EXPECT_EQ(status, SUCCESS);
  EXPECT_TRUE(current_shape.empty());
  EXPECT_EQ(current_type, 0);  // FIXED = 0
}

// ============================================================================
// OM2 AIPP Method Tests
// ============================================================================

namespace {
constexpr const char *kAippModelMetaJson = R"({
    "inputs": [
        {
            "data_type": 0,
            "format": 0,
            "index": 0,
            "name": "data1",
            "shape": [1, 3, 224, 224],
            "shape_range": [],
            "shape_aclmdlGetInputDimsV2": [1, 3, 224, 224],
            "size": 0
        }
    ],
    "name": "g1",
    "outputs": [
        {
            "data_type": 0,
            "format": 2,
            "index": 0,
            "name": "output_0",
            "shape": [1, 1000],
            "shape_range": [],
            "shape_aclmdlGetInputDimsV2": [1, 1000],
            "size": 0
        }
    ],
    "work_size": 2048,
    "zero_copy_size": 0
})";

constexpr const char *kAippJsonSectionStatic = R"("aipp": {
    "aipp_infos": [
      {
        "index": 0,
        "aipp_type": 1,
        "aipp_data_index": 0,
        "aipp_mode": 1,
        "input_format": 2,
        "src_image_size_w": 640,
        "src_image_size_h": 480,
        "crop": 0,
        "load_start_pos_w": 0,
        "load_start_pos_h": 0,
        "crop_size_w": 0,
        "crop_size_h": 0,
        "resize": 0,
        "resize_output_w": 0,
        "resize_output_h": 0,
        "padding": 0,
        "left_padding_size": 0,
        "right_padding_size": 0,
        "top_padding_size": 0,
        "bottom_padding_size": 0,
        "csc_switch": 1,
        "rbuv_swap_switch": 0,
        "ax_swap_switch": 0,
        "single_line_mode": 0,
        "matrix_r0c0": 256,
        "matrix_r0c1": 0,
        "matrix_r0c2": 0,
        "matrix_r1c0": 0,
        "matrix_r1c1": 256,
        "matrix_r1c2": 0,
        "matrix_r2c0": 0,
        "matrix_r2c1": 0,
        "matrix_r2c2": 256,
        "output_bias_0": 16,
        "output_bias_1": 128,
        "output_bias_2": 128,
        "input_bias_0": 16,
        "input_bias_1": 128,
        "input_bias_2": 128,
        "mean_chn_0": 104,
        "mean_chn_1": 117,
        "mean_chn_2": 123,
        "mean_chn_3": 0,
        "min_chn_0": 0.0,
        "min_chn_1": 0.0,
        "min_chn_2": 0.0,
        "min_chn_3": 0.0,
        "var_reci_chn_0": 1.0,
        "var_reci_chn_1": 1.0,
        "var_reci_chn_2": 1.0,
        "var_reci_chn_3": 1.0,
        "support_rotation": 0,
        "related_input_rank": 0,
        "max_src_image_size": 8192,
        "orig_input_format": 0,
        "orig_input_data_type": 0,
        "orig_input_dim_num": 4,
        "aipp_inputs": ["0:0:tensor_0:100:3:1,3,224,224"],
        "aipp_outputs": ["0:0:tensor_0_out:200:3:1,3,224,224"]
      }
    ]
  })";

constexpr const char *kAippJsonSectionDynamic = R"("aipp": {
    "aipp_infos": [
      {
        "index": 0,
        "aipp_type": 2,
        "aipp_data_index": 0,
        "aipp_mode": 1,
        "input_format": 2,
        "src_image_size_w": 640,
        "src_image_size_h": 480,
        "crop": 0,
        "load_start_pos_w": 0,
        "load_start_pos_h": 0,
        "crop_size_w": 0,
        "crop_size_h": 0,
        "resize": 0,
        "resize_output_w": 0,
        "resize_output_h": 0,
        "padding": 0,
        "left_padding_size": 0,
        "right_padding_size": 0,
        "top_padding_size": 0,
        "bottom_padding_size": 0,
        "csc_switch": 1,
        "rbuv_swap_switch": 0,
        "ax_swap_switch": 0,
        "single_line_mode": 0,
        "matrix_r0c0": 256,
        "matrix_r0c1": 0,
        "matrix_r0c2": 0,
        "matrix_r1c0": 0,
        "matrix_r1c1": 256,
        "matrix_r1c2": 0,
        "matrix_r2c0": 0,
        "matrix_r2c1": 0,
        "matrix_r2c2": 256,
        "output_bias_0": 16,
        "output_bias_1": 128,
        "output_bias_2": 128,
        "input_bias_0": 16,
        "input_bias_1": 128,
        "input_bias_2": 128,
        "mean_chn_0": 104,
        "mean_chn_1": 117,
        "mean_chn_2": 123,
        "mean_chn_3": 0,
        "min_chn_0": 0.0,
        "min_chn_1": 0.0,
        "min_chn_2": 0.0,
        "min_chn_3": 0.0,
        "var_reci_chn_0": 1.0,
        "var_reci_chn_1": 1.0,
        "var_reci_chn_2": 1.0,
        "var_reci_chn_3": 1.0,
        "support_rotation": 0,
        "related_input_rank": 0,
        "max_src_image_size": 8192,
        "orig_input_format": 0,
        "orig_input_data_type": 0,
        "orig_input_dim_num": 4,
        "aipp_inputs": ["0:0:tensor_0:100:3:1,3,224,224"],
        "aipp_outputs": ["0:0:tensor_0_out:200:3:1,3,224,224"]
      }
    ]
  })";

constexpr const char *kAippJsonSectionDynamicConf = R"("aipp": {
    "aipp_infos": [
      {
        "index": 0,
        "aipp_type": 3,
        "aipp_data_index": 0,
        "aipp_mode": 1,
        "input_format": 2,
        "src_image_size_w": 640,
        "src_image_size_h": 480,
        "crop": 0,
        "load_start_pos_w": 0,
        "load_start_pos_h": 0,
        "crop_size_w": 0,
        "crop_size_h": 0,
        "resize": 0,
        "resize_output_w": 0,
        "resize_output_h": 0,
        "padding": 0,
        "left_padding_size": 0,
        "right_padding_size": 0,
        "top_padding_size": 0,
        "bottom_padding_size": 0,
        "csc_switch": 1,
        "rbuv_swap_switch": 0,
        "ax_swap_switch": 0,
        "single_line_mode": 0,
        "matrix_r0c0": 256,
        "matrix_r0c1": 0,
        "matrix_r0c2": 0,
        "matrix_r1c0": 0,
        "matrix_r1c1": 256,
        "matrix_r1c2": 0,
        "matrix_r2c0": 0,
        "matrix_r2c1": 0,
        "matrix_r2c2": 256,
        "output_bias_0": 16,
        "output_bias_1": 128,
        "output_bias_2": 128,
        "input_bias_0": 16,
        "input_bias_1": 128,
        "input_bias_2": 128,
        "mean_chn_0": 104,
        "mean_chn_1": 117,
        "mean_chn_2": 123,
        "mean_chn_3": 0,
        "min_chn_0": 0.0,
        "min_chn_1": 0.0,
        "min_chn_2": 0.0,
        "min_chn_3": 0.0,
        "var_reci_chn_0": 1.0,
        "var_reci_chn_1": 1.0,
        "var_reci_chn_2": 1.0,
        "var_reci_chn_3": 1.0,
        "support_rotation": 0,
        "related_input_rank": 0,
        "max_src_image_size": 8192,
        "orig_input_format": 0,
        "orig_input_data_type": 0,
        "orig_input_dim_num": 4,
        "aipp_inputs": ["0:0:tensor_0:100:3:1,3,224,224"],
        "aipp_outputs": ["0:0:tensor_0_out:200:3:1,3,224,224"]
      }
    ]
  })";

std::string MakeAippJsonSection(const bool is_dynamic, const int32_t aipp_type) {
  // 根据 aipp_type 选择预构建的 JSON，避免运行时字符串拼接触发 clang-tidy
  if (is_dynamic && aipp_type == 2) {
    return kAippJsonSectionDynamic;
  }
  if (aipp_type == 3) {
    return kAippJsonSectionDynamicConf;
  }
  return kAippJsonSectionStatic;
}

std::string MakeModelMetaJsonWithAipp(const bool is_dynamic, const int32_t aipp_type) {
  std::string base_json = kAippModelMetaJson;
  // 找到最后一个 '}'（即 JSON 根对象的闭合括号）并移除它
  const size_t last_brace = base_json.rfind('}');
  if (last_brace == std::string::npos) {
    return base_json;
  }
  // 移除根对象闭合括号，追加 aipp 字段和新闭合括号
  std::string json_without_root = base_json.substr(0, last_brace);
  std::string result = json_without_root + ",\n  " + MakeAippJsonSection(is_dynamic, aipp_type) + "\n}";
  return result;
}

static bool LoadAippModel(const std::string &test_work_dir, const bool is_dynamic, const int32_t aipp_type,
                          gert::Om2ModelExecutor &executor) {
  const std::string so_path = PathUtils::Join({test_work_dir, "fake_runtime/libg1_om2.so"});
  const std::string om2_suffix =
      std::string("aipp_") + (is_dynamic ? "dynamic_" : "static_") + std::to_string(aipp_type);
  const std::string om2_path = PathUtils::Join({test_work_dir, om2_suffix + ".om2"});

  gert::ZipArchiveWriter zip_writer(om2_path);
  if (!zip_writer.IsMemFileOpened()) {
    return false;
  }
  const auto manifest = MakeManifestJson();
  const auto model_meta = MakeModelMetaJsonWithAipp(is_dynamic, aipp_type);
  if (!zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false)) {
    return false;
  }
  if (!zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false)) {
    return false;
  }
  const auto op_attr = MakeEmptyOpAttrJson();
  if (!zip_writer.WriteBytes("data/model_0/op_attr.json", op_attr.data(), op_attr.size(), false)) {
    return false;
  }
  const std::string constants_config = "{}";
  if (!zip_writer.WriteBytes("data/model_0/constants_config.json", constants_config.data(), constants_config.size(),
                             false)) {
    return false;
  }
  if (!WriteFileToZip(zip_writer, "data/model_0/runtime/libg1_om2.so", so_path, false)) {
    return false;
  }
  if (!zip_writer.SaveModelDataToFile()) {
    return false;
  }

  uint32_t model_buf_size = 0U;
  auto model_buf = GetBinDataFromFile(om2_path, model_buf_size);
  if (!model_buf || model_buf_size == 0U) {
    return false;
  }

  ModelData model_data{};
  model_data.model_data = model_buf.get();
  model_data.model_len = model_buf_size;

  auto load_arg = MakeOm2LoadArg();
  return executor.Load(model_data, load_arg, 1U) == SUCCESS;
}

}  // namespace

TEST_F(Om2ModelExecutorUt, GetAippInfo_NoAipp_ReturnsNotExist) {
  gert::Om2ModelExecutor executor;
  ASSERT_TRUE(LoadDynamicBatchModel(test_work_dir_, "no_aipp", executor));

  ge::AippConfigInfo aipp_info{};
  const auto status = executor.GetAippInfo(0U, aipp_info);
  EXPECT_EQ(status, ACL_ERROR_GE_AIPP_NOT_EXIST);
}

TEST_F(Om2ModelExecutorUt, GetAippInfo_IndexOutOfRange_ReturnsNotExist) {
  gert::Om2ModelExecutor executor;
  // 模型有 1 个 AIPP 条目在 index 0，查询 index 5
  ASSERT_TRUE(LoadAippModel(test_work_dir_, false, 1, executor));

  ge::AippConfigInfo aipp_info{};
  const auto status = executor.GetAippInfo(5U, aipp_info);
  EXPECT_EQ(status, ACL_ERROR_GE_AIPP_NOT_EXIST);
}

TEST_F(Om2ModelExecutorUt, GetAippInfo_StaticAipp_ReturnsCorrectConfig) {
  gert::Om2ModelExecutor executor;
  ASSERT_TRUE(LoadAippModel(test_work_dir_, false, 1, executor));

  ge::AippConfigInfo aipp_info{};
  const auto status = executor.GetAippInfo(0U, aipp_info);
  EXPECT_EQ(status, SUCCESS);
  EXPECT_EQ(aipp_info.input_format, 2);
  EXPECT_EQ(aipp_info.src_image_size_w, 640);
  EXPECT_EQ(aipp_info.src_image_size_h, 480);
  EXPECT_EQ(aipp_info.csc_switch, 1);
  EXPECT_EQ(aipp_info.max_src_image_size, 8192U);
}

TEST_F(Om2ModelExecutorUt, GetAippInfo_DynamicAipp_ReturnsCorrectConfig) {
  gert::Om2ModelExecutor executor;
  ASSERT_TRUE(LoadAippModel(test_work_dir_, true, 2, executor));

  ge::AippConfigInfo aipp_info{};
  const auto status = executor.GetAippInfo(0U, aipp_info);
  EXPECT_EQ(status, SUCCESS);
  EXPECT_EQ(aipp_info.input_format, 2);
  EXPECT_EQ(aipp_info.src_image_size_w, 640);
  EXPECT_EQ(aipp_info.src_image_size_h, 480);
}

TEST_F(Om2ModelExecutorUt, GetAippType_NoAipp_ReturnsDataWithoutAipp) {
  gert::Om2ModelExecutor executor;
  ASSERT_TRUE(LoadDynamicBatchModel(test_work_dir_, "a_type_noaip", executor));

  ge::InputAippType aipp_type = ge::DYNAMIC_AIPP_NODE;
  size_t aipp_data_index = 999U;
  const auto status = executor.GetAippType(0U, aipp_type, aipp_data_index);
  EXPECT_EQ(status, SUCCESS);
  EXPECT_EQ(aipp_type, ge::DATA_WITHOUT_AIPP);
  EXPECT_EQ(aipp_data_index, 0xFFFFFFFFU);
}

TEST_F(Om2ModelExecutorUt, GetAippType_StaticAipp_ReturnsCorrectType) {
  gert::Om2ModelExecutor executor;
  // aipp_type=1 → DATA_WITH_STATIC_AIPP
  ASSERT_TRUE(LoadAippModel(test_work_dir_, false, 1, executor));

  ge::InputAippType aipp_type = ge::DATA_WITHOUT_AIPP;
  size_t aipp_data_index = 0U;
  const auto status = executor.GetAippType(0U, aipp_type, aipp_data_index);
  EXPECT_EQ(status, SUCCESS);
  EXPECT_EQ(aipp_type, ge::DATA_WITH_STATIC_AIPP);
  EXPECT_EQ(aipp_data_index, 0xFFFFFFFFU);
}

// 同一 executor 重载不含 AIPP 的模型后，AIPP getter 不得读到上一模型的残留条目
TEST_F(Om2ModelExecutorUt, ReloadWithNonAippModel_ClearsStaleAippInfos) {
  gert::Om2ModelExecutor executor;
  ASSERT_TRUE(LoadAippModel(test_work_dir_, false, 1, executor));
  ge::InputAippType aipp_type = ge::DATA_WITHOUT_AIPP;
  size_t aipp_data_index = 0U;
  ASSERT_EQ(executor.GetAippType(0U, aipp_type, aipp_data_index), SUCCESS);
  ASSERT_EQ(aipp_type, ge::DATA_WITH_STATIC_AIPP);

  auto holder = LoadValidModelData();
  gert::GertModelData data;
  ASSERT_EQ(gert::DeserializeGertModelData(static_cast<const uint8_t *>(holder.model_data.model_data),
                                           holder.model_data.model_len, &data),
            SUCCESS);
  ASSERT_TRUE(data.models[0]->model_meta->aipp_infos.empty());
  // 重载使用不同 model_id，避免与首次加载的 dump/profiling 注册相互影响
  auto reload_arg = MakeOm2LoadArg();
  ++reload_arg.model_id;
  ASSERT_EQ(executor.Load(data, reload_arg, 1U), SUCCESS);
  aipp_type = ge::DATA_WITH_STATIC_AIPP;
  EXPECT_EQ(executor.GetAippType(0U, aipp_type, aipp_data_index), SUCCESS);
  EXPECT_EQ(aipp_type, ge::DATA_WITHOUT_AIPP);
}

TEST_F(Om2ModelExecutorUt, GetAippType_DynamicAipp_ReturnsCorrectType) {
  gert::Om2ModelExecutor executor;
  // aipp_type=2 → DATA_WITH_DYNAMIC_AIPP
  ASSERT_TRUE(LoadAippModel(test_work_dir_, true, 2, executor));

  ge::InputAippType aipp_type = ge::DATA_WITHOUT_AIPP;
  size_t aipp_data_index = 0U;
  const auto status = executor.GetAippType(0U, aipp_type, aipp_data_index);
  EXPECT_EQ(status, SUCCESS);
  EXPECT_EQ(aipp_type, ge::DATA_WITH_DYNAMIC_AIPP);
  EXPECT_EQ(aipp_data_index, 0U);
}

TEST_F(Om2ModelExecutorUt, GetAippType_DynamicAippConf_ReturnsCorrectType) {
  gert::Om2ModelExecutor executor;
  // aipp_type=3 → DYNAMIC_AIPP_NODE
  ASSERT_TRUE(LoadAippModel(test_work_dir_, false, 3, executor));

  ge::InputAippType aipp_type = ge::DATA_WITHOUT_AIPP;
  size_t aipp_data_index = 0U;
  const auto status = executor.GetAippType(0U, aipp_type, aipp_data_index);
  EXPECT_EQ(status, SUCCESS);
  EXPECT_EQ(aipp_type, ge::DYNAMIC_AIPP_NODE);
  EXPECT_EQ(aipp_data_index, 0xFFFFFFFFU);
}

TEST_F(Om2ModelExecutorUt, GetOrigInputInfo_NoAipp_ReturnsNotExist) {
  gert::Om2ModelExecutor executor;
  ASSERT_TRUE(LoadDynamicBatchModel(test_work_dir_, "noaipp_orig", executor));

  ge::OriginInputInfo orig_info{};
  const auto status = executor.GetOrigInputInfo(0U, orig_info);
  EXPECT_EQ(status, ACL_ERROR_GE_AIPP_NOT_EXIST);
}

TEST_F(Om2ModelExecutorUt, GetOrigInputInfo_ValidAipp_ReturnsCorrectInfo) {
  gert::Om2ModelExecutor executor;
  ASSERT_TRUE(LoadAippModel(test_work_dir_, false, 1, executor));

  ge::OriginInputInfo orig_info{};
  const auto status = executor.GetOrigInputInfo(0U, orig_info);
  EXPECT_EQ(status, SUCCESS);
  EXPECT_EQ(orig_info.format, ge::FORMAT_NCHW);
  EXPECT_EQ(orig_info.data_type, ge::DT_FLOAT);
  EXPECT_EQ(orig_info.dim_num, 4U);
}

TEST_F(Om2ModelExecutorUt, GetAllAippInputOutputDims_NoAipp_ReturnsNotExist) {
  gert::Om2ModelExecutor executor;
  ASSERT_TRUE(LoadDynamicBatchModel(test_work_dir_, "noaipp_dims", executor));

  std::vector<ge::InputOutputDims> input_dims;
  std::vector<ge::InputOutputDims> output_dims;
  const auto status = executor.GetAllAippInputOutputDims(0U, input_dims, output_dims);
  EXPECT_EQ(status, ACL_ERROR_GE_AIPP_NOT_EXIST);
}

TEST_F(Om2ModelExecutorUt, GetAllAippInputOutputDims_ValidAipp_ReturnsCorrectDims) {
  gert::Om2ModelExecutor executor;
  ASSERT_TRUE(LoadAippModel(test_work_dir_, false, 1, executor));

  std::vector<ge::InputOutputDims> input_dims;
  std::vector<ge::InputOutputDims> output_dims;
  const auto status = executor.GetAllAippInputOutputDims(0U, input_dims, output_dims);
  EXPECT_EQ(status, SUCCESS);
  EXPECT_EQ(input_dims.size(), 1U);
  EXPECT_EQ(output_dims.size(), 1U);
  EXPECT_EQ(input_dims[0].name, "tensor_0");
  EXPECT_EQ(input_dims[0].size, 100U);
  EXPECT_EQ(input_dims[0].dim_num, 3U);
  EXPECT_EQ(output_dims[0].name, "tensor_0_out");
  EXPECT_EQ(output_dims[0].size, 200U);
  EXPECT_EQ(output_dims[0].dim_num, 3U);
}

TEST_F(Om2ModelExecutorUt, GetBatchInfoSize_NoBatchInfo_ReturnsOne) {
  gert::Om2ModelExecutor executor;
  ASSERT_TRUE(LoadAippModel(test_work_dir_, false, 1, executor));

  size_t shape_count = 0U;
  const auto status = executor.GetBatchInfoSize(shape_count);
  EXPECT_EQ(status, SUCCESS);
  // 模型没有 dynamic_batch_info 时，shape_count 应为 1
  EXPECT_EQ(shape_count, 1U);
}

TEST_F(Om2ModelExecutorUt, GetBatchInfoSize_WithBatchInfo_ReturnsCorrectSize) {
  gert::Om2ModelExecutor executor;
  // 使用动态 batch 模型（4 个档位: 1, 2, 4, 8）
  ASSERT_TRUE(LoadDynamicBatchModel(test_work_dir_, "batch_size", executor));

  size_t shape_count = 0U;
  const auto status = executor.GetBatchInfoSize(shape_count);
  EXPECT_EQ(status, SUCCESS);
  EXPECT_EQ(shape_count, 4U);
}

TEST_F(Om2ModelExecutorUt, SetDynamicAippData_NullAddr_ReturnsError) {
  gert::Om2ModelExecutor executor;
  ASSERT_TRUE(LoadAippModel(test_work_dir_, true, 2, executor));

  const std::vector<kAippDynamicBatchPara> batch_para(1);
  const kAippDynamicPara aipp_parms{};
  const auto status = executor.SetDynamicAippData(nullptr, 1024U, batch_para, aipp_parms);
  EXPECT_EQ(status, ACL_ERROR_GE_DYNAMIC_INPUT_ADDR_INVALID);
}

TEST_F(Om2ModelExecutorUt, SetDynamicAippData_EmptyBatchPara_ReturnsError) {
  gert::Om2ModelExecutor executor;
  ASSERT_TRUE(LoadAippModel(test_work_dir_, true, 2, executor));

  uint8_t dummy_buffer[4096] = {0};
  const std::vector<kAippDynamicBatchPara> empty_batch;
  const kAippDynamicPara aipp_parms{};
  const auto status = executor.SetDynamicAippData(dummy_buffer, sizeof(dummy_buffer), empty_batch, aipp_parms);
  EXPECT_EQ(status, ACL_ERROR_GE_AIPP_BATCH_EMPTY);
}

TEST_F(Om2ModelExecutorUt, SetDynamicAippData_StructLargerThanLength_ReturnsError) {
  gert::Om2ModelExecutor executor;
  ASSERT_TRUE(LoadAippModel(test_work_dir_, true, 2, executor));

  uint8_t dummy_buffer[8] = {0};
  const std::vector<kAippDynamicBatchPara> batch_para(10);
  const kAippDynamicPara aipp_parms{};
  // struct_len = 10 * sizeof(kAippDynamicBatchPara) + (sizeof(kAippDynamicPara) - sizeof(kAippDynamicBatchPara))
  // far exceeds length=8
  const auto status = executor.SetDynamicAippData(dummy_buffer, 8U, batch_para, aipp_parms);
  EXPECT_EQ(status, ACL_ERROR_GE_DYNAMIC_INPUT_LENGTH_INVALID);
}

TEST_F(Om2ModelExecutorUt, make_om2_load_arg_has_reuse_zero_copy_false_by_default) {
  auto load_arg = MakeOm2LoadArg();
  EXPECT_FALSE(load_arg.reuse_zero_copy);
}

TEST_F(Om2ModelExecutorUt, load_with_reuse_zero_copy_true_passes_null_work_ptr_to_pbody) {
  auto model_data_holder = LoadValidModelData();
  gert::Om2ModelExecutor executor;
  auto load_arg = MakeOm2LoadArg();
  load_arg.reuse_zero_copy = true;

  EnvValueGuard guard_mode("OM2_EXPECT_WORK_PTR_MODE");
  ASSERT_EQ(setenv("OM2_EXPECT_WORK_PTR_MODE", "NULL", 1), 0);

  EXPECT_EQ(executor.Load(model_data_holder.model_data, load_arg, 1U), SUCCESS);
}

TEST_F(Om2ModelExecutorUt, load_with_reuse_zero_copy_false_passes_null_work_ptr_to_pbody) {
  auto model_data_holder = LoadValidModelData();
  gert::Om2ModelExecutor executor;
  auto load_arg = MakeOm2LoadArg();
  load_arg.reuse_zero_copy = false;

  EnvValueGuard guard_mode("OM2_EXPECT_WORK_PTR_MODE");
  ASSERT_EQ(setenv("OM2_EXPECT_WORK_PTR_MODE", "NULL", 1), 0);

  EXPECT_EQ(executor.Load(model_data_holder.model_data, load_arg, 1U), SUCCESS);
}

TEST_F(Om2ModelExecutorUt, load_with_reuse_zero_copy_true_and_external_work_ptr) {
  auto model_data_holder = LoadValidModelData();
  gert::Om2ModelExecutor executor;
  auto load_arg = MakeOm2LoadArg();
  load_arg.reuse_zero_copy = true;
  std::vector<uint8_t> external_work(4096U, 0U);
  load_arg.work_ptr = external_work.data();
  load_arg.work_size = external_work.size();

  EnvValueGuard guard_mode("OM2_EXPECT_WORK_PTR_MODE");
  EnvValueGuard guard_value("OM2_EXPECT_WORK_PTR_VALUE");
  ASSERT_EQ(setenv("OM2_EXPECT_WORK_PTR_MODE", "EQUAL", 1), 0);
  const std::string expected_ptr = PtrToHexString(external_work.data());
  ASSERT_EQ(setenv("OM2_EXPECT_WORK_PTR_VALUE", expected_ptr.c_str(), 1), 0);

  EXPECT_EQ(executor.Load(model_data_holder.model_data, load_arg, 1U), SUCCESS);
}

namespace {
std::string MakeManifestJsonWithCompat(const std::string &compiler_ver, const std::string &required_executor_ver,
                                       const std::string &used_features = "{}") {
  std::string json = "{\n";
  json += "  \"atc_command\": \"\",\n";
  json += "  \"model_num\": 1,\n";
  json += "  \"compatibility\": {\n";
  json += "    \"compiler_version\": \"" + compiler_ver + "\",\n";
  json += "    \"required_executor_version\": \"" + required_executor_ver + "\",\n";
  json += "    \"used_features\": " + used_features + "\n";
  json += "  }\n";
  json += "}";
  return json;
}

std::string MakeManifestJsonWithoutCompatibility() {
  return R"({
    "atc_command": "",
    "model_num": 1
})";
}
}  // namespace

TEST_F(Om2ModelExecutorUt, VersionCompat_Case01_Baseline_Success) {
  PrepareOm2File();
  gert::GertBuffer model_buf;
  const std::string om2_path = PathUtils::Join({test_work_dir_, "version_compat_case01.om2"});
  const std::string runtime_dir = PathUtils::Join({test_work_dir_, "fake_runtime"});
  const std::string so_path = PathUtils::Join({runtime_dir, "libg1_om2.so"});

  gert::ZipArchiveWriter zip_writer(om2_path);
  ASSERT_TRUE(zip_writer.IsMemFileOpened());
  const auto manifest = MakeManifestJsonWithCompat("1.0", "");
  const auto model_meta = MakeModelMetaJson();
  ASSERT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/libg1_om2.so", so_path, false));
  const auto op_attr = MakeEmptyOpAttrJson();
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/op_attr.json", op_attr.data(), op_attr.size(), false));
  const std::string constants_config = "{}";
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/constants_config.json", constants_config.data(),
                                    constants_config.size(), false));
  ASSERT_TRUE(zip_writer.SaveModelData(model_buf, false));

  ModelDataHolder holder;
  holder.model_data.model_data = model_buf.data.get();
  holder.model_data.model_len = model_buf.length;
  holder.model_data.om_path = om2_path;
  holder.shared_buffer = model_buf.data;

  gert::Om2ModelExecutor executor;
  EXPECT_EQ(executor.Load(holder.model_data, MakeOm2LoadArg(), 1U), SUCCESS);
}

TEST_F(Om2ModelExecutorUt, VersionCompat_Case02_ExactMatch_Success) {
  PrepareOm2File();
  gert::GertBuffer model_buf;
  const std::string om2_path = PathUtils::Join({test_work_dir_, "version_compat_case02.om2"});
  const std::string runtime_dir = PathUtils::Join({test_work_dir_, "fake_runtime"});
  const std::string so_path = PathUtils::Join({runtime_dir, "libg1_om2.so"});

  gert::ZipArchiveWriter zip_writer(om2_path);
  ASSERT_TRUE(zip_writer.IsMemFileOpened());
  const auto manifest = MakeManifestJsonWithCompat("1.0", "1.0");
  const auto model_meta = MakeModelMetaJson();
  ASSERT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/libg1_om2.so", so_path, false));
  const auto op_attr = MakeEmptyOpAttrJson();
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/op_attr.json", op_attr.data(), op_attr.size(), false));
  const std::string constants_config = "{}";
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/constants_config.json", constants_config.data(),
                                    constants_config.size(), false));
  ASSERT_TRUE(zip_writer.SaveModelData(model_buf, false));

  ModelDataHolder holder;
  holder.model_data.model_data = model_buf.data.get();
  holder.model_data.model_len = model_buf.length;
  holder.model_data.om_path = om2_path;
  holder.shared_buffer = model_buf.data;

  gert::Om2ModelExecutor executor;
  EXPECT_EQ(executor.Load(holder.model_data, MakeOm2LoadArg(), 1U), SUCCESS);
}

TEST_F(Om2ModelExecutorUt, VersionCompat_Case03_RequiredLower_Success) {
  PrepareOm2File();
  gert::GertBuffer model_buf;
  const std::string om2_path = PathUtils::Join({test_work_dir_, "version_compat_case03.om2"});
  const std::string runtime_dir = PathUtils::Join({test_work_dir_, "fake_runtime"});
  const std::string so_path = PathUtils::Join({runtime_dir, "libg1_om2.so"});

  gert::ZipArchiveWriter zip_writer(om2_path);
  ASSERT_TRUE(zip_writer.IsMemFileOpened());
  const auto manifest = MakeManifestJsonWithCompat("1.0", "0.9");
  const auto model_meta = MakeModelMetaJson();
  ASSERT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/libg1_om2.so", so_path, false));
  const auto op_attr = MakeEmptyOpAttrJson();
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/op_attr.json", op_attr.data(), op_attr.size(), false));
  const std::string constants_config = "{}";
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/constants_config.json", constants_config.data(),
                                    constants_config.size(), false));
  ASSERT_TRUE(zip_writer.SaveModelData(model_buf, false));

  ModelDataHolder holder;
  holder.model_data.model_data = model_buf.data.get();
  holder.model_data.model_len = model_buf.length;
  holder.model_data.om_path = om2_path;
  holder.shared_buffer = model_buf.data;

  gert::Om2ModelExecutor executor;
  EXPECT_EQ(executor.Load(holder.model_data, MakeOm2LoadArg(), 1U), SUCCESS);
}

TEST_F(Om2ModelExecutorUt, VersionCompat_Case04_CompilerMinorHigher_Success) {
  PrepareOm2File();
  gert::GertBuffer model_buf;
  const std::string om2_path = PathUtils::Join({test_work_dir_, "version_compat_case04.om2"});
  const std::string runtime_dir = PathUtils::Join({test_work_dir_, "fake_runtime"});
  const std::string so_path = PathUtils::Join({runtime_dir, "libg1_om2.so"});

  gert::ZipArchiveWriter zip_writer(om2_path);
  ASSERT_TRUE(zip_writer.IsMemFileOpened());
  const auto manifest = MakeManifestJsonWithCompat("1.5", "");
  const auto model_meta = MakeModelMetaJson();
  ASSERT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/libg1_om2.so", so_path, false));
  const auto op_attr = MakeEmptyOpAttrJson();
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/op_attr.json", op_attr.data(), op_attr.size(), false));
  const std::string constants_config = "{}";
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/constants_config.json", constants_config.data(),
                                    constants_config.size(), false));
  ASSERT_TRUE(zip_writer.SaveModelData(model_buf, false));

  ModelDataHolder holder;
  holder.model_data.model_data = model_buf.data.get();
  holder.model_data.model_len = model_buf.length;
  holder.model_data.om_path = om2_path;
  holder.shared_buffer = model_buf.data;

  gert::Om2ModelExecutor executor;
  EXPECT_EQ(executor.Load(holder.model_data, MakeOm2LoadArg(), 1U), SUCCESS);
}

TEST_F(Om2ModelExecutorUt, VersionCompat_Case05_CompilerMinorHigher_RequiredMatch_Success) {
  PrepareOm2File();
  gert::GertBuffer model_buf;
  const std::string om2_path = PathUtils::Join({test_work_dir_, "version_compat_case05.om2"});
  const std::string runtime_dir = PathUtils::Join({test_work_dir_, "fake_runtime"});
  const std::string so_path = PathUtils::Join({runtime_dir, "libg1_om2.so"});

  gert::ZipArchiveWriter zip_writer(om2_path);
  ASSERT_TRUE(zip_writer.IsMemFileOpened());
  const auto manifest = MakeManifestJsonWithCompat("1.5", "1.0");
  const auto model_meta = MakeModelMetaJson();
  ASSERT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/libg1_om2.so", so_path, false));
  const auto op_attr = MakeEmptyOpAttrJson();
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/op_attr.json", op_attr.data(), op_attr.size(), false));
  const std::string constants_config = "{}";
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/constants_config.json", constants_config.data(),
                                    constants_config.size(), false));
  ASSERT_TRUE(zip_writer.SaveModelData(model_buf, false));

  ModelDataHolder holder;
  holder.model_data.model_data = model_buf.data.get();
  holder.model_data.model_len = model_buf.length;
  holder.model_data.om_path = om2_path;
  holder.shared_buffer = model_buf.data;

  gert::Om2ModelExecutor executor;
  EXPECT_EQ(executor.Load(holder.model_data, MakeOm2LoadArg(), 1U), SUCCESS);
}

TEST_F(Om2ModelExecutorUt, VersionCompat_Case06_CompilerMajorHigher_Fail) {
  PrepareOm2File();
  gert::GertBuffer model_buf;
  const std::string om2_path = PathUtils::Join({test_work_dir_, "version_compat_case06.om2"});
  const std::string runtime_dir = PathUtils::Join({test_work_dir_, "fake_runtime"});
  const std::string so_path = PathUtils::Join({runtime_dir, "libg1_om2.so"});

  gert::ZipArchiveWriter zip_writer(om2_path);
  ASSERT_TRUE(zip_writer.IsMemFileOpened());
  const auto manifest = MakeManifestJsonWithCompat("2.0", "");
  const auto model_meta = MakeModelMetaJson();
  ASSERT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false));
  const auto op_attr = MakeEmptyOpAttrJson();
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/op_attr.json", op_attr.data(), op_attr.size(), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/libg1_om2.so", so_path, false));
  const std::string constants_config = "{}";
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/constants_config.json", constants_config.data(),
                                    constants_config.size(), false));
  ASSERT_TRUE(zip_writer.SaveModelData(model_buf, false));

  ModelDataHolder holder;
  holder.model_data.model_data = model_buf.data.get();
  holder.model_data.model_len = model_buf.length;
  holder.model_data.om_path = om2_path;
  holder.shared_buffer = model_buf.data;

  gert::Om2ModelExecutor executor;
  EXPECT_NE(executor.Load(holder.model_data, MakeOm2LoadArg(), 1U), SUCCESS);
}

TEST_F(Om2ModelExecutorUt, VersionCompat_Case07_CompilerMajorHigher_RequiredSatisfied_Fail) {
  PrepareOm2File();
  gert::GertBuffer model_buf;
  const std::string om2_path = PathUtils::Join({test_work_dir_, "version_compat_case07.om2"});
  const std::string runtime_dir = PathUtils::Join({test_work_dir_, "fake_runtime"});
  const std::string so_path = PathUtils::Join({runtime_dir, "libg1_om2.so"});

  gert::ZipArchiveWriter zip_writer(om2_path);
  ASSERT_TRUE(zip_writer.IsMemFileOpened());
  const auto manifest = MakeManifestJsonWithCompat("2.0", "1.0");
  const auto model_meta = MakeModelMetaJson();
  ASSERT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false));
  const auto op_attr = MakeEmptyOpAttrJson();
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/op_attr.json", op_attr.data(), op_attr.size(), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/libg1_om2.so", so_path, false));
  const std::string constants_config = "{}";
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/constants_config.json", constants_config.data(),
                                    constants_config.size(), false));
  ASSERT_TRUE(zip_writer.SaveModelData(model_buf, false));

  ModelDataHolder holder;
  holder.model_data.model_data = model_buf.data.get();
  holder.model_data.model_len = model_buf.length;
  holder.model_data.om_path = om2_path;
  holder.shared_buffer = model_buf.data;

  gert::Om2ModelExecutor executor;
  EXPECT_NE(executor.Load(holder.model_data, MakeOm2LoadArg(), 1U), SUCCESS);
}

TEST_F(Om2ModelExecutorUt, VersionCompat_Case08_CompilerLower_Success) {
  PrepareOm2File();
  gert::GertBuffer model_buf;
  const std::string om2_path = PathUtils::Join({test_work_dir_, "version_compat_case08.om2"});
  const std::string runtime_dir = PathUtils::Join({test_work_dir_, "fake_runtime"});
  const std::string so_path = PathUtils::Join({runtime_dir, "libg1_om2.so"});

  gert::ZipArchiveWriter zip_writer(om2_path);
  ASSERT_TRUE(zip_writer.IsMemFileOpened());
  const auto manifest = MakeManifestJsonWithCompat("0.9", "");
  const auto model_meta = MakeModelMetaJson();
  ASSERT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/libg1_om2.so", so_path, false));
  const auto op_attr = MakeEmptyOpAttrJson();
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/op_attr.json", op_attr.data(), op_attr.size(), false));
  const std::string constants_config = "{}";
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/constants_config.json", constants_config.data(),
                                    constants_config.size(), false));
  ASSERT_TRUE(zip_writer.SaveModelData(model_buf, false));

  ModelDataHolder holder;
  holder.model_data.model_data = model_buf.data.get();
  holder.model_data.model_len = model_buf.length;
  holder.model_data.om_path = om2_path;
  holder.shared_buffer = model_buf.data;

  gert::Om2ModelExecutor executor;
  EXPECT_EQ(executor.Load(holder.model_data, MakeOm2LoadArg(), 1U), SUCCESS);
}

TEST_F(Om2ModelExecutorUt, VersionCompat_Case09_CompilerLower_RequiredLower_Success) {
  PrepareOm2File();
  gert::GertBuffer model_buf;
  const std::string om2_path = PathUtils::Join({test_work_dir_, "version_compat_case09.om2"});
  const std::string runtime_dir = PathUtils::Join({test_work_dir_, "fake_runtime"});
  const std::string so_path = PathUtils::Join({runtime_dir, "libg1_om2.so"});

  gert::ZipArchiveWriter zip_writer(om2_path);
  ASSERT_TRUE(zip_writer.IsMemFileOpened());
  const auto manifest = MakeManifestJsonWithCompat("0.9", "0.9");
  const auto model_meta = MakeModelMetaJson();
  ASSERT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/libg1_om2.so", so_path, false));
  const auto op_attr = MakeEmptyOpAttrJson();
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/op_attr.json", op_attr.data(), op_attr.size(), false));
  const std::string constants_config = "{}";
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/constants_config.json", constants_config.data(),
                                    constants_config.size(), false));
  ASSERT_TRUE(zip_writer.SaveModelData(model_buf, false));

  ModelDataHolder holder;
  holder.model_data.model_data = model_buf.data.get();
  holder.model_data.model_len = model_buf.length;
  holder.model_data.om_path = om2_path;
  holder.shared_buffer = model_buf.data;

  gert::Om2ModelExecutor executor;
  EXPECT_EQ(executor.Load(holder.model_data, MakeOm2LoadArg(), 1U), SUCCESS);
}

TEST_F(Om2ModelExecutorUt, VersionCompat_Case10_EmptyStrings_Success) {
  PrepareOm2File();
  gert::GertBuffer model_buf;
  const std::string om2_path = PathUtils::Join({test_work_dir_, "version_compat_case10.om2"});
  const std::string runtime_dir = PathUtils::Join({test_work_dir_, "fake_runtime"});
  const std::string so_path = PathUtils::Join({runtime_dir, "libg1_om2.so"});

  gert::ZipArchiveWriter zip_writer(om2_path);
  ASSERT_TRUE(zip_writer.IsMemFileOpened());
  const auto manifest = MakeManifestJsonWithCompat("", "");
  const auto model_meta = MakeModelMetaJson();
  ASSERT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/libg1_om2.so", so_path, false));
  const auto op_attr = MakeEmptyOpAttrJson();
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/op_attr.json", op_attr.data(), op_attr.size(), false));
  const std::string constants_config = "{}";
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/constants_config.json", constants_config.data(),
                                    constants_config.size(), false));
  ASSERT_TRUE(zip_writer.SaveModelData(model_buf, false));

  ModelDataHolder holder;
  holder.model_data.model_data = model_buf.data.get();
  holder.model_data.model_len = model_buf.length;
  holder.model_data.om_path = om2_path;
  holder.shared_buffer = model_buf.data;

  gert::Om2ModelExecutor executor;
  EXPECT_EQ(executor.Load(holder.model_data, MakeOm2LoadArg(), 1U), SUCCESS);
}

TEST_F(Om2ModelExecutorUt, VersionCompat_Case11_OnlyMajor_Success) {
  PrepareOm2File();
  gert::GertBuffer model_buf;
  const std::string om2_path = PathUtils::Join({test_work_dir_, "version_compat_case11.om2"});
  const std::string runtime_dir = PathUtils::Join({test_work_dir_, "fake_runtime"});
  const std::string so_path = PathUtils::Join({runtime_dir, "libg1_om2.so"});

  gert::ZipArchiveWriter zip_writer(om2_path);
  ASSERT_TRUE(zip_writer.IsMemFileOpened());
  const auto manifest = MakeManifestJsonWithCompat("1", "1");
  const auto model_meta = MakeModelMetaJson();
  ASSERT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/libg1_om2.so", so_path, false));
  const auto op_attr = MakeEmptyOpAttrJson();
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/op_attr.json", op_attr.data(), op_attr.size(), false));
  const std::string constants_config = "{}";
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/constants_config.json", constants_config.data(),
                                    constants_config.size(), false));
  ASSERT_TRUE(zip_writer.SaveModelData(model_buf, false));

  ModelDataHolder holder;
  holder.model_data.model_data = model_buf.data.get();
  holder.model_data.model_len = model_buf.length;
  holder.model_data.om_path = om2_path;
  holder.shared_buffer = model_buf.data;

  gert::Om2ModelExecutor executor;
  EXPECT_EQ(executor.Load(holder.model_data, MakeOm2LoadArg(), 1U), SUCCESS);
}

TEST_F(Om2ModelExecutorUt, VersionCompat_Case12_InvalidFormat_Success) {
  PrepareOm2File();
  gert::GertBuffer model_buf;
  const std::string om2_path = PathUtils::Join({test_work_dir_, "version_compat_case12.om2"});
  const std::string runtime_dir = PathUtils::Join({test_work_dir_, "fake_runtime"});
  const std::string so_path = PathUtils::Join({runtime_dir, "libg1_om2.so"});

  gert::ZipArchiveWriter zip_writer(om2_path);
  ASSERT_TRUE(zip_writer.IsMemFileOpened());
  const auto manifest = MakeManifestJsonWithCompat("abc", "");
  const auto model_meta = MakeModelMetaJson();
  ASSERT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/libg1_om2.so", so_path, false));
  const auto op_attr = MakeEmptyOpAttrJson();
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/op_attr.json", op_attr.data(), op_attr.size(), false));
  const std::string constants_config = "{}";
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/constants_config.json", constants_config.data(),
                                    constants_config.size(), false));
  ASSERT_TRUE(zip_writer.SaveModelData(model_buf, false));

  ModelDataHolder holder;
  holder.model_data.model_data = model_buf.data.get();
  holder.model_data.model_len = model_buf.length;
  holder.model_data.om_path = om2_path;
  holder.shared_buffer = model_buf.data;

  gert::Om2ModelExecutor executor;
  EXPECT_EQ(executor.Load(holder.model_data, MakeOm2LoadArg(), 1U), SUCCESS);
}

TEST_F(Om2ModelExecutorUt, VersionCompat_Case13_RequiredInvalidFormat_Success) {
  PrepareOm2File();
  gert::GertBuffer model_buf;
  const std::string om2_path = PathUtils::Join({test_work_dir_, "version_compat_case13.om2"});
  const std::string runtime_dir = PathUtils::Join({test_work_dir_, "fake_runtime"});
  const std::string so_path = PathUtils::Join({runtime_dir, "libg1_om2.so"});

  gert::ZipArchiveWriter zip_writer(om2_path);
  ASSERT_TRUE(zip_writer.IsMemFileOpened());
  const auto manifest = MakeManifestJsonWithCompat("1.0", "xyz");
  const auto model_meta = MakeModelMetaJson();
  ASSERT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/libg1_om2.so", so_path, false));
  const auto op_attr = MakeEmptyOpAttrJson();
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/op_attr.json", op_attr.data(), op_attr.size(), false));
  const std::string constants_config = "{}";
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/constants_config.json", constants_config.data(),
                                    constants_config.size(), false));
  ASSERT_TRUE(zip_writer.SaveModelData(model_buf, false));

  ModelDataHolder holder;
  holder.model_data.model_data = model_buf.data.get();
  holder.model_data.model_len = model_buf.length;
  holder.model_data.om_path = om2_path;
  holder.shared_buffer = model_buf.data;

  gert::Om2ModelExecutor executor;
  EXPECT_EQ(executor.Load(holder.model_data, MakeOm2LoadArg(), 1U), SUCCESS);
}

TEST_F(Om2ModelExecutorUt, VersionCompat_Case14_CompatibilityMissing_Fail) {
  PrepareOm2File();
  gert::GertBuffer model_buf;
  const std::string om2_path = PathUtils::Join({test_work_dir_, "version_compat_case14.om2"});
  const std::string runtime_dir = PathUtils::Join({test_work_dir_, "fake_runtime"});
  const std::string so_path = PathUtils::Join({runtime_dir, "libg1_om2.so"});

  gert::ZipArchiveWriter zip_writer(om2_path);
  ASSERT_TRUE(zip_writer.IsMemFileOpened());
  const auto manifest = MakeManifestJsonWithoutCompatibility();
  const auto model_meta = MakeModelMetaJson();
  ASSERT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false));
  const auto op_attr = MakeEmptyOpAttrJson();
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/op_attr.json", op_attr.data(), op_attr.size(), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/libg1_om2.so", so_path, false));
  const std::string constants_config = "{}";
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/constants_config.json", constants_config.data(),
                                    constants_config.size(), false));
  ASSERT_TRUE(zip_writer.SaveModelData(model_buf, false));

  ModelDataHolder holder;
  holder.model_data.model_data = model_buf.data.get();
  holder.model_data.model_len = model_buf.length;
  holder.model_data.om_path = om2_path;
  holder.shared_buffer = model_buf.data;

  gert::Om2ModelExecutor executor;
  EXPECT_NE(executor.Load(holder.model_data, MakeOm2LoadArg(), 1U), SUCCESS);
}

TEST_F(Om2ModelExecutorUt, VersionCompat_Case15_UsedFeaturesMissing_Success) {
  PrepareOm2File();
  gert::GertBuffer model_buf;
  const std::string om2_path = PathUtils::Join({test_work_dir_, "version_compat_case15.om2"});
  const std::string runtime_dir = PathUtils::Join({test_work_dir_, "fake_runtime"});
  const std::string so_path = PathUtils::Join({runtime_dir, "libg1_om2.so"});

  gert::ZipArchiveWriter zip_writer(om2_path);
  ASSERT_TRUE(zip_writer.IsMemFileOpened());
  std::string manifest = "{\n";
  manifest += "  \"atc_command\": \"\",\n";
  manifest += "  \"model_num\": 1,\n";
  manifest += "  \"compatibility\": {\n";
  manifest += "    \"compiler_version\": \"1.0\",\n";
  manifest += "    \"required_executor_version\": \"\"\n";
  manifest += "  }\n";
  manifest += "}";
  const auto model_meta = MakeModelMetaJson();
  ASSERT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/libg1_om2.so", so_path, false));
  const auto op_attr = MakeEmptyOpAttrJson();
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/op_attr.json", op_attr.data(), op_attr.size(), false));
  const std::string constants_config = "{}";
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/constants_config.json", constants_config.data(),
                                    constants_config.size(), false));
  ASSERT_TRUE(zip_writer.SaveModelData(model_buf, false));

  ModelDataHolder holder;
  holder.model_data.model_data = model_buf.data.get();
  holder.model_data.model_len = model_buf.length;
  holder.model_data.om_path = om2_path;
  holder.shared_buffer = model_buf.data;

  gert::Om2ModelExecutor executor;
  EXPECT_EQ(executor.Load(holder.model_data, MakeOm2LoadArg(), 1U), SUCCESS);
}

TEST_F(Om2ModelExecutorUt, VersionCompat_Case16_UsedFeaturesNotObject_Success) {
  PrepareOm2File();
  gert::GertBuffer model_buf;
  const std::string om2_path = PathUtils::Join({test_work_dir_, "version_compat_case16.om2"});
  const std::string runtime_dir = PathUtils::Join({test_work_dir_, "fake_runtime"});
  const std::string so_path = PathUtils::Join({runtime_dir, "libg1_om2.so"});

  gert::ZipArchiveWriter zip_writer(om2_path);
  ASSERT_TRUE(zip_writer.IsMemFileOpened());
  const auto manifest = MakeManifestJsonWithCompat("1.0", "", "\"invalid\"");
  const auto model_meta = MakeModelMetaJson();
  ASSERT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/libg1_om2.so", so_path, false));
  const auto op_attr = MakeEmptyOpAttrJson();
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/op_attr.json", op_attr.data(), op_attr.size(), false));
  const std::string constants_config = "{}";
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/constants_config.json", constants_config.data(),
                                    constants_config.size(), false));
  ASSERT_TRUE(zip_writer.SaveModelData(model_buf, false));

  ModelDataHolder holder;
  holder.model_data.model_data = model_buf.data.get();
  holder.model_data.model_len = model_buf.length;
  holder.model_data.om_path = om2_path;
  holder.shared_buffer = model_buf.data;

  gert::Om2ModelExecutor executor;
  EXPECT_EQ(executor.Load(holder.model_data, MakeOm2LoadArg(), 1U), SUCCESS);
}

TEST_F(Om2ModelExecutorUt, VersionCompat_Case17_UsedFeaturesWithData_Success) {
  PrepareOm2File();
  gert::GertBuffer model_buf;
  const std::string om2_path = PathUtils::Join({test_work_dir_, "version_compat_case17.om2"});
  const std::string runtime_dir = PathUtils::Join({test_work_dir_, "fake_runtime"});
  const std::string so_path = PathUtils::Join({runtime_dir, "libg1_om2.so"});

  gert::ZipArchiveWriter zip_writer(om2_path);
  ASSERT_TRUE(zip_writer.IsMemFileOpened());
  const auto manifest = MakeManifestJsonWithCompat("1.0", "", "{\"feature_a\":\"enabled\"}");
  const auto model_meta = MakeModelMetaJson();
  ASSERT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/libg1_om2.so", so_path, false));
  const auto op_attr = MakeEmptyOpAttrJson();
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/op_attr.json", op_attr.data(), op_attr.size(), false));
  const std::string constants_config = "{}";
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/constants_config.json", constants_config.data(),
                                    constants_config.size(), false));
  ASSERT_TRUE(zip_writer.SaveModelData(model_buf, false));

  ModelDataHolder holder;
  holder.model_data.model_data = model_buf.data.get();
  holder.model_data.model_len = model_buf.length;
  holder.model_data.om_path = om2_path;
  holder.shared_buffer = model_buf.data;

  gert::Om2ModelExecutor executor;
  EXPECT_EQ(executor.Load(holder.model_data, MakeOm2LoadArg(), 1U), SUCCESS);
}

namespace {
std::string MakeBundleManifestJson(const size_t model_num) {
  ge::JsonFile compatibility_json;
  (void)compatibility_json.Set("compiler_version", "1.0");
  (void)compatibility_json.Set("required_executor_version", "");
  (void)compatibility_json.Set("used_features", ge::JsonFile::json::object());
  ge::JsonFile manifest_json;
  (void)manifest_json.Set("model_num", model_num);
  (void)manifest_json.Set("atc_command", "");
  (void)manifest_json.Set("compatibility", compatibility_json.Raw());
  return manifest_json.Dump();
}

std::string MakeBundleConstantsConfigJson(const size_t index) {
  return R"({
    "internal_weight_size": 16,
    "consts": {
      "fc1_weight": {
        "file_name": "constant_)" +
         std::to_string(index) + R"(",
        "index": 0,
        "type": "INTERNAL",
        "offset": 0,
        "size": 16
      }
    }
  })";
}

// Bundle 子模型在归档里携带的变量字段只有 model_meta.json 的两项：global_shared_var_size
// （Bundle 外置变量内存总大小，查询时跨子模型取最大值）与 var_weight_file_name
// （data/variables/ 下初始数据块的基名，空表示无数据块）。变量的 logic_addr / size /
// init_data_offset 等已全部固化进模型 SO，UT 经环境变量传给假 SO。
struct BundleVarMeta {
  uint64_t global_shared_var_size{0U};
  std::string var_weight_file_name;
};

void WriteBundleSubModelEntries(gert::ZipArchiveWriter &zip_writer, const size_t index, const std::string &so_path,
                                const BundleVarMeta &var_meta, const std::vector<uint8_t> *var_weight) {
  const std::string idx = std::to_string(index);
  const std::string model_dir = "data/model_" + idx + "/";
  const auto model_meta =
      MakeModelMetaJsonWithVarWeight(var_meta.var_weight_file_name, var_meta.global_shared_var_size);
  EXPECT_TRUE(zip_writer.WriteBytes(model_dir + "model_meta.json", model_meta.data(), model_meta.size(), false));
  const auto op_attr = MakeEmptyOpAttrJson();
  EXPECT_TRUE(zip_writer.WriteBytes(model_dir + "op_attr.json", op_attr.data(), op_attr.size(), false));
  EXPECT_TRUE(zip_writer.WriteFile(model_dir + "runtime/libg1_om2.so", so_path, false));
  const auto constants_config = MakeBundleConstantsConfigJson(index);
  EXPECT_TRUE(zip_writer.WriteBytes(model_dir + "constants_config.json", constants_config.data(),
                                    constants_config.size(), false));
  const std::vector<uint8_t> constant_blob(16U, static_cast<uint8_t>(index + 1U));
  EXPECT_TRUE(
      zip_writer.WriteBytes("data/constants/constant_" + idx, constant_blob.data(), constant_blob.size(), false));
  if (!var_meta.var_weight_file_name.empty() && (var_weight != nullptr)) {
    EXPECT_TRUE(zip_writer.WriteBytes("data/variables/" + var_meta.var_weight_file_name, var_weight->data(),
                                      var_weight->size(), false));
  }
}

// 构造多子模型 Bundle 归档；var_metas 按 index 提供各子模型的变量字段（缺省项表示该子模型无变量数据块）
ModelDataHolder MakeOm2BundleArchiveModelData(const std::string &work_dir, const std::string &case_name,
                                              const size_t model_num, const std::vector<BundleVarMeta> &var_metas,
                                              const std::vector<uint8_t> *var_weight) {
  const auto so_path = PathUtils::Join({work_dir, "fake_runtime", "libg1_om2.so"});
  gert::GertBuffer om2_buf;
  const auto om_path = PathUtils::Join({work_dir, case_name + ".om2"});
  gert::ZipArchiveWriter zip_writer(om_path);
  EXPECT_TRUE(zip_writer.IsMemFileOpened());
  for (size_t index = 0U; index < model_num; ++index) {
    const BundleVarMeta var_meta = (index < var_metas.size()) ? var_metas[index] : BundleVarMeta{};
    WriteBundleSubModelEntries(zip_writer, index, so_path, var_meta, var_weight);
  }
  const std::vector<uint8_t> kernel_blob{0x7FU, 'E', 'L', 'F'};
  EXPECT_TRUE(zip_writer.WriteBytes("data/kernels/shared_kernel.o", kernel_blob.data(), kernel_blob.size(), false));
  const auto manifest = MakeBundleManifestJson(model_num);
  EXPECT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
  EXPECT_TRUE(zip_writer.SaveModelData(om2_buf, false));

  ModelDataHolder holder;
  holder.model_data.model_data = om2_buf.data.get();
  holder.model_data.model_len = om2_buf.length;
  holder.model_data.om_path = om_path;
  holder.shared_buffer = om2_buf.data;
  return holder;
}
}  // namespace

TEST_F(Om2ModelExecutorUt, get_bundle_info_ok) {
  PrepareOm2File();
  const BundleVarMeta var_meta{4096U, ""};
  auto holder = MakeOm2BundleArchiveModelData(test_work_dir_, "bundle_info_ok", 2U, {var_meta, var_meta}, nullptr);
  std::vector<std::pair<size_t, size_t>> model_sizes;
  size_t var_size = 0U;
  ASSERT_EQ(gert::GetOm2BundleInfo(holder.model_data.model_data, holder.model_data.model_len, model_sizes, var_size),
            SUCCESS);
  ASSERT_EQ(model_sizes.size(), 2U);
  EXPECT_EQ(model_sizes[0].first, 2048U);
  EXPECT_EQ(model_sizes[0].second, 16U);
  EXPECT_EQ(model_sizes[1].first, 2048U);
  EXPECT_EQ(model_sizes[1].second, 16U);
  EXPECT_EQ(var_size, 4096U);
}

TEST_F(Om2ModelExecutorUt, get_bundle_info_var_size_takes_max_across_sub_models) {
  PrepareOm2File();
  // global_shared_var_size 由各子模型 model_meta 携带，查询时取最大值；缺失字段按 0 处理
  const BundleVarMeta var_meta_small{1024U, ""};
  const BundleVarMeta var_meta_large{4096U, ""};
  const BundleVarMeta var_meta_no_size{};
  std::vector<std::pair<size_t, size_t>> model_sizes;
  size_t var_size = 0U;
  {
    const auto holder =
        MakeOm2BundleArchiveModelData(test_work_dir_, "bundle_var_max", 2U, {var_meta_small, var_meta_large}, nullptr);
    ASSERT_EQ(gert::GetOm2BundleInfo(holder.model_data.model_data, holder.model_data.model_len, model_sizes, var_size),
              SUCCESS);
    EXPECT_EQ(var_size, 4096U);
  }
  {
    var_size = 0U;
    const auto holder = MakeOm2BundleArchiveModelData(test_work_dir_, "bundle_var_missing_field", 2U,
                                                      {var_meta_no_size, var_meta_small}, nullptr);
    ASSERT_EQ(gert::GetOm2BundleInfo(holder.model_data.model_data, holder.model_data.model_len, model_sizes, var_size),
              SUCCESS);
    EXPECT_EQ(var_size, 1024U);
  }
  {
    var_size = 99U;
    const auto holder = MakeOm2BundleArchiveModelData(test_work_dir_, "bundle_var_no_config", 2U, {}, nullptr);
    ASSERT_EQ(gert::GetOm2BundleInfo(holder.model_data.model_data, holder.model_data.model_len, model_sizes, var_size),
              SUCCESS);
    EXPECT_EQ(var_size, 0U);
  }
}

TEST_F(Om2ModelExecutorUt, get_bundle_info_rejects_single_model_archive) {
  auto holder = LoadValidModelData();
  std::vector<std::pair<size_t, size_t>> model_sizes;
  size_t var_size = 0U;
  EXPECT_EQ(gert::GetOm2BundleInfo(holder.model_data.model_data, holder.model_data.model_len, model_sizes, var_size),
            ACL_ERROR_GE_PARAM_INVALID);
  EXPECT_TRUE(model_sizes.empty());
}

TEST_F(Om2ModelExecutorUt, get_bundle_info_invalid_inputs) {
  std::vector<std::pair<size_t, size_t>> model_sizes;
  size_t var_size = 0U;
  EXPECT_EQ(gert::GetOm2BundleInfo(nullptr, 0U, model_sizes, var_size), ACL_ERROR_GE_PARAM_INVALID);

  const std::vector<uint8_t> garbage(64U, 0xABU);
  EXPECT_EQ(gert::GetOm2BundleInfo(garbage.data(), garbage.size(), model_sizes, var_size), ACL_ERROR_GE_PARAM_INVALID);

  PrepareOm2File();
  // model_num 为 0
  {
    gert::GertBuffer om2_buf;
    const auto om_path = PathUtils::Join({test_work_dir_, "bundle_zero_model_num.om2"});
    gert::ZipArchiveWriter zip_writer(om_path);
    ASSERT_TRUE(zip_writer.IsMemFileOpened());
    const auto manifest = MakeBundleManifestJson(0U);
    ASSERT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
    ASSERT_TRUE(zip_writer.SaveModelData(om2_buf, false));
    EXPECT_EQ(gert::GetOm2BundleInfo(om2_buf.data.get(), om2_buf.length, model_sizes, var_size),
              ACL_ERROR_GE_PARAM_INVALID);
  }
}

TEST_F(Om2ModelExecutorUt, get_bundle_info_missing_sub_model_meta_fails) {
  PrepareOm2File();
  // manifest 声明 2 个子模型，但仅写入 model_0 条目
  const auto so_path = PathUtils::Join({test_work_dir_, "fake_runtime", "libg1_om2.so"});
  gert::GertBuffer om2_buf;
  const auto om_path = PathUtils::Join({test_work_dir_, "bundle_missing_meta.om2"});
  gert::ZipArchiveWriter zip_writer(om_path);
  ASSERT_TRUE(zip_writer.IsMemFileOpened());
  WriteBundleSubModelEntries(zip_writer, 0U, so_path, BundleVarMeta{}, nullptr);
  const auto manifest = MakeBundleManifestJson(2U);
  ASSERT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
  ASSERT_TRUE(zip_writer.SaveModelData(om2_buf, false));

  std::vector<std::pair<size_t, size_t>> model_sizes;
  size_t var_size = 0U;
  EXPECT_NE(gert::GetOm2BundleInfo(om2_buf.data.get(), om2_buf.length, model_sizes, var_size), SUCCESS);
}

TEST_F(Om2ModelExecutorUt, single_model_query_apis_reject_bundle) {
  PrepareOm2File();
  auto holder = MakeOm2BundleArchiveModelData(test_work_dir_, "bundle_reject_query", 2U, {}, nullptr);
  size_t work_size = 0U;
  size_t weight_size = 0U;
  EXPECT_EQ(
      gert::GetOm2MemAndWeightSize(holder.model_data.model_data, holder.model_data.model_len, work_size, weight_size),
      ACL_ERROR_GE_PARAM_INVALID);
  size_t zero_copy_size = 0U;
  EXPECT_EQ(gert::GetOm2WorkspaceSize(holder.model_data.model_data, holder.model_data.model_len, true, work_size,
                                      zero_copy_size),
            ACL_ERROR_GE_PARAM_INVALID);

  // 文件重载入口同样拒绝
  std::vector<uint8_t> file_content(holder.model_data.model_len, 0U);
  (void)std::memcpy(file_content.data(), holder.model_data.model_data, holder.model_data.model_len);
  const auto bundle_file_path = PathUtils::Join({test_work_dir_, "bundle_reject_query_file.om2"});
  WriteBinaryFile(bundle_file_path, file_content);
  EXPECT_EQ(gert::GetOm2MemAndWeightSize(bundle_file_path, work_size, weight_size), ACL_ERROR_GE_PARAM_INVALID);
  EXPECT_EQ(gert::GetOm2WorkspaceSize(bundle_file_path, true, work_size, zero_copy_size), ACL_ERROR_GE_PARAM_INVALID);
}

TEST_F(Om2ModelExecutorUt, load_single_model_api_rejects_bundle) {
  PrepareOm2File();
  auto holder = MakeOm2BundleArchiveModelData(test_work_dir_, "bundle_reject_load", 2U, {}, nullptr);
  gert::Om2ModelExecutor executor;
  EXPECT_EQ(executor.Load(holder.model_data, MakeOm2LoadArg(), 1U), ACL_ERROR_GE_PARAM_INVALID);

  ge::graphStatus error_code = ge::SUCCESS;
  const auto loaded = gert::LoadOm2ExecutorFromData(holder.model_data, MakeOm2LoadArg(), error_code);
  EXPECT_EQ(loaded, nullptr);
  EXPECT_EQ(error_code, ACL_ERROR_GE_PARAM_INVALID);
}

TEST_F(Om2ModelExecutorUt, load_from_bundle_data_ok_both_indexes) {
  PrepareOm2File();
  auto holder = MakeOm2BundleArchiveModelData(test_work_dir_, "bundle_load_ok", 2U, {}, nullptr);
  for (const size_t index : {0U, 1U}) {
    ge::graphStatus error_code = ge::FAILED;
    auto executor = gert::LoadOm2ExecutorFromBundleData(holder.model_data.model_data, holder.model_data.model_len,
                                                        index, MakeOm2LoadArg(), error_code);
    ASSERT_NE(executor, nullptr) << "index=" << index;
    EXPECT_EQ(error_code, ge::SUCCESS) << "index=" << index;
    const std::vector<gert::GertTensorDesc> *input_desc = nullptr;
    const std::vector<gert::GertTensorDesc> *output_desc = nullptr;
    ASSERT_EQ(executor->GetModelDescInfo(input_desc, output_desc, false), SUCCESS) << "index=" << index;
    ASSERT_NE(input_desc, nullptr);
    ASSERT_NE(output_desc, nullptr);
    EXPECT_EQ(input_desc->size(), 2U) << "index=" << index;
    EXPECT_EQ(output_desc->size(), 1U) << "index=" << index;
  }
}

namespace {
// data dump 配置：dump_list.model_name 与用例假模型不匹配，避免加载后真的落盘
constexpr const char *kUtDataDumpConfig = R"({
    "dump": {
        "dump_path": "/tmp/om2_dump_config_ut",
        "dump_mode": "all",
        "dump_level": "op",
        "dump_step": "1|3-5",
        "dump_data": "tensor",
        "dump_list": [
            {
                "model_name": "ut_dump_config_not_exist_model",
                "layers": ["layer1"]
            }
        ]
    }
})";

// 模拟 adump 已下发配置、模型加载前尚未解析的状态
void StageDumpConfigBeforeLoad() {
  const std::string config(kUtDataDumpConfig);
  ASSERT_EQ(dump::DumpCallbackManager::EnableDumpCallback(0U, config.c_str(), static_cast<int32_t>(config.size())), 0);
  dump::DumpConfig::Instance().Reset();
  ASSERT_FALSE(dump::DumpConfig::Instance().IsDataDumpEnabled());
}

// dump 配置是进程级全局态，用例结束必须清理，避免污染同一测试二进制内的其他用例
void ClearStagedDumpConfig() {
  (void)dump::DumpCallbackManager::EnableDumpCallback(0U, "", 0);
  dump::DumpConfig::Instance().Reset();
}
}  // namespace

// Bundle 子模型加载入口须与单模型入口一致，在 Load 前解析 dump config，否则该模型 dump 与溢出检测均不生效
TEST_F(Om2ModelExecutorUt, load_from_bundle_data_parses_dump_config) {
  PrepareOm2File();
  auto holder = MakeOm2BundleArchiveModelData(test_work_dir_, "bundle_dump_config", 2U, {}, nullptr);
  StageDumpConfigBeforeLoad();
  ge::graphStatus error_code = ge::FAILED;
  const auto executor = gert::LoadOm2ExecutorFromBundleData(holder.model_data.model_data, holder.model_data.model_len,
                                                            0U, MakeOm2LoadArg(), error_code);
  const bool data_dump_enabled = dump::DumpConfig::Instance().IsDataDumpEnabled();
  ClearStagedDumpConfig();
  EXPECT_TRUE(data_dump_enabled);
  ASSERT_NE(executor, nullptr);
  EXPECT_EQ(error_code, ge::SUCCESS);
}

TEST_F(Om2ModelExecutorUt, load_from_data_parses_dump_config) {
  auto holder = LoadValidModelData();
  StageDumpConfigBeforeLoad();
  ge::graphStatus error_code = ge::FAILED;
  const auto executor = gert::LoadOm2ExecutorFromData(holder.model_data, MakeOm2LoadArg(), error_code);
  const bool data_dump_enabled = dump::DumpConfig::Instance().IsDataDumpEnabled();
  ClearStagedDumpConfig();
  EXPECT_TRUE(data_dump_enabled);
  ASSERT_NE(executor, nullptr);
  EXPECT_EQ(error_code, ge::SUCCESS);
}

TEST_F(Om2ModelExecutorUt, load_from_bundle_data_invalid_inputs) {
  PrepareOm2File();
  auto holder = MakeOm2BundleArchiveModelData(test_work_dir_, "bundle_load_invalid", 2U, {}, nullptr);
  // index 越界
  ge::graphStatus error_code = ge::SUCCESS;
  auto executor = gert::LoadOm2ExecutorFromBundleData(holder.model_data.model_data, holder.model_data.model_len, 2U,
                                                      MakeOm2LoadArg(), error_code);
  EXPECT_EQ(executor, nullptr);
  EXPECT_EQ(error_code, ACL_ERROR_GE_PARAM_INVALID);

  // 空数据
  error_code = ge::SUCCESS;
  executor = gert::LoadOm2ExecutorFromBundleData(nullptr, 0U, 0U, MakeOm2LoadArg(), error_code);
  EXPECT_EQ(executor, nullptr);
  EXPECT_EQ(error_code, ACL_ERROR_GE_PARAM_INVALID);

  // 非法 zip 内容
  const std::vector<uint8_t> garbage(64U, 0xABU);
  error_code = ge::SUCCESS;
  executor = gert::LoadOm2ExecutorFromBundleData(garbage.data(), garbage.size(), 0U, MakeOm2LoadArg(), error_code);
  EXPECT_EQ(executor, nullptr);
  EXPECT_EQ(error_code, ACL_ERROR_GE_PARAM_INVALID);
}

TEST_F(Om2ModelExecutorUt, load_from_bundle_data_missing_sub_model_entries_fails) {
  PrepareOm2File();
  // manifest 声明 2 个子模型，但仅写入 model_0 条目：index 0 可加载，index 1 加载失败
  const auto so_path = PathUtils::Join({test_work_dir_, "fake_runtime", "libg1_om2.so"});
  gert::GertBuffer om2_buf;
  const auto om_path = PathUtils::Join({test_work_dir_, "bundle_missing_entries.om2"});
  gert::ZipArchiveWriter zip_writer(om_path);
  ASSERT_TRUE(zip_writer.IsMemFileOpened());
  WriteBundleSubModelEntries(zip_writer, 0U, so_path, BundleVarMeta{}, nullptr);
  const auto manifest = MakeBundleManifestJson(2U);
  ASSERT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
  ASSERT_TRUE(zip_writer.SaveModelData(om2_buf, false));

  ge::graphStatus error_code = ge::SUCCESS;
  const auto executor1 =
      gert::LoadOm2ExecutorFromBundleData(om2_buf.data.get(), om2_buf.length, 1U, MakeOm2LoadArg(), error_code);
  EXPECT_EQ(executor1, nullptr);
  EXPECT_NE(error_code, ge::SUCCESS);

  error_code = ge::FAILED;
  const auto executor0 =
      gert::LoadOm2ExecutorFromBundleData(om2_buf.data.get(), om2_buf.length, 0U, MakeOm2LoadArg(), error_code);
  EXPECT_NE(executor0, nullptr);
  EXPECT_EQ(error_code, ge::SUCCESS);
}

TEST_F(Om2ModelExecutorUt, load_from_bundle_data_finds_var_weight_by_name) {
  PrepareOm2File();
  const BundleVarMeta var_meta{0U, "var_weight_data_0"};
  SetFakeVarNum(1);
  SetFakeVarDesc(0, "var_00_0", 4U, 0U, 0U, 4U);
  const std::vector<uint8_t> weight{1U, 2U, 3U, 4U};
  auto holder = MakeOm2BundleArchiveModelData(test_work_dir_, "bundle_vars", 2U, {var_meta}, &weight);

  ASSERT_EQ(setenv("OM2_EXPECT_VAR0_MODE", "NON_NULL", 1), 0);
  VarInitDataRecordingAclRuntimeStub runtime_stub;
  AclRuntimeStubGuard runtime_stub_guard(&runtime_stub);
  ge::graphStatus error_code = ge::FAILED;
  const auto executor = gert::LoadOm2ExecutorFromBundleData(holder.model_data.model_data, holder.model_data.model_len,
                                                            0U, MakeOm2LoadArg(), error_code);
  ASSERT_NE(executor, nullptr);
  EXPECT_EQ(error_code, ge::SUCCESS);
  // model_meta.json 的 var_weight_file_name 与 data/variables/ 下的数据块被正确配对反序列化
  // 并完成 H2D 初始化（另有 1 条 INTERNAL 常量 H2D 记录，按内容过滤变量初始化记录）
  size_t var_init_count = 0U;
  for (const auto &record : runtime_stub.memcpy_records) {
    if (record.data == weight) {
      ++var_init_count;
      EXPECT_EQ(record.kind, ACL_MEMCPY_HOST_TO_DEVICE);
      EXPECT_EQ(record.dest_max, 4U);
    }
  }
  EXPECT_EQ(var_init_count, 1U);
}

TEST_F(Om2ModelExecutorUt, load_from_bundle_data_shared_var_initialized_once) {
  PrepareOm2File();
  const BundleVarMeta var_meta0{0U, "var_weight_data_0"};
  const BundleVarMeta var_meta1{0U, "var_weight_data_1"};
  SetFakeVarNum(1);
  SetFakeVarDesc(0, "var_00_0", 4U, kMemoryVarLogicBase, 0U, 4U);
  const std::vector<uint8_t> weight{5U, 6U, 7U, 8U};
  auto holder = MakeOm2BundleArchiveModelData(test_work_dir_, "bundle_shared_var", 2U, {var_meta0, var_meta1}, &weight);

  ASSERT_EQ(setenv("OM2_EXPECT_VAR0_MODE", "NON_NULL", 1), 0);
  VarInitDataRecordingAclRuntimeStub runtime_stub;
  AclRuntimeStubGuard runtime_stub_guard(&runtime_stub);
  auto load_arg = MakeOm2LoadArg();
  gert::Om2SessionContext session_ctx;
  session_ctx.session_id = 4242U;
  load_arg.session_ctx = &session_ctx;

  const auto count_var_init_records = [&runtime_stub, &weight]() {
    size_t count = 0U;
    for (const auto &record : runtime_stub.memcpy_records) {
      if (record.data == weight) {
        ++count;
      }
    }
    return count;
  };

  // 两个子模型共享同一 var_key，绑定同一 Session：加载均成功且初始化数据只写入一次
  ge::graphStatus error_code0 = ge::FAILED;
  const auto executor0 = gert::LoadOm2ExecutorFromBundleData(holder.model_data.model_data, holder.model_data.model_len,
                                                             0U, load_arg, error_code0);
  ASSERT_NE(executor0, nullptr);
  EXPECT_EQ(error_code0, ge::SUCCESS);
  EXPECT_EQ(count_var_init_records(), 1U);

  ge::graphStatus error_code1 = ge::FAILED;
  const auto executor1 = gert::LoadOm2ExecutorFromBundleData(holder.model_data.model_data, holder.model_data.model_len,
                                                             1U, load_arg, error_code1);
  ASSERT_NE(executor1, nullptr);
  EXPECT_EQ(error_code1, ge::SUCCESS);
  EXPECT_EQ(count_var_init_records(), 1U);
  gert::Om2RTVarManagerPool::Instance().RemoveManager(4242U);
}

TEST_F(Om2ModelExecutorUt, load_from_bundle_data_conflicting_shared_var_fails) {
  PrepareOm2File();
  const BundleVarMeta var_meta0{0U, "var_weight_data_0"};
  const BundleVarMeta var_meta1{0U, "var_weight_data_1"};
  const std::vector<uint8_t> weight{1U, 2U, 3U, 4U};
  auto holder =
      MakeOm2BundleArchiveModelData(test_work_dir_, "bundle_conflict_var", 2U, {var_meta0, var_meta1}, &weight);

  ASSERT_EQ(setenv("OM2_EXPECT_VAR0_MODE", "NON_NULL", 1), 0);
  SetFakeVarNum(1);
  SetFakeVarDesc(0, "var_00_0", 4U, kMemoryVarLogicBase, 0U, 4U);
  auto load_arg = MakeOm2LoadArg();
  gert::Om2SessionContext session_ctx;
  session_ctx.session_id = 4343U;
  load_arg.session_ctx = &session_ctx;

  ge::graphStatus error_code0 = ge::FAILED;
  const auto executor0 = gert::LoadOm2ExecutorFromBundleData(holder.model_data.model_data, holder.model_data.model_len,
                                                             0U, load_arg, error_code0);
  ASSERT_NE(executor0, nullptr);
  EXPECT_EQ(error_code0, ge::SUCCESS);

  // 同 var_key 但 size 不一致：共享变量一致性校验必须拒绝第二个子模型
  SetFakeVarDesc(0, "var_00_0", 8U, kMemoryVarLogicBase, 0U, 4U);
  ge::graphStatus error_code1 = ge::SUCCESS;
  const auto executor1 = gert::LoadOm2ExecutorFromBundleData(holder.model_data.model_data, holder.model_data.model_len,
                                                             1U, load_arg, error_code1);
  EXPECT_EQ(executor1, nullptr);
  EXPECT_EQ(error_code1, ge::PARAM_INVALID);
  gert::Om2RTVarManagerPool::Instance().RemoveManager(4343U);
}

TEST_F(Om2ModelExecutorUt, load_from_bundle_data_external_var_arena) {
  PrepareOm2File();
  constexpr uint64_t kArenaOffset = 64U;
  const BundleVarMeta var_meta{0U, "var_weight_data_0"};
  SetFakeVarNum(1);
  SetFakeVarDesc(0, "var_00_0", 4U, kMemoryVarLogicBase + kArenaOffset, 0U, 4U);
  const std::vector<uint8_t> weight{9U, 0xAU, 0xBU, 0xCU};
  auto holder = MakeOm2BundleArchiveModelData(test_work_dir_, "bundle_external_var", 2U, {var_meta}, &weight);

  std::vector<uint8_t> arena(4096U, 0U);
  auto load_arg = MakeOm2LoadArg();
  gert::Om2SessionContext session_ctx;
  session_ctx.session_id = 4444U;
  session_ctx.external_var_addr = arena.data();
  session_ctx.external_var_size = arena.size();
  load_arg.session_ctx = &session_ctx;

  ASSERT_EQ(setenv("OM2_EXPECT_VAR0_MODE", "NON_NULL", 1), 0);
  VarInitDataRecordingAclRuntimeStub runtime_stub;
  AclRuntimeStubGuard runtime_stub_guard(&runtime_stub);
  ge::graphStatus error_code = ge::FAILED;
  const auto executor = gert::LoadOm2ExecutorFromBundleData(holder.model_data.model_data, holder.model_data.model_len,
                                                            0U, load_arg, error_code);
  ASSERT_NE(executor, nullptr);
  EXPECT_EQ(error_code, ge::SUCCESS);
  // 变量设备地址 = 外部 arena 基址 + (logic_addr - 逻辑基址)，初始化数据写入 arena 内
  size_t var_init_count = 0U;
  for (const auto &record : runtime_stub.memcpy_records) {
    if (record.data == weight) {
      ++var_init_count;
      EXPECT_EQ(record.dst, static_cast<void *>(arena.data() + kArenaOffset));
    }
  }
  EXPECT_EQ(var_init_count, 1U);
  gert::Om2RTVarManagerPool::Instance().RemoveManager(4444U);
}

TEST_F(Om2ModelExecutorUt, load_failed_when_internal_weight_missing_in_om2) {
  PrepareOm2File();
  gert::GertBuffer model_buf;
  const std::string om2_path = PathUtils::Join({test_work_dir_, "missing_internal_weight.om2"});
  const std::string so_path = PathUtils::Join({test_work_dir_, "fake_runtime", "libg1_om2.so"});

  gert::ZipArchiveWriter zip_writer(om2_path);
  ASSERT_TRUE(zip_writer.IsMemFileOpened());
  const auto manifest = MakeManifestJson();
  const auto model_meta = MakeModelMetaJson();
  ASSERT_TRUE(zip_writer.WriteBytes("manifest.json", manifest.data(), manifest.size(), false));
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/model_meta.json", model_meta.data(), model_meta.size(), false));
  ASSERT_TRUE(WriteFileToZip(zip_writer, "data/model_0/runtime/libg1_om2.so", so_path, false));
  const auto op_attr = MakeEmptyOpAttrJson();
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/op_attr.json", op_attr.data(), op_attr.size(), false));
  // constants_config 声明了 INTERNAL 常量，但归档中不写入 data/constants/constant_0
  const auto constants_config = MakeConstantsConfigJson();
  ASSERT_TRUE(zip_writer.WriteBytes("data/model_0/model_0_constants_config.json", constants_config.data(),
                                    constants_config.size(), false));
  ASSERT_TRUE(zip_writer.SaveModelData(model_buf, false));

  ModelDataHolder holder;
  holder.model_data.model_data = model_buf.data.get();
  holder.model_data.model_len = model_buf.length;
  holder.model_data.om_path = om2_path;
  holder.shared_buffer = model_buf.data;

  gert::Om2ModelExecutor executor;
  EXPECT_EQ(executor.Load(holder.model_data, MakeOm2LoadArg(), 1U), ACL_ERROR_GE_PARAM_INVALID);
}

TEST_F(Om2ModelExecutorUt, load_om2_data_from_file_multi_scene) {
  PrepareOm2File();

  // 场景1：路径不存在，RealPath 失败
  ModelData invalid_data{};
  EXPECT_EQ(gert::LoadOm2DataFromFile("/non/existent/file.om2", invalid_data), ACL_ERROR_GE_EXEC_MODEL_PATH_INVALID);
  EXPECT_EQ(invalid_data.model_data, nullptr);

  // 场景2：合法 om2 文件
  ModelData valid_data{};
  ASSERT_EQ(gert::LoadOm2DataFromFile(om2_file_path_, valid_data), SUCCESS);
  ASSERT_NE(valid_data.model_data, nullptr);
  EXPECT_GT(valid_data.model_len, 0U);
  EXPECT_FALSE(valid_data.om_path.empty());
  delete[] static_cast<char *>(valid_data.model_data);
  valid_data.model_data = nullptr;
}

TEST_F(Om2ModelExecutorUt, load_om2_executor_from_data_failed_returns_nullptr_and_error_code) {
  std::vector<uint8_t> garbage_data(64U, 0xAB);
  ModelData model_data{};
  model_data.model_data = garbage_data.data();
  model_data.model_len = garbage_data.size();

  ge::Status error_code = SUCCESS;
  const auto load_arg = MakeOm2LoadArg();
  auto executor = gert::LoadOm2ExecutorFromData(model_data, load_arg, error_code);
  EXPECT_EQ(executor, nullptr);
  EXPECT_NE(error_code, SUCCESS);
}

TEST_F(Om2ModelExecutorUt, static_load_does_not_create_dynamic_context) {
  DynamicApiMock dynamic_api;
  auto holder = LoadValidModelData();
  {
    gert::Om2ModelExecutor executor;
    ASSERT_EQ(executor.Load(holder.model_data, MakeOm2LoadArg(), 1U), SUCCESS);
    EXPECT_FALSE(executor.IsDynamicModel());
  }
  EXPECT_EQ(dynamic_api.create_count, 0U);
  EXPECT_EQ(dynamic_api.destroy_count, 0U);
}

TEST_F(Om2ModelExecutorUt, dynamic_plugin_preserves_session_and_owns_allocator_copy_until_destroy) {
  class TestAllocator : public ge::Allocator {
   public:
    ge::MemBlock *Malloc(size_t) override {
      return nullptr;
    }
    void Free(ge::MemBlock *) override {}
  };
  gert::GertModelData data;
  gert::InitGertModelData(data);
  gert::InitGertModelDataUnit(data);
  data.models[0]->execution_type = gert::GertModelExecutionType::kDynamic;
  data.so_bins = std::make_unique<gert::GertModelDataSoBins>();
  gert::RtSession session(123U);
  uint8_t var_arena[16] = {};
  session.SetExternalVar(var_arena, sizeof(var_arena));
  auto &api = gert::Om2DynamicApi::Instance();
  auto destroy = [&api](void *context) { api.Destroy(context); };
  std::unique_ptr<void, decltype(destroy)> context(nullptr, destroy);
  std::weak_ptr<ge::Allocator> allocator_lifetime;
  {
    std::shared_ptr<ge::Allocator> allocator = std::make_shared<TestAllocator>();
    allocator_lifetime = allocator;
    gert::Allocators allocators;
    ASSERT_EQ(allocators.SetAllocator(gert::kOnHost, 0U, allocator), SUCCESS);
    Om2DynamicCreateInput input;
    input.model_data = &data;
    input.rt_session = &session;
    input.external_allocator = &allocators;
    Om2DynamicCreateOutput output;
    ASSERT_EQ(api.Create(input, output), SUCCESS);
    context.reset(output.context);
    ASSERT_NE(context, nullptr);
    EXPECT_EQ(output.external_var_addr, var_arena);
    EXPECT_EQ(output.external_var_size, sizeof(var_arena));
    GertModelLoadConfig config;
    config.struct_size = offsetof(GertModelLoadConfig, dynamic_config) + sizeof(config.dynamic_config) - 1U;
    EXPECT_NE(api.PrepareLoad(context.get(), config), SUCCESS);
    EXPECT_EQ(config.dynamic_config, nullptr);
    config.struct_size = sizeof(config);
    ASSERT_EQ(api.PrepareLoad(context.get(), config), SUCCESS);
    ASSERT_NE(config.dynamic_config, nullptr);
    EXPECT_EQ(config.dynamic_config->rt_session, &session);
    ASSERT_NE(config.external_allocator, nullptr);
    EXPECT_NE(config.external_allocator, &allocators);
    auto *owned_allocators = static_cast<gert::Allocators *>(config.external_allocator);
    EXPECT_EQ(owned_allocators->GetAllocator(gert::kOnHost, 0U), allocator.get());
    ASSERT_NE(config.dynamic_config->shared_libraries, nullptr);
    EXPECT_EQ(config.dynamic_config->shared_libraries->library_num, 0U);
    GertModelRunConfig run_config;
    ASSERT_EQ(api.PrepareRun(context.get(), &allocators, run_config), SUCCESS);
    EXPECT_EQ(run_config.external_allocator, &allocators);
    ASSERT_EQ(api.PrepareRun(context.get(), nullptr, run_config), SUCCESS);
    EXPECT_EQ(run_config.external_allocator, nullptr);
  }
  EXPECT_FALSE(allocator_lifetime.expired());
  context.reset();
  EXPECT_TRUE(allocator_lifetime.expired());
}

TEST_F(Om2ModelExecutorUt, dynamic_plugin_rejects_missing_model_and_host_weight_without_publishing_context) {
  Om2DynamicCreateInput input;
  Om2DynamicCreateOutput output;
  auto &api = gert::Om2DynamicApi::Instance();
  EXPECT_NE(api.Create(input, output), SUCCESS);
  EXPECT_EQ(output.context, nullptr);
  gert::GertModelData data;
  gert::InitGertModelData(data);
  gert::InitGertModelDataUnit(data);
  data.models[0]->execution_type = gert::GertModelExecutionType::kDynamic;
  auto meta = std::make_unique<gert::GertModelDataConstMeta>();
  meta->type = gert::GertMakeStr("INTERNAL");
  meta->placement = gert::GertModelDataConstPlacement::kHost;
  meta->size = 1;
  meta->file_name = gert::GertMakeStr("missing_weight");
  data.models[0]->constants_config->consts.emplace_back(std::move(meta));
  input.model_data = &data;
  EXPECT_NE(api.Create(input, output), SUCCESS);
  EXPECT_EQ(output.context, nullptr);
  api.Destroy(output.context);
}

TEST_F(Om2ModelExecutorUt, dynamic_context_created_before_pbody_and_destroyed_after_unload) {
  DynamicApiMock dynamic_api;
  dynamic_api.trace_file = PathUtils::Join({test_work_dir_, "dynamic_lifecycle.txt"});
  (void)std::remove(dynamic_api.trace_file.c_str());
  ASSERT_EQ(setenv("OM2_CALL_TRACE", dynamic_api.trace_file.c_str(), 1), 0);
  auto holder = LoadValidModelData();
  gert::GertModelData data;
  ASSERT_EQ(gert::DeserializeGertModelData(static_cast<const uint8_t *>(holder.model_data.model_data),
                                           holder.model_data.model_len, &data),
            SUCCESS);
  data.models[0]->execution_type = gert::GertModelExecutionType::kDynamic;
  data.so_bins = std::make_unique<gert::GertModelDataSoBins>();
  uint64_t session_storage = 0U;
  uint64_t allocator_storage = 0U;
  auto load_arg = MakeOm2LoadArg();
  load_arg.rt_session = reinterpret_cast<gert::RtSession *>(&session_storage);
  load_arg.external_allocator = reinterpret_cast<gert::Allocators *>(&allocator_storage);
  {
    gert::Om2ModelExecutor executor;
    ASSERT_EQ(executor.Load(data, load_arg, 1U), SUCCESS);
    EXPECT_TRUE(executor.IsDynamicModel());
    EXPECT_EQ(dynamic_api.input.model_data, &data);
    EXPECT_EQ(dynamic_api.input.rt_session, &session_storage);
    EXPECT_EQ(dynamic_api.input.external_allocator, &allocator_storage);
    EXPECT_EQ(dynamic_api.destroy_count, 0U);
  }
  EXPECT_EQ(dynamic_api.create_count, 1U);
  EXPECT_EQ(dynamic_api.destroy_count, 1U);
  EXPECT_EQ(ReadTraceFile(dynamic_api.trace_file), std::vector<std::string>({"dynamic_create", "dynamic_prepare_load",
                                                                             "create", "unload", "dynamic_destroy"}));
}

// 同一 executor 连续加载两个动态模型：第二次加载只销毁旧的动态 context，新 context 保留至卸载。
// 回归防护：重载前的 Cleanup 若位于创建本次动态 context 之后，会误销毁新 context 并泄漏旧 context。
TEST_F(Om2ModelExecutorUt, reload_dynamic_model_destroys_only_stale_dynamic_context) {
  DynamicApiMock dynamic_api;
  dynamic_api.trace_file = PathUtils::Join({test_work_dir_, "dynamic_reload.txt"});
  (void)std::remove(dynamic_api.trace_file.c_str());
  ASSERT_EQ(setenv("OM2_CALL_TRACE", dynamic_api.trace_file.c_str(), 1), 0);
  auto holder = LoadValidModelData();
  gert::GertModelData data;
  ASSERT_EQ(gert::DeserializeGertModelData(static_cast<const uint8_t *>(holder.model_data.model_data),
                                           holder.model_data.model_len, &data),
            SUCCESS);
  data.models[0]->execution_type = gert::GertModelExecutionType::kDynamic;
  data.so_bins = std::make_unique<gert::GertModelDataSoBins>();
  uint64_t session_storage = 0U;
  uint64_t allocator_storage = 0U;
  auto load_arg = MakeOm2LoadArg();
  load_arg.rt_session = reinterpret_cast<gert::RtSession *>(&session_storage);
  load_arg.external_allocator = reinterpret_cast<gert::Allocators *>(&allocator_storage);
  {
    gert::Om2ModelExecutor executor;
    ASSERT_EQ(executor.Load(data, load_arg, 1U), SUCCESS);
    EXPECT_TRUE(executor.IsDynamicModel());
    ASSERT_EQ(dynamic_api.create_count, 1U);
    ASSERT_EQ(dynamic_api.destroy_count, 0U);

    // 第二次加载动态模型：卸载旧模型时只销毁旧 context，新 context 保留给新模型
    ASSERT_EQ(executor.Load(data, load_arg, 1U), SUCCESS);
    EXPECT_TRUE(executor.IsDynamicModel());
    EXPECT_EQ(dynamic_api.create_count, 2U);
    EXPECT_EQ(dynamic_api.destroy_count, 1U);
    EXPECT_EQ(ReadTraceFile(dynamic_api.trace_file),
              std::vector<std::string>({"dynamic_create", "dynamic_prepare_load", "create", "unload", "dynamic_destroy",
                                        "dynamic_create", "dynamic_prepare_load", "create"}));
  }
  // executor 析构时销毁第二个 context
  EXPECT_EQ(dynamic_api.destroy_count, 2U);
}

TEST_F(Om2ModelExecutorUt, dynamic_prepare_load_failure_destroys_context_without_calling_pbody) {
  DynamicApiMock dynamic_api;
  dynamic_api.load_status = FAILED;
  dynamic_api.trace_file = PathUtils::Join({test_work_dir_, "dynamic_load_failure.txt"});
  (void)std::remove(dynamic_api.trace_file.c_str());
  ASSERT_EQ(setenv("OM2_CALL_TRACE", dynamic_api.trace_file.c_str(), 1), 0);
  auto holder = LoadValidModelData();
  gert::GertModelData data;
  ASSERT_EQ(gert::DeserializeGertModelData(static_cast<const uint8_t *>(holder.model_data.model_data),
                                           holder.model_data.model_len, &data),
            SUCCESS);
  data.models[0]->execution_type = gert::GertModelExecutionType::kDynamic;
  {
    gert::Om2ModelExecutor executor;
    EXPECT_NE(executor.Load(data, MakeOm2LoadArg(), 1U), SUCCESS);
    EXPECT_EQ(dynamic_api.destroy_count, 1U);
  }
  EXPECT_EQ(dynamic_api.destroy_count, 1U);
  EXPECT_EQ(ReadTraceFile(dynamic_api.trace_file),
            std::vector<std::string>({"dynamic_create", "dynamic_prepare_load", "dynamic_destroy"}));
}

TEST_F(Om2ModelExecutorUt, dynamic_create_failure_does_not_load_pbody_or_destroy_missing_context) {
  DynamicApiMock dynamic_api;
  dynamic_api.create_status = FAILED;
  dynamic_api.trace_file = PathUtils::Join({test_work_dir_, "dynamic_create_failure.txt"});
  (void)std::remove(dynamic_api.trace_file.c_str());
  ASSERT_EQ(setenv("OM2_CALL_TRACE", dynamic_api.trace_file.c_str(), 1), 0);
  auto holder = LoadValidModelData();
  gert::GertModelData data;
  ASSERT_EQ(gert::DeserializeGertModelData(static_cast<const uint8_t *>(holder.model_data.model_data),
                                           holder.model_data.model_len, &data),
            SUCCESS);
  data.models[0]->execution_type = gert::GertModelExecutionType::kDynamic;
  {
    gert::Om2ModelExecutor executor;
    EXPECT_NE(executor.Load(data, MakeOm2LoadArg(), 1U), SUCCESS);
  }
  EXPECT_EQ(dynamic_api.create_count, 1U);
  EXPECT_EQ(dynamic_api.destroy_count, 0U);
  EXPECT_EQ(ReadTraceFile(dynamic_api.trace_file), std::vector<std::string>({"dynamic_create"}));
}

TEST_F(Om2ModelExecutorUt, run_allocator_passed_to_sync_and_async_model_calls) {
  EnvValueGuard allocator_guard("OM2_EXPECT_RUN_ALLOCATOR");
  DynamicApiMock dynamic_api;
  uint64_t first_storage = 0U;
  uint64_t second_storage = 0U;
  auto *first = reinterpret_cast<gert::Allocators *>(&first_storage);
  auto *second = reinterpret_cast<gert::Allocators *>(&second_storage);
  auto holder = LoadValidModelData();
  gert::GertModelData data;
  ASSERT_EQ(gert::DeserializeGertModelData(static_cast<const uint8_t *>(holder.model_data.model_data),
                                           holder.model_data.model_len, &data),
            SUCCESS);
  data.models[0]->execution_type = gert::GertModelExecutionType::kDynamic;
  gert::Om2ModelExecutor executor;
  ASSERT_EQ(executor.Load(data, MakeOm2LoadArg(), 1U), SUCCESS);
  std::vector<gert::Tensor> input_tensors;
  std::vector<gert::Tensor> output_tensors;
  std::vector<gert::Tensor *> inputs;
  std::vector<gert::Tensor *> outputs;
  ConstructIoTensors(input_tensors, output_tensors, inputs, outputs);
  for (auto *allocator : {first, second, static_cast<gert::Allocators *>(nullptr)}) {
    ASSERT_EQ(setenv("OM2_EXPECT_RUN_ALLOCATOR", PtrToHexString(allocator).c_str(), 1), 0);
    gert::Om2ModelRunArg run_arg;
    run_arg.external_allocator = allocator;
    EXPECT_EQ(executor.Run(inputs, outputs, run_arg), SUCCESS);
    EXPECT_EQ(executor.RunAsync(nullptr, inputs, outputs, run_arg), SUCCESS);
  }
  EXPECT_EQ(dynamic_api.run_count, 6U);
}

TEST_F(Om2ModelExecutorUt, static_run_allocator_passed_to_sync_and_async_model_calls) {
  EnvValueGuard allocator_guard("OM2_EXPECT_RUN_ALLOCATOR");
  DynamicApiMock dynamic_api;
  uint64_t first_storage = 0U;
  uint64_t second_storage = 0U;
  auto *first = reinterpret_cast<gert::Allocators *>(&first_storage);
  auto *second = reinterpret_cast<gert::Allocators *>(&second_storage);
  auto holder = LoadValidModelData();
  gert::GertModelData data;
  ASSERT_EQ(gert::DeserializeGertModelData(static_cast<const uint8_t *>(holder.model_data.model_data),
                                           holder.model_data.model_len, &data),
            SUCCESS);
  gert::Om2ModelExecutor executor;
  ASSERT_EQ(executor.Load(data, MakeOm2LoadArg(), 1U), SUCCESS);
  std::vector<gert::Tensor> input_tensors;
  std::vector<gert::Tensor> output_tensors;
  std::vector<gert::Tensor *> inputs;
  std::vector<gert::Tensor *> outputs;
  ConstructIoTensors(input_tensors, output_tensors, inputs, outputs);
  for (auto *allocator : {first, second, static_cast<gert::Allocators *>(nullptr)}) {
    ASSERT_EQ(setenv("OM2_EXPECT_RUN_ALLOCATOR", PtrToHexString(allocator).c_str(), 1), 0);
    gert::Om2ModelRunArg run_arg;
    run_arg.external_allocator = allocator;
    EXPECT_EQ(executor.Run(inputs, outputs, run_arg), SUCCESS);
    EXPECT_EQ(executor.RunAsync(nullptr, inputs, outputs, run_arg), SUCCESS);
  }
  EXPECT_EQ(dynamic_api.create_count, 0U);
  EXPECT_EQ(dynamic_api.run_count, 0U);
}

TEST_F(Om2ModelExecutorUt, static_load_preserves_allocator_copy_until_model_destruction) {
  class TestAllocator : public ge::Allocator {
   public:
    ge::MemBlock *Malloc(size_t) override {
      return nullptr;
    }
    void Free(ge::MemBlock *) override {}
  };
  EnvValueGuard guard("OM2_EXPECT_LOAD_ALLOCATOR_COPY");
  DynamicApiMock dynamic_api;
  auto holder = LoadValidModelData();
  std::weak_ptr<ge::Allocator> lifetime;
  {
    gert::Om2ModelExecutor executor;
    {
      std::shared_ptr<ge::Allocator> allocator = std::make_shared<TestAllocator>();
      lifetime = allocator;
      gert::Allocators allocators;
      ASSERT_EQ(allocators.SetAllocator(gert::kOnHost, 0U, allocator), SUCCESS);
      auto load_arg = MakeOm2LoadArg();
      load_arg.external_allocator = &allocators;
      ASSERT_EQ(setenv("OM2_EXPECT_LOAD_ALLOCATOR_COPY", PtrToHexString(&allocators).c_str(), 1), 0);
      ASSERT_EQ(executor.Load(holder.model_data, load_arg, 1U), SUCCESS);
      EXPECT_FALSE(executor.IsDynamicModel());
    }
    EXPECT_FALSE(lifetime.expired());
  }
  EXPECT_TRUE(lifetime.expired());
  EXPECT_EQ(dynamic_api.create_count, 0U);
}

TEST_F(Om2ModelExecutorUt, dynamic_plugin_owns_online_session_and_ignores_old_root_tail) {
  gert::GertModelData data;
  gert::InitGertModelData(data);
  gert::InitGertModelDataUnit(data);
  data.online_prepare_data = std::make_shared<gert::Om2OnlinePrepareData>();
  auto &api = gert::Om2DynamicApi::Instance();
  for (const bool old_root : {true, false}) {
    data.struct_size = old_root ? offsetof(gert::GertModelData, online_prepare_data) : sizeof(data);
    Om2DynamicCreateInput input;
    input.model_data = &data;
    input.session_id = 123U;
    input.runtime_context_valid = 1U;
    Om2DynamicCreateOutput output;
    ASSERT_EQ(api.Create(input, output), SUCCESS);
    auto destroy = [&api](void *context) { api.Destroy(context); };
    std::unique_ptr<void, decltype(destroy)> context(output.context, destroy);
    GertModelLoadConfig config;
    ASSERT_EQ(api.PrepareLoad(context.get(), config), SUCCESS);
    ASSERT_NE(config.dynamic_config, nullptr);
    auto *session = static_cast<gert::RtSession *>(config.dynamic_config->rt_session);
    if (old_root) {
      EXPECT_EQ(session, nullptr);
    } else {
      ASSERT_NE(session, nullptr);
      EXPECT_EQ(session->GetSessionId(), 123U);
      EXPECT_EQ(session->GetVarManager(), nullptr);
      EXPECT_NE(session->GetStreamAllocator(), nullptr);
    }
  }
}

TEST_F(Om2ModelExecutorUt, dynamic_plugin_requires_valid_runtime_context_for_online_preparation) {
  gert::GertModelData data;
  gert::InitGertModelData(data);
  gert::InitGertModelDataUnit(data);
  data.online_prepare_data = std::make_shared<gert::Om2OnlinePrepareData>();
  Om2DynamicCreateInput input;
  input.model_data = &data;
  Om2DynamicCreateOutput output;
  EXPECT_NE(gert::Om2DynamicApi::Instance().Create(input, output), SUCCESS);
  EXPECT_EQ(output.context, nullptr);
}

TEST_F(Om2ModelExecutorUt, run_rejects_input_smaller_than_model_size) {
  auto holder = MakeIoSizeArchiveModelData("input_small", 1024U, 4U);
  gert::Om2ModelExecutor executor;
  ASSERT_EQ(executor.Load(holder.model_data, MakeOm2LoadArg(), 1U), SUCCESS);

  std::vector<gert::Tensor> input_tensors;
  std::vector<gert::Tensor> output_tensors;
  std::vector<gert::Tensor *> inputs;
  std::vector<gert::Tensor *> outputs;
  // 用户输入为 96 字节，比模型要求的 1024 字节小 64 字节以上
  ConstructIoTensorsWithSize(input_tensors, output_tensors, inputs, outputs, 96U, 128U);
  (void)ErrorManager::GetInstance().GetErrorMessage();
  EXPECT_EQ(executor.Run(inputs, outputs, gert::Om2ModelRunArg{}), ACL_ERROR_GE_PARAM_INVALID);
  EXPECT_EQ(executor.RunAsync(nullptr, inputs, outputs, gert::Om2ModelRunArg{}), ACL_ERROR_GE_PARAM_INVALID);
  // 输入偏小时上报输入错误码
  EXPECT_NE(ErrorManager::GetInstance().GetErrorMessage().find("E13025"), std::string::npos);
  EXPECT_EQ(executor.GetStepId(), 0U);
}

TEST_F(Om2ModelExecutorUt, run_rejects_output_smaller_than_model_size) {
  auto holder = MakeIoSizeArchiveModelData("output_small", 0U, 1024U);
  gert::Om2ModelExecutor executor;
  ASSERT_EQ(executor.Load(holder.model_data, MakeOm2LoadArg(), 1U), SUCCESS);

  std::vector<gert::Tensor> input_tensors;
  std::vector<gert::Tensor> output_tensors;
  std::vector<gert::Tensor *> inputs;
  std::vector<gert::Tensor *> outputs;
  ConstructIoTensorsWithSize(input_tensors, output_tensors, inputs, outputs, 128U, 96U);
  (void)ErrorManager::GetInstance().GetErrorMessage();
  EXPECT_EQ(executor.Run(inputs, outputs, gert::Om2ModelRunArg{}), ACL_ERROR_GE_PARAM_INVALID);
  EXPECT_EQ(executor.RunAsync(nullptr, inputs, outputs, gert::Om2ModelRunArg{}), ACL_ERROR_GE_PARAM_INVALID);
  // 输出偏小时上报输出错误码，而不是输入错误码
  const std::string error_message = ErrorManager::GetInstance().GetErrorMessage();
  EXPECT_NE(error_message.find("E13031"), std::string::npos);
  EXPECT_EQ(error_message.find("E13025"), std::string::npos);
  EXPECT_EQ(executor.GetStepId(), 0U);
}

TEST_F(Om2ModelExecutorUt, run_accepts_user_size_within_align_tolerance_or_bigger) {
  auto holder = MakeIoSizeArchiveModelData("tolerance", 1024U, 1024U);
  gert::Om2ModelExecutor executor;
  ASSERT_EQ(executor.Load(holder.model_data, MakeOm2LoadArg(), 1U), SUCCESS);

  std::vector<gert::Tensor> input_tensors;
  std::vector<gert::Tensor> output_tensors;
  std::vector<gert::Tensor *> inputs;
  std::vector<gert::Tensor *> outputs;
  // 比模型大小少 32 字节，在 64 字节的对齐容差内
  ConstructIoTensorsWithSize(input_tensors, output_tensors, inputs, outputs, 992U, 992U);
  EXPECT_EQ(executor.Run(inputs, outputs, gert::Om2ModelRunArg{}), SUCCESS);
  // 比模型大小更大，只告警不拦截
  ConstructIoTensorsWithSize(input_tensors, output_tensors, inputs, outputs, 4096U, 4096U);
  EXPECT_EQ(executor.Run(inputs, outputs, gert::Om2ModelRunArg{}), SUCCESS);
  EXPECT_EQ(executor.GetStepId(), 2U);
}

TEST_F(Om2ModelExecutorUt, run_skips_size_check_for_dynamic_gear_model) {
  // 动态分档模型记录的是最大档的大小，用户按实际档位传入更小的 buffer 时不能拦截
  std::string model_meta = MakeModelMetaJsonWithDynamicBatch();
  const std::string size_field = R"("size": 0)";
  for (auto pos = model_meta.find(size_field); pos != std::string::npos; pos = model_meta.find(size_field)) {
    model_meta.replace(pos, size_field.size(), R"("size": 4096)");
  }
  auto holder = MakeArchiveModelData("dynamic_gear_size", model_meta);
  gert::Om2ModelExecutor executor;
  ASSERT_EQ(executor.Load(holder.model_data, MakeOm2LoadArg(), 1U), SUCCESS);
  // 该归档只有 1 个输入，假模型 SO 的个数校验不匹配，这里固定执行结果为成功
  setenv("OM2_FAKE_RUN_RET", "0", 1);

  std::vector<gert::Tensor> input_tensors;
  std::vector<gert::Tensor> output_tensors;
  std::vector<gert::Tensor *> inputs;
  std::vector<gert::Tensor *> outputs;
  input_tensors.resize(1);
  output_tensors.resize(1);
  TensorCheckUtils::ConstructGertTensor(input_tensors[0], {16}, DataType::DT_FLOAT, Format::FORMAT_ND);
  TensorCheckUtils::ConstructGertTensor(output_tensors[0], {16}, DataType::DT_FLOAT, Format::FORMAT_ND);
  inputs = {&input_tensors[0]};
  outputs = {&output_tensors[0]};
  EXPECT_EQ(executor.Run(inputs, outputs, gert::Om2ModelRunArg{}), SUCCESS);
  EXPECT_EQ(executor.RunAsync(nullptr, inputs, outputs, gert::Om2ModelRunArg{}), SUCCESS);
}

// 与 V1（DavinciModel::CheckUserAndModelSize）一致：输入、输出 size 为 0 均不豁免，模型所需大小超过对齐容差（64 字节）
// 时按大小校验报错；host 输入与 device 输入口径相同。输出偏小上报输出的 E13031
TEST_F(Om2ModelExecutorUt, run_rejects_zero_user_size_when_model_size_exceeds_align_tolerance) {
  auto holder = MakeIoSizeArchiveModelData("zero_user_size", 1024U, 1024U);
  gert::Om2ModelExecutor executor;
  ASSERT_EQ(executor.Load(holder.model_data, MakeOm2LoadArg(), 1U), SUCCESS);

  std::vector<gert::Tensor> input_tensors;
  std::vector<gert::Tensor> output_tensors;
  std::vector<gert::Tensor *> inputs;
  std::vector<gert::Tensor *> outputs;
  ConstructIoTensorsWithSize(input_tensors, output_tensors, inputs, outputs, 1024U, 1024U);
  input_tensors[0].MutableTensorData().SetSize(0U);
  (void)ErrorManager::GetInstance().GetErrorMessage();
  EXPECT_EQ(executor.Run(inputs, outputs, gert::Om2ModelRunArg{}), ACL_ERROR_GE_PARAM_INVALID);
  EXPECT_EQ(executor.RunAsync(nullptr, inputs, outputs, gert::Om2ModelRunArg{}), ACL_ERROR_GE_PARAM_INVALID);
  EXPECT_NE(ErrorManager::GetInstance().GetErrorMessage().find("E13025"), std::string::npos);
  input_tensors[0].SetPlacement(gert::kOnHost);
  EXPECT_EQ(executor.Run(inputs, outputs, gert::Om2ModelRunArg{}), ACL_ERROR_GE_PARAM_INVALID);
  EXPECT_EQ(executor.GetStepId(), 0U);
  // 输出地址有效但 size 为 0 同样拦截，上报输出的 E13031
  input_tensors[0].MutableTensorData().SetSize(1024U);
  output_tensors[0].MutableTensorData().SetSize(0U);
  (void)ErrorManager::GetInstance().GetErrorMessage();
  EXPECT_EQ(executor.Run(inputs, outputs, gert::Om2ModelRunArg{}), ACL_ERROR_GE_PARAM_INVALID);
  EXPECT_EQ(executor.RunAsync(nullptr, inputs, outputs, gert::Om2ModelRunArg{}), ACL_ERROR_GE_PARAM_INVALID);
  EXPECT_NE(ErrorManager::GetInstance().GetErrorMessage().find("E13031"), std::string::npos);
  // 输出地址为空且 size 为 0（异步执行未分配输出）同样拦截
  (void)output_tensors[0].MutableTensorData().SetAddr(nullptr, nullptr);
  EXPECT_EQ(executor.Run(inputs, outputs, gert::Om2ModelRunArg{}), ACL_ERROR_GE_PARAM_INVALID);
  EXPECT_EQ(executor.GetStepId(), 0U);
}

// 模型所需大小不超过对齐容差（64 字节）时，用户 size 为 0 放行，与 V1 一致
TEST_F(Om2ModelExecutorUt, run_accepts_zero_user_size_when_model_size_within_align_tolerance) {
  auto holder = MakeIoSizeArchiveModelData("zero_user_size_small", 32U, 32U);
  gert::Om2ModelExecutor executor;
  ASSERT_EQ(executor.Load(holder.model_data, MakeOm2LoadArg(), 1U), SUCCESS);

  std::vector<gert::Tensor> input_tensors;
  std::vector<gert::Tensor> output_tensors;
  std::vector<gert::Tensor *> inputs;
  std::vector<gert::Tensor *> outputs;
  ConstructIoTensorsWithSize(input_tensors, output_tensors, inputs, outputs, 32U, 32U);
  input_tensors[0].MutableTensorData().SetSize(0U);
  output_tensors[0].MutableTensorData().SetSize(0U);
  EXPECT_EQ(executor.Run(inputs, outputs, gert::Om2ModelRunArg{}), SUCCESS);
  EXPECT_EQ(executor.RunAsync(nullptr, inputs, outputs, gert::Om2ModelRunArg{}), SUCCESS);
  EXPECT_EQ(executor.GetStepId(), 2U);
}

// 与 V1（DavinciModel::CheckHostPlacementZeroCopyMemory）一致：外置工作内存只覆盖 work_size - zero_copy_size 时，
// 只拒绝数据需要落进零拷贝区的 host 输入。执行器加载时把 reuse_zero_copy 置位传给模型 SO，由模型 SO 的入口检查
// 按输入类型拒绝；地址固定的 host 输入落在普通 FM 区，不受影响。
TEST_F(Om2ModelExecutorUt, load_sets_reuse_zero_copy_when_external_work_memory_excludes_zero_copy) {
  auto holder = MakeArchiveModelData("host_input_external_short", MakeModelMetaJsonWithZeroCopySize());
  gert::Om2ModelExecutor executor;
  auto load_arg = MakeOm2LoadArg();
  load_arg.work_ptr = reinterpret_cast<void *>(0x12345);
  load_arg.work_size = 1024U;  // == work_size(2048) - zero_copy_size(1024)
  EnvValueGuard guard("OM2_EXPECT_REUSE_ZERO_COPY");
  ASSERT_EQ(setenv("OM2_EXPECT_REUSE_ZERO_COPY", "1", 1), 0);
  ASSERT_EQ(executor.Load(holder.model_data, load_arg, 1U), SUCCESS);
}

TEST_F(Om2ModelExecutorUt, load_keeps_reuse_zero_copy_when_external_work_memory_covers_total_size) {
  auto holder = MakeArchiveModelData("host_input_external_full", MakeModelMetaJsonWithZeroCopySize());
  gert::Om2ModelExecutor executor;
  auto load_arg = MakeOm2LoadArg();
  load_arg.work_ptr = reinterpret_cast<void *>(0x12345);
  load_arg.work_size = 2048U;  // == work_size，零拷贝区有内存背书
  EnvValueGuard guard("OM2_EXPECT_REUSE_ZERO_COPY");
  ASSERT_EQ(setenv("OM2_EXPECT_REUSE_ZERO_COPY", "0", 1), 0);
  ASSERT_EQ(executor.Load(holder.model_data, load_arg, 1U), SUCCESS);

  std::vector<gert::Tensor> input_tensors;
  std::vector<gert::Tensor> output_tensors;
  std::vector<gert::Tensor *> inputs;
  std::vector<gert::Tensor *> outputs;
  ConstructIoTensorsWithSize(input_tensors, output_tensors, inputs, outputs, 128U, 128U);
  input_tensors[0].SetPlacement(gert::kOnHost);
  EXPECT_EQ(executor.Run(inputs, outputs, gert::Om2ModelRunArg{}), SUCCESS);
  EXPECT_EQ(executor.RunAsync(nullptr, inputs, outputs, gert::Om2ModelRunArg{}), SUCCESS);
  EXPECT_EQ(executor.GetStepId(), 2U);
}

// 工作内存由模型 SO 自己申请时包含零拷贝区，host 输入不受影响
TEST_F(Om2ModelExecutorUt, run_accepts_host_input_when_work_memory_is_model_owned) {
  auto holder = MakeArchiveModelData("host_input_model_owned", MakeModelMetaJsonWithZeroCopySize());
  gert::Om2ModelExecutor executor;
  ASSERT_EQ(executor.Load(holder.model_data, MakeOm2LoadArg(), 1U), SUCCESS);

  std::vector<gert::Tensor> input_tensors;
  std::vector<gert::Tensor> output_tensors;
  std::vector<gert::Tensor *> inputs;
  std::vector<gert::Tensor *> outputs;
  ConstructIoTensorsWithSize(input_tensors, output_tensors, inputs, outputs, 128U, 128U);
  input_tensors[0].SetPlacement(gert::kOnHost);
  EXPECT_EQ(executor.Run(inputs, outputs, gert::Om2ModelRunArg{}), SUCCESS);
  EXPECT_EQ(executor.RunAsync(nullptr, inputs, outputs, gert::Om2ModelRunArg{}), SUCCESS);
  EXPECT_EQ(executor.GetStepId(), 2U);
}

// 外置工作内存切换基址后，模型 SO 仍按加载期地址搬运 host 输入，原缓冲区可能已被回收，执行前拒绝 host 输入
TEST_F(Om2ModelExecutorUt, run_rejects_host_input_after_fm_base_refresh_with_external_work_memory) {
  auto holder = MakeArchiveModelData("host_input_external_refreshed", MakeModelMetaJsonWithZeroCopySize());
  gert::Om2ModelExecutor executor;
  auto load_arg = MakeOm2LoadArg();
  load_arg.work_ptr = reinterpret_cast<void *>(0x12345);
  load_arg.work_size = 2048U;
  ASSERT_EQ(executor.Load(holder.model_data, load_arg, 1U), SUCCESS);
  ASSERT_EQ(executor.UpdateFmMemBases(static_cast<uintptr_t>(0x22222U), 2048U), SUCCESS);

  std::vector<gert::Tensor> input_tensors;
  std::vector<gert::Tensor> output_tensors;
  std::vector<gert::Tensor *> inputs;
  std::vector<gert::Tensor *> outputs;
  ConstructIoTensorsWithSize(input_tensors, output_tensors, inputs, outputs, 128U, 128U);
  input_tensors[0].SetPlacement(gert::kOnHost);
  (void)ErrorManager::GetInstance().GetErrorMessage();
  EXPECT_EQ(executor.Run(inputs, outputs, gert::Om2ModelRunArg{}), ACL_ERROR_GE_PARAM_INVALID);
  EXPECT_EQ(executor.RunAsync(nullptr, inputs, outputs, gert::Om2ModelRunArg{}), ACL_ERROR_GE_PARAM_INVALID);
  EXPECT_NE(ErrorManager::GetInstance().GetErrorMessage().find("E13025"), std::string::npos);
  EXPECT_EQ(executor.GetStepId(), 0U);
}

}  // namespace ge
