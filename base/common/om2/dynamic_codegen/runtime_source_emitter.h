/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef BASE_COMMON_OM2_DYNAMIC_CODEGEN_RUNTIME_SOURCE_EMITTER_H_
#define BASE_COMMON_OM2_DYNAMIC_CODEGEN_RUNTIME_SOURCE_EMITTER_H_

#include <map>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <vector>
#include <variant>
#include "common/om2/dynamic_codegen/info_collect/kernel_code_builder.h"

namespace gert {
namespace om2 {
enum class GeneratedFileRole { kHeader, kModelSource, kRuntimeSource, kMakefile };
inline constexpr std::string_view kRuntimeInitHeader = "runtime/om2_dyn_runtime_init.h";
enum class SourceIncludeStage { kNone, kModelPreamble, kModelKernel, kModelBase, kRuntimeInitKernel };
struct GeneratedProgramFile {
  std::string path;
  GeneratedFileRole role;
  std::variant<std::string_view, std::string> body;
  SourceIncludeStage include_stage;
  std::string_view View() const;
};
class GeneratedProgramSources {
 public:
  bool Add(std::string_view path, GeneratedFileRole role, std::variant<std::string_view, std::string> body,
           SourceIncludeStage include_stage = SourceIncludeStage::kNone);
  bool SetBody(std::string_view path, std::string body);
  std::string Includes(SourceIncludeStage stage) const;
  const std::vector<GeneratedProgramFile> &Files() const {
    return files_;
  }
  const GeneratedProgramFile *Find(std::string_view path) const;
  bool IsComplete() const;

 private:
  std::vector<GeneratedProgramFile> files_;
};

enum class DynamicRuntimeAssetOwner { kFixed, kModel, kRuntime };
struct DynamicRuntimeAsset {
  std::string_view path;
  std::string_view source;
  DynamicRuntimeAssetOwner owner;
  GeneratedFileRole role;
  SourceIncludeStage include_stage;
};
const DynamicRuntimeAsset *GetDynamicRuntimeAssets(size_t &count);

class RuntimeSourceRequirements {
 public:
  bool Add(KernelSourceRequirements requirements);
  void AddConstant(std::string_view initializer);

  void AddKernelBins();
  bool Finalize(GeneratedProgramSources &sources, std::string_view model_source, bool multithread = false);
  std::string RuntimeDefines() const;

 private:
  using Key = std::tuple<KernelSourceAction, KernelTranslationUnit, std::string_view>;
  bool Add(const KernelSourceRequirement &requirement);
  bool ApplyRequirement(const KernelSourceRequirement &requirement, GeneratedProgramSources &sources);
  bool valid_ = true;
  std::unordered_map<const KernelSourceRequirement *, size_t> spans_;
  std::map<Key, std::string_view> values_;
  std::vector<KernelSourceRequirement> requirements_;
};

std::string EmitModelIncludes(const GeneratedProgramSources &sources);
std::string EmitDynamicRuntimeInternalHeader(const RuntimeSourceRequirements &requirements,
                                             std::string_view option_defines, const GeneratedProgramSources &sources);
std::string EmitDynamicRuntimeInitHeader(const GeneratedProgramSources &sources, std::string_view initializers);
std::string EmitDynamicCommonHeader(const GeneratedProgramSources &sources);
}  // namespace om2
}  // namespace gert
#endif
