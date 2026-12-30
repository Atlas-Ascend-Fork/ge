/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef GE_TESTS_OM2_COMPILE_STUB_H_
#define GE_TESTS_OM2_COMPILE_STUB_H_

#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <gtest/gtest.h>
#include <mockcpp/mockcpp.hpp>
#include "common/helper/om2/om2_utils.h"
#include "framework/common/gert_model_data_utils.h"

namespace ge {
namespace om2_test {
inline void GetGeneratedSource(const gert::GertModelData &data, std::string_view name, std::string_view &source) {
  ASSERT_EQ(data.models.size(), 1U);
  ASSERT_NE(data.models[0], nullptr);
  ASSERT_NE(data.models[0]->runtime, nullptr);
  const auto &artifacts = data.models[0]->runtime->source_artifacts;
  const auto file = std::find_if(artifacts.cbegin(), artifacts.cend(), [name](const auto &artifact) {
    return std::string_view(gert::GertGetStr(artifact.file_name)) == name;
  });
  ASSERT_NE(file, artifacts.cend()) << "Missing generated artifact " << name;
  ASSERT_NE(file->data, nullptr);
  ASSERT_GT(file->data_size, 0U);
  source = std::string_view(reinterpret_cast<const char *>(file->data.get()), file->data_size);
}

inline void GetGeneratedProgramBodySource(const gert::GertModelData &data, std::string_view &source) {
  ASSERT_EQ(data.models.size(), 1U);
  ASSERT_NE(data.models[0], nullptr);
  ASSERT_NE(data.models[0]->runtime, nullptr);
  const auto &artifacts = data.models[0]->runtime->source_artifacts;
  const auto body = std::find_if(artifacts.cbegin(), artifacts.cend(), [](const auto &artifact) {
    constexpr std::string_view suffix = "_program_body.cpp";
    const std::string_view name = gert::GertGetStr(artifact.file_name);
    return name.size() >= suffix.size() && name.substr(name.size() - suffix.size()) == suffix;
  });
  ASSERT_NE(body, artifacts.cend()) << "Missing generated program body";
  ASSERT_NE(body->data, nullptr);
  ASSERT_GT(body->data_size, 0U);
  source = std::string_view(reinterpret_cast<const char *>(body->data.get()), body->data_size);
  ASSERT_NE(source.find("#include \"runtime/om2_dyn_runtime_api.h\""), std::string_view::npos);
  ASSERT_NE(source.find("kModelPlan"), std::string_view::npos);
  EXPECT_EQ(source.find("GertModelRunAsync("), std::string_view::npos);
}

inline void GetGeneratedRuntimeSource(const gert::GertModelData &data, std::string_view &source) {
  std::string_view model;
  ASSERT_NO_FATAL_FAILURE(GetGeneratedProgramBodySource(data, model));
  ASSERT_NO_FATAL_FAILURE(GetGeneratedSource(data, "runtime/om2_dyn_runtime.cc", source));
  ASSERT_NE(source.find("#include \"runtime/om2_dyn_runtime_internal.h\""), std::string_view::npos);
  ASSERT_NE(source.find("aclError RuntimeImpl::RunAsync("), std::string_view::npos);
  for (const auto api : {"GertModelLoad(", "GertModelRunAsync(", "GertModelRun(", "GertModelUnload("}) {
    EXPECT_NE(source.find(std::string("extern \"C\" OM2_EXPORT int32_t ") + api), std::string_view::npos);
  }
}

inline void GetRuntimeFunctionSource(std::string_view core, std::string_view signature, std::string_view &function) {
  const auto begin = core.find(signature);
  ASSERT_NE(begin, std::string_view::npos) << signature;
  const auto end = core.find("\n}\n", begin);
  ASSERT_NE(end, std::string_view::npos) << signature;
  function = core.substr(begin, end + 2U - begin);
}

inline void ExpectRuntimeSourceOrder(std::string_view source, std::initializer_list<std::string_view> sequence) {
  size_t cursor = 0U;
  for (const auto token : sequence) {
    const auto position = source.find(token, cursor);
    ASSERT_NE(position, std::string_view::npos) << token;
    cursor = position + token.size();
  }
}

inline void ExpectRunPreparationOrder(std::string_view core) {
  std::string_view load;
  ASSERT_NO_FATAL_FAILURE(GetRuntimeFunctionSource(core, "RuntimeImpl::Load(", load));
  EXPECT_NE(load.find("Om2IsLogEnable(DLOG_INFO)"), std::string_view::npos);
  EXPECT_NE(load.find("Om2IsLogEnable(DLOG_DEBUG)"), std::string_view::npos);
  std::string_view prepare;
  ASSERT_NO_FATAL_FAILURE(GetRuntimeFunctionSource(core, "RuntimeImpl::PrepareRunStream(", prepare));
  EXPECT_EQ(prepare.find("Om2IsLogEnable("), std::string_view::npos);
  ASSERT_NO_FATAL_FAILURE(ExpectRuntimeSourceOrder(
      prepare,
      {"BindRunStream(", "#if defined(OM2_RUNTIME_DETERMINISTIC_LEVEL)", "aclrtSetSysParamOpt(",
       "ACL_OPT_DETERMINISTIC", "OM2_RUNTIME_DETERMINISTIC_LEVEL", "aclrtCtxSetSysParamOpt(", "ACL_OPT_DETERMINISTIC",
       "OM2_RUNTIME_DETERMINISTIC_LEVEL", "#if defined(OM2_RUNTIME_CUBE_CORES)", "aclrtSetStreamResLimit(",
       "ACL_RT_DEV_RES_CUBE_CORE", "OM2_RUNTIME_CUBE_CORES", "#if defined(OM2_RUNTIME_VECTOR_CORES)",
       "aclrtSetStreamResLimit(", "ACL_RT_DEV_RES_VECTOR_CORE", "OM2_RUNTIME_VECTOR_CORES"}));
}

inline void ExpectStreamCoreRunOrder(std::string_view core) {
  ASSERT_NO_FATAL_FAILURE(ExpectRunPreparationOrder(core));
  std::string_view run;
  ASSERT_NO_FATAL_FAILURE(GetRuntimeFunctionSource(core, "RuntimeImpl::RunAsync(", run));
  EXPECT_EQ(run.find("Om2IsLogEnable("), std::string_view::npos);
  ASSERT_NO_FATAL_FAILURE(ExpectRuntimeSourceOrder(
      run, {"ValidateRunConfig(", "GetExternalAllocator(", "PrepareRunStream(", "aclrtUseStreamResInCurrentThread(",
            "StreamCoreLimitGuard ", "->report_run_info_preprocess(", "BindRunValues(", "exec_ops_->main(", "}",
            "aclrtSynchronizeStreamWithTimeout(", "ClearRunValues(", "->report_run_info_postprocess("}));
  const auto validation = run.find("ValidateRunConfig(");
  ASSERT_NE(validation, std::string_view::npos);
  EXPECT_EQ(run.find("ValidateRunConfig(", validation + 1U), std::string_view::npos);
  const auto guard = core.find("~StreamCoreLimitGuard(");
  ASSERT_NE(guard, std::string_view::npos);
  const auto end = core.find("};", guard);
  ASSERT_NE(end, std::string_view::npos);
  EXPECT_NE(core.substr(guard, end - guard).find("aclrtUnuseStreamResInCurrentThread("), std::string_view::npos);
}

inline void ExpectStreamCoreLimitSource(const gert::GertModelData &data, const int32_t cube, const int32_t vector) {
  std::string_view source;
  ASSERT_NO_FATAL_FAILURE(GetGeneratedSource(data, "runtime/om2_dyn_runtime_internal.h", source));
  std::string_view core;
  ASSERT_NO_FATAL_FAILURE(GetGeneratedRuntimeSource(data, core));
  EXPECT_EQ(source.find("#define OM2_RUNTIME_CUBE_CORES ") != std::string_view::npos, cube > 0);
  EXPECT_EQ(source.find("#define OM2_RUNTIME_VECTOR_CORES ") != std::string_view::npos, vector > 0);
  if (cube <= 0 && vector <= 0) {
    return;
  }
  ASSERT_NO_FATAL_FAILURE(ExpectStreamCoreRunOrder(core));
  EXPECT_NE(core.find("#if defined(OM2_RUNTIME_CUBE_CORES) || defined(OM2_RUNTIME_VECTOR_CORES)"),
            std::string_view::npos);
  if (cube > 0) {
    EXPECT_NE(source.find("#define OM2_RUNTIME_CUBE_CORES " + std::to_string(cube) + "U\n"), std::string_view::npos);
    EXPECT_NE(core.find("#if defined(OM2_RUNTIME_CUBE_CORES)\n"), std::string_view::npos);
  }
  if (vector > 0) {
    EXPECT_NE(source.find("#define OM2_RUNTIME_VECTOR_CORES " + std::to_string(vector) + "U\n"),
              std::string_view::npos);
    EXPECT_NE(core.find("#if defined(OM2_RUNTIME_VECTOR_CORES)\n"), std::string_view::npos);
  }
}

inline void ExpectDeterministicSource(const gert::GertModelData &data, const std::optional<int32_t> level) {
  std::string_view source;
  ASSERT_NO_FATAL_FAILURE(GetGeneratedSource(data, "runtime/om2_dyn_runtime_internal.h", source));
  std::string_view core;
  ASSERT_NO_FATAL_FAILURE(GetGeneratedRuntimeSource(data, core));
  if (!level.has_value()) {
    EXPECT_EQ(source.find("#define OM2_RUNTIME_DETERMINISTIC_LEVEL "), std::string_view::npos);
    return;
  }
  EXPECT_NE(source.find("#define OM2_RUNTIME_DETERMINISTIC_LEVEL " + std::to_string(*level) + "LL\n"),
            std::string_view::npos);
  ASSERT_NO_FATAL_FAILURE(ExpectStreamCoreRunOrder(core));
}

// Assembly tests retain collection, code generation and source publication. Only the
// compiler boundary returns a placeholder; these bytes must never be loaded as an SO.
class Om2CompileStub {
 public:
  explicit Om2CompileStub(bool expect_compile = true, Status compile_status = SUCCESS) {
    if (expect_compile && compile_status != SUCCESS) {
      MOCKER(Om2Utils::CompileGeneratedCppToSo).expects(once()).will(returnValue(compile_status));
    } else if (expect_compile) {
      MOCKER(Om2Utils::CompileGeneratedCppToSo).expects(once()).will(invoke(Compile));
    } else {
      MOCKER(Om2Utils::CompileGeneratedCppToSo).expects(never());
    }
  }
  ~Om2CompileStub() {
    EXPECT_NO_THROW(GlobalMockObject::verify());
    GlobalMockObject::reset();
  }

 private:
  static Status Compile(const std::vector<gert::GertModelDataFile> &artifacts, const Om2CompileInfo &info,
                        gert::GertModelDataFile &so, const bool is_release) {
    EXPECT_FALSE(artifacts.empty());
    EXPECT_FALSE(info.model_name.empty());
    EXPECT_FALSE(info.artifact_name.empty());
    EXPECT_FALSE(is_release);
    for (const auto &artifact : artifacts) {
      EXPECT_NE(artifact.file_name, nullptr);
      EXPECT_NE(artifact.data, nullptr);
      EXPECT_GT(artifact.data_size, 0U);
    }
    constexpr uint8_t placeholder[] = {'O', 'M', '2'};
    so.file_name = gert::GertMakeStr("lib" + info.artifact_name + "_om2.so");
    so.data = gert::GertMakeFileData(placeholder, sizeof(placeholder));
    so.data_size = sizeof(placeholder);
    return SUCCESS;
  }
};
}  // namespace om2_test
}  // namespace ge
#endif  // GE_TESTS_OM2_COMPILE_STUB_H_
