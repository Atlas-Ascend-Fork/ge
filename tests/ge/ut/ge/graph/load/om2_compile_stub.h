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
#include <optional>
#include <string>
#include <string_view>
#include <gtest/gtest.h>
#include <mockcpp/mockcpp.hpp>
#include "common/helper/om2/om2_utils.h"
#include "framework/common/gert_model_data_utils.h"

namespace ge {
namespace om2_test {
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
  ASSERT_NE(source.find("GertModelRunAsync("), std::string_view::npos) << "Missing generated async run entry";
}

inline void ExpectStreamCoreLimitSource(const gert::GertModelData &data, const int32_t cube, const int32_t vector) {
  std::string_view source;
  ASSERT_NO_FATAL_FAILURE(GetGeneratedProgramBodySource(data, source));
  const bool enabled = (cube > 0) || (vector > 0);
  EXPECT_EQ(source.find("aclrtSetStreamResLimit(") != std::string_view::npos, enabled);
  EXPECT_EQ(source.find("aclrtUseStreamResInCurrentThread(") != std::string_view::npos, enabled);
  EXPECT_EQ(source.find("aclrtUnuseStreamResInCurrentThread(") != std::string_view::npos, enabled);
  EXPECT_EQ(source.find("ACL_RT_DEV_RES_CUBE_CORE") != std::string_view::npos, cube > 0);
  EXPECT_EQ(source.find("ACL_RT_DEV_RES_VECTOR_CORE") != std::string_view::npos, vector > 0);
  if (cube > 0) {
    EXPECT_NE(source.find("ACL_RT_DEV_RES_CUBE_CORE, " + std::to_string(cube) + "U)"), std::string_view::npos);
  }
  if (vector > 0) {
    EXPECT_NE(source.find("ACL_RT_DEV_RES_VECTOR_CORE, " + std::to_string(vector) + "U)"), std::string_view::npos);
  }
}

inline void ExpectDeterministicSource(const gert::GertModelData &data, const std::optional<int32_t> level) {
  std::string_view source;
  ASSERT_NO_FATAL_FAILURE(GetGeneratedProgramBodySource(data, source));
  if (!level.has_value()) {
    EXPECT_EQ(source.find("aclrtSetSysParamOpt("), std::string_view::npos);
    EXPECT_EQ(source.find("aclrtCtxSetSysParamOpt("), std::string_view::npos);
    return;
  }
  const auto args = "(ACL_OPT_DETERMINISTIC, " + std::to_string(*level) + "LL)";
  const auto process_call = source.find("aclrtSetSysParamOpt" + args);
  const auto context_call = source.find("aclrtCtxSetSysParamOpt" + args);
  EXPECT_NE(process_call, std::string_view::npos);
  EXPECT_NE(context_call, std::string_view::npos);
  EXPECT_LT(process_call, context_call);
}

// Assembly tests retain collection, code generation and source publication. Only the
// compiler boundary returns a placeholder; these bytes must never be loaded as an SO.
class Om2CompileStub {
 public:
  Om2CompileStub() {
    MOCKER(Om2Utils::CompileGeneratedCppToSo).expects(once()).will(invoke(Compile));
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
