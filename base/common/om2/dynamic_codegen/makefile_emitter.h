/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef BASE_COMMON_OM2_DYNAMIC_CODEGEN_MAKEFILE_EMITTER_H_
#define BASE_COMMON_OM2_DYNAMIC_CODEGEN_MAKEFILE_EMITTER_H_

#include <algorithm>
#include <array>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace gert {
namespace om2 {
inline std::string EscapeDynamicMakePath(std::string_view path) {
  std::string escaped;
  for (const auto ch : path) {
    if (ch == ' ') {
      escaped += '\\';
    }
    escaped += ch;
  }
  return escaped;
}
template <typename Units>
inline std::string EmitDynamicMakefileVariables(std::string_view source, std::vector<std::string> headers,
                                                const Units &units) {
  std::string block = "MODEL_SOURCE := " + EscapeDynamicMakePath(source) + "\nRUNTIME_SOURCE :=";
  for (const auto &unit : units) {
    block += " " + std::string(unit.first);
  }
  block += "\nSRC_FILES := $(MODEL_SOURCE) $(RUNTIME_SOURCE)\nOBJ_FILES := om2_dyn_model.o";
  for (const auto &unit : units) {
    block += " " + std::string(unit.second);
  }
  block += "\nHDR_FILES :=";
  std::sort(headers.begin(), headers.end());
  for (const auto &header : headers) {
    block += " " + EscapeDynamicMakePath(header);
  }
  return block + "\n";
}
class GeneratedProgramSources;
std::string EmitDynamicMakefile(const std::string &model, const GeneratedProgramSources &sources);
}  // namespace om2
}  // namespace gert
#endif
