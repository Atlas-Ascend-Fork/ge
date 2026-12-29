/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "common/om2/dynamic_codegen/program_body_codegen.h"
#include "common/om2/dynamic_codegen/program_model_builder.h"
#include "common/om2/dynamic_codegen/program_source_emitter.h"
#include "common/om2/dynamic_codegen/makefile_emitter.h"
#include "common/om2/dynamic_codegen/exec_emitter.h"

#include <cctype>
#include <cstdlib>
#include <fstream>
#include <string_view>
#include <sys/stat.h>
#include <sys/types.h>
#include <utility>
#include "common/checker.h"
#include "framework/common/gert_model_data_utils.h"

namespace gert {
namespace om2 {
namespace codegen_detail {
namespace {
std::string SanitizePathComponent(const std::string &name) {
  std::string sanitized;
  sanitized.reserve(name.size());
  for (const auto c : name) {
    if (std::isalnum(static_cast<uint8_t>(c)) || (c == '_') || (c == '-') || (c == '.')) {
      sanitized.push_back(c);
    } else {
      sanitized.push_back('_');
    }
  }
  return sanitized.empty() || sanitized == "." || sanitized == ".." ? "unknown" : sanitized;
}

void MakeDirIfNeeded(const std::string &path) {
  struct stat stat_buf{};
  if ((stat(path.c_str(), &stat_buf) == 0) && S_ISDIR(stat_buf.st_mode)) {
    return;
  }
  (void)mkdir(path.c_str(), S_IRWXU | S_IRWXG | S_IROTH | S_IXOTH);
}

ge::Status AddGeneratedArtifact(const std::string &file_name, std::string_view content,
                                std::vector<gert::GertModelDataFile> &artifacts) {
  gert::GertModelDataFile artifact;
  artifact.file_name = gert::GertMakeStr(file_name);
  GE_ASSERT_NOTNULL(artifact.file_name);
  artifact.data = gert::GertMakeFileData(content.data(), content.size());
  if (!content.empty()) {
    GE_ASSERT_NOTNULL(artifact.data);
  }
  artifact.data_size = content.size();
  artifacts.push_back(std::move(artifact));
  return ge::SUCCESS;
}

bool IsValidArtifactRelativePath(const std::string &relative) {
  if (relative.empty() || relative.front() == '/') {
    return false;
  }
  size_t offset = 0U;
  while (offset <= relative.size()) {
    const auto end = relative.find('/', offset);
    const auto part = relative.substr(offset, end == std::string::npos ? std::string::npos : end - offset);
    if (part.empty() || part == "." || part == "..") {
      return false;
    }
    if (end == std::string::npos) {
      break;
    }
    offset = end + 1U;
  }
  return true;
}

void DumpGeneratedArtifacts(const std::string &model_name, const std::vector<gert::GertModelDataFile> &artifacts) {
  // The debug dump root can be overridden via environment so multi-rank jobs
  // can direct each rank's diagnostic artifacts to an isolated directory.
  // When unset, the legacy path /tmp/.om2_tmp_workspace is used.
  const char *env_root = std::getenv("GE_OM2_DEBUG_DUMP_ROOT");
  const std::string dump_root =
      (env_root != nullptr && env_root[0] != '\0') ? std::string(env_root) : "/tmp/.om2_tmp_workspace";
  MakeDirIfNeeded("/tmp");
  MakeDirIfNeeded(dump_root);
  const std::string dump_dir = dump_root + "/" + SanitizePathComponent(model_name);
  MakeDirIfNeeded(dump_dir);
  for (const auto &artifact : artifacts) {
    const std::string relative = gert::GertGetStr(artifact.file_name);
    if (!IsValidArtifactRelativePath(relative)) {
      continue;
    }
    const std::string file_path = dump_dir + "/" + relative;
    for (auto end = file_path.find('/', dump_dir.size() + 1U); end != std::string::npos;
         end = file_path.find('/', end + 1U)) {
      MakeDirIfNeeded(file_path.substr(0U, end));
    }
    std::ofstream output(file_path, std::ios::out | std::ios::binary | std::ios::trunc);
    if (!output.is_open()) {
      continue;
    }
    if (artifact.data_size > 0U) {
      output.write(reinterpret_cast<const char *>(artifact.data.get()),
                   static_cast<std::streamsize>(artifact.data_size));
    }
  }
}

ge::Status FinishGeneratedArtifacts(const ProgramBodyCodegenOption &option, GeneratedProgramSources &sources,
                                    std::vector<gert::GertModelDataFile> &artifacts) {
  auto makefile = EmitDynamicMakefile(option.model_name, sources);
  GE_ASSERT_TRUE(!makefile.empty());
  makefile.push_back('\n');
  GE_ASSERT_TRUE(
      sources.Add(option.makefile_file_name, GeneratedFileRole::kMakefile, std::move(makefile)) && sources.IsComplete(),
      "[OM2] Failed to emit dynamic runtime sources");
  for (const auto &file : sources.Files()) {
    GE_ASSERT_SUCCESS(AddGeneratedArtifact(file.path, file.View(), artifacts));
  }
  DumpGeneratedArtifacts(option.model_name, artifacts);
  return ge::SUCCESS;
}
}  // namespace
}  // namespace codegen_detail

using namespace codegen_detail;

ge::Status ProgramBodyCodegen::Generate(const ProgramInfo &program_info, const ProgramBodyCodegenOption &option,
                                        ProgramBodyCodegenResult &result) const {
  result = {};
  GE_CHK_BOOL_RET_STATUS(!option.model_name.empty(), ge::FAILED, "[OM2][ProgramBody] model_name is empty");
  GE_CHK_BOOL_RET_STATUS(!option.source_file_name.empty(), ge::FAILED, "[OM2][ProgramBody] source file empty");
  GE_CHK_BOOL_RET_STATUS(!option.makefile_file_name.empty(), ge::FAILED, "[OM2][ProgramBody] makefile file empty");

  auto program_model = BuildDynamicProgramModel(program_info);
  GE_CHK_BOOL_RET_STATUS(program_model.structured_resources_valid, ge::FAILED,
                         "[OM2][ProgramBody] failed to decode serialized model resources");
  GE_CHK_BOOL_RET_STATUS(program_model.codegen_valid, ge::FAILED,
                         "[OM2][ProgramBody] failed to generate a CodegenImpl kernel");

  GeneratedProgramSources sources;
  GE_CHK_BOOL_RET_STATUS(BuildExecutableSource(nullptr, program_model, nullptr, nullptr, option, sources), ge::FAILED,
                         "[OM2][ProgramBody] failed to expand static execution regions");
  ProgramBodyCodegenResult local_result;
  GE_ASSERT_SUCCESS(FinishGeneratedArtifacts(option, sources, local_result.artifacts));
  result = std::move(local_result);
  return ge::SUCCESS;
}

ge::Status ProgramBodyCodegen::Generate(const ProgramVariants &programs, const ProgramBodyCodegenOption &option,
                                        ProgramVariantsCodegenResult &result) const {
  result = {};
  GE_ASSERT_TRUE(!option.model_name.empty() && !option.source_file_name.empty() && !option.makefile_file_name.empty());
  auto serial = BuildDynamicProgramModel(programs.serial);
  std::unique_ptr<DynamicProgramModel> mt;
  MultiThreadScheduleDescStorage input;
  if (programs.multithread != nullptr) {
    GE_ASSERT_TRUE(!programs.multithread->has_serial_fused_groups);
    mt = std::make_unique<DynamicProgramModel>(BuildDynamicProgramModel(*programs.multithread));
    GE_ASSERT_TRUE(mt->structured_resources_valid && mt->codegen_valid && mt->main_fused_groups.empty());
    GE_ASSERT_SUCCESS(BuildMultiThreadScheduleDesc(programs.multithread->main, input));
    MergeSharedExecBodies(serial, *mt);
  }
  GE_ASSERT_TRUE(serial.structured_resources_valid && serial.codegen_valid);
  ProgramVariantsCodegenResult candidate;
  GE_ASSERT_TRUE(MergeExecConstants(programs, serial, mt.get(), candidate.exec_const_blob));
  GeneratedProgramSources sources;
  GE_ASSERT_TRUE(BuildExecutableSource(&programs, serial, mt.get(), mt == nullptr ? nullptr : &input, option, sources));
  GE_ASSERT_SUCCESS(FinishGeneratedArtifacts(option, sources, candidate.artifacts));
  result = std::move(candidate);
  return ge::SUCCESS;
}

}  // namespace om2
}  // namespace gert
