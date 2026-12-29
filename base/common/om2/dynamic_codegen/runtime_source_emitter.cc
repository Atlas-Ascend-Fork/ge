/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "common/om2/dynamic_codegen/runtime_source_emitter.h"
#include "common/om2/codegen/emitter/stable_parts/stable_part_provider.h"
#include "om2_dynamic_asset_metadata.h"
#include <algorithm>

namespace gert {
namespace om2 {
namespace {
const DynamicRuntimeAsset *FindAsset(std::string_view path) {
  size_t count = 0U;
  const auto *assets = GetDynamicRuntimeAssets(count);
  for (size_t i = 0U; i < count; ++i) {
    if (assets[i].path == path) {
      return &assets[i];
    }
  }
  return nullptr;
}
std::string Include(std::string_view path) {
  return "#include \"" + std::string(path) + "\"\n";
}
}  // namespace

std::string_view GeneratedProgramFile::View() const {
  if (const auto *borrowed = std::get_if<std::string_view>(&body)) {
    return *borrowed;
  }
  return std::get<std::string>(body);
}
const GeneratedProgramFile *GeneratedProgramSources::Find(std::string_view path) const {
  const auto file = std::find_if(files_.begin(), files_.end(), [path](const auto &item) { return item.path == path; });
  return file == files_.end() ? nullptr : &*file;
}
bool GeneratedProgramSources::Add(std::string_view path, GeneratedFileRole role,
                                  std::variant<std::string_view, std::string> body, SourceIncludeStage include_stage) {
  if (path.empty() || Find(path) != nullptr ||
      (role != GeneratedFileRole::kHeader && include_stage != SourceIncludeStage::kNone)) {
    return false;
  }
  files_.push_back({std::string(path), role, std::move(body), include_stage});
  return true;
}
bool GeneratedProgramSources::SetBody(std::string_view path, std::string body) {
  for (auto &file : files_) {
    if (file.path == path) {
      if (body.empty()) {
        return false;
      }
      file.body = std::move(body);
      return true;
    }
  }
  return false;
}
std::string GeneratedProgramSources::Includes(SourceIncludeStage stage) const {
  std::string result;
  for (const auto &file : files_) {
    if (stage != SourceIncludeStage::kNone && file.include_stage == stage) {
      result += Include(file.path);
    }
  }
  return result;
}
bool GeneratedProgramSources::IsComplete() const {
  return !files_.empty() &&
         std::all_of(files_.begin(), files_.end(), [](const auto &file) { return !file.View().empty(); });
}

bool RuntimeSourceRequirements::Add(const KernelSourceRequirement &requirement) {
  if (requirement.name.empty() ||
      (requirement.unit != KernelTranslationUnit::kModel && requirement.unit != KernelTranslationUnit::kRuntime)) {
    return valid_ = false;
  }
  const auto key = Key{requirement.action, requirement.unit, requirement.name};
  const auto inserted = values_.try_emplace(key, requirement.content);
  if (!inserted.second) {
    return valid_ = valid_ && inserted.first->second == requirement.content;
  }
  requirements_.push_back(requirement);
  return valid_;
}
bool RuntimeSourceRequirements::Add(KernelSourceRequirements requirements) {
  if (requirements.size == 0U) {
    return valid_;
  }
  if (requirements.data == nullptr) {
    return valid_ = false;
  }
  const auto inserted = spans_.try_emplace(requirements.data, requirements.size);
  if (!inserted.second) {
    return valid_ = valid_ && inserted.first->second == requirements.size;
  }
  for (size_t i = 0U; i < requirements.size; ++i) {
    if (!Add(requirements.data[i])) {
      return false;
    }
  }
  return valid_;
}
void RuntimeSourceRequirements::AddConstant(std::string_view initializer) {
  constexpr std::pair<std::string_view, std::string_view> constants[] = {
      {"model_buffer_data", "OM2_RUNTIME_MODEL_BUFFER"},
      {"gert_tensor_data", "OM2_RUNTIME_GERT_TENSOR_DATA"},
      {"aicpu_host_proc_func", "OM2_RUNTIME_AICPU_HOST"}};
  for (const auto &item : constants) {
    if (initializer == item.first) {
      Add(RequireRuntimeDefine(item.second));
    }
  }
}
void RuntimeSourceRequirements::AddKernelBins() {
  Add(RequireRuntimeDefine("OM2_RUNTIME_KERNEL_BIN"));
}
bool RuntimeSourceRequirements::ApplyRequirement(const KernelSourceRequirement &item,
                                                 GeneratedProgramSources &sources) {
  const bool model = item.unit == KernelTranslationUnit::kModel;
  switch (item.action) {
    case KernelSourceAction::kAsset: {
      const auto *asset = FindAsset(item.name);
      const auto owner = model ? DynamicRuntimeAssetOwner::kModel : DynamicRuntimeAssetOwner::kRuntime;
      if (asset == nullptr || asset->owner != owner || item.name.substr(0U, 15U) != "runtime/kernel/" ||
          !item.content.empty() || asset->source.empty() ||
          !sources.Add(asset->path, asset->role, asset->source, asset->include_stage)) {
        return false;
      }
      return true;
    }
    case KernelSourceAction::kDefine:
      return !model && !item.content.empty();
    default:
      return false;
  }
}
bool RuntimeSourceRequirements::Finalize(GeneratedProgramSources &sources, std::string_view model_source,
                                         bool multithread) {
  if (!valid_ || !sources.Add(kRuntimeInitHeader, GeneratedFileRole::kHeader, std::string_view{})) {
    return false;
  }
  size_t count = 0U;
  const auto *fixed = GetDynamicRuntimeAssets(count);
  for (size_t i = 0U; i < count; ++i) {
    if (fixed[i].owner == DynamicRuntimeAssetOwner::kFixed ||
        (multithread && fixed[i].path == asset_paths::om2_dyn_program_body_mt)) {
      std::variant<std::string_view, std::string> body = fixed[i].source;
      if (fixed[i].path == asset_paths::om2_dyn_load) {
        body = std::string("#define OM2_LOAD_HAS_MT ") + (multithread ? "1\n" : "0\n") + std::string(fixed[i].source);
      }
      if ((fixed[i].path == asset_paths::om2_dyn_program_body_mt &&
           fixed[i].owner != DynamicRuntimeAssetOwner::kModel) ||
          fixed[i].source.empty() ||
          !sources.Add(fixed[i].path, fixed[i].role, std::move(body),
                       multithread && fixed[i].path == asset_paths::om2_dyn_program_body_base
                           ? SourceIncludeStage::kNone
                           : fixed[i].include_stage)) {
        return false;
      }
    }
  }
  if (multithread && sources.Find(asset_paths::om2_dyn_program_body_mt) == nullptr) {
    return false;
  }
  for (const auto &item : requirements_) {
    if (!ApplyRequirement(item, sources)) {
      return false;
    }
  }
  return sources.Add(model_source, GeneratedFileRole::kModelSource, std::string_view{});
}
std::string RuntimeSourceRequirements::RuntimeDefines() const {
  std::string result;
  for (const auto &item : requirements_) {
    if (item.action == KernelSourceAction::kDefine) {
      result += "#define " + std::string(item.name) + " " + std::string(item.content) + "\n";
    }
  }
  return result;
}
std::string EmitModelIncludes(const GeneratedProgramSources &sources) {
  return sources.Includes(SourceIncludeStage::kModelPreamble) +
         R"(#include "exe_graph/runtime/kernel_context.h"
#include "graph/error_codes.h"

#include <array>

)";
}
std::string EmitDynamicRuntimeInternalHeader(const RuntimeSourceRequirements &requirements,
                                             std::string_view option_defines, const GeneratedProgramSources &sources) {
  const auto *asset = sources.Find(asset_paths::om2_dyn_runtime_internal);
  if (asset == nullptr) {
    return {};
  }
  return "#ifndef OM2_DYN_RUNTIME_INTERNAL_H_\n#define OM2_DYN_RUNTIME_INTERNAL_H_\n" + requirements.RuntimeDefines() +
         std::string(option_defines) + std::string(asset->View()) + "\n#endif\n";
}
std::string EmitDynamicRuntimeInitHeader(const GeneratedProgramSources &sources, std::string_view initializers) {
  std::string factory;
  std::string deserializer;
  if (ge::ResolveStablePart(ge::StablePartId::kCreateDynamicClassCustomOpFactory, factory) != ge::SUCCESS ||
      ge::ResolveStablePart(ge::StablePartId::kCustomKernelDeserializer, deserializer) != ge::SUCCESS) {
    return {};
  }
  return "#ifndef OM2_DYN_RUNTIME_INIT_H_\n#define OM2_DYN_RUNTIME_INIT_H_\n\n"
         "#include \"graph/custom_op.h\"\n"
         "#if defined(OM2_RUNTIME_GERT_TENSOR_DATA)\n#include \"exe_graph/runtime/gert_tensor_data.h\"\n#endif\n"
         "#if defined(OM2_RUNTIME_ALLOC_BATCH)\n#include \"exe_graph/runtime/gert_mem_allocator.h\"\n#endif\n" +
         sources.Includes(SourceIncludeStage::kRuntimeInitKernel) + "\nnamespace ge {\n" + factory +
         "}  // namespace ge\n\nnamespace om2 {\nnamespace {\n" + deserializer + "\n" + std::string(initializers) +
         "}  // namespace\n}  // namespace om2\n\n#endif\n";
}
std::string EmitDynamicCommonHeader(const GeneratedProgramSources &sources) {
  std::string log;
  const auto *asset = sources.Find(asset_paths::om2_dyn_common);
  if (asset == nullptr || ge::ResolveStablePart(ge::StablePartId::kOm2LogMacros, log) != ge::SUCCESS) {
    return {};
  }
  return "#ifndef OM2_DYN_COMMON_H_\n#define OM2_DYN_COMMON_H_\n" + std::string(asset->View()) + log + "\n#endif\n";
}

}  // namespace om2
}  // namespace gert
