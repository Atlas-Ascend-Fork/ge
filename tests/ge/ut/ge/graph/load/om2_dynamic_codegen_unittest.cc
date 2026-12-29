/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "framework/common/helper/model_save_helper.h"
#include "framework/common/zip_archive_reader.h"
#include "framework/common/zip_archive_writer.h"
#include "common/om2/codegen/om2_codegen.h"
#include "common/om2/codegen/om2_codegen_types.h"
#include "common/om2/dynamic_codegen/program_body_codegen.h"
#include "common/om2/dynamic_codegen/makefile_emitter.h"
#include "common/om2/dynamic_codegen/runtime_source_emitter.h"
#include "framework/common/scope_guard.h"
#include "framework/om2/model_data/gert_model_data.h"
#include "framework/common/gert_model_data_utils.h"
#include "framework/om2/model_data/om2_package_contants.h"
#define private public
#include "framework/common/helper/om2_package_helper.h"
#include "framework/common/gert_model_data_serialize.h"
#undef private
#include "framework/common/framework_types_internal.h"
#include "framework/common/json_file.h"
#include "common/helper/visual_json_converter.h"
#include "common/model/ge_model.h"
#include "file_utils.h"
#include <algorithm>
#include <gtest/gtest.h>
#include <dlfcn.h>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <set>
#include "common/env_path.h"
#include "mmpa/mmpa_api.h"
#include "graph/ge_local_context.h"
#include "graph/fast_graph/execute_graph.h"
#include "graph/debug/ge_attr_define.h"
#include "graph/custom_op_factory.h"
#include "graph/custom_op.h"
#include "graph/op_kernel_bin.h"
#include "graph/utils/tensor_utils.h"
#include "graph/utils/file_utils.h"
#include "graph/utils/graph_utils.h"
#include <cstdio>
#include <cstring>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

#include "ge_runtime_stub/include/common/share_graph.h"
#include "ge_runtime_stub/include/faker/ge_model_builder.h"
#include "ge_runtime_stub/include/faker/custom_taskdef_faker.h"
#include "ge_runtime_stub/include/faker/aicore_taskdef_faker.h"
#include "common/tbe_handle_store/tbe_kernel_store.h"
#include "common/opskernel/ops_kernel_info_types.h"

#include "stub/gert_runtime_stub.h"
#include "om2_package_test_utils.h"
#include "om2_compile_stub.h"

namespace ge {
using Om2DynamicCodegenUt = om2_test::DynamicPackageTest;

TEST_F(Om2DynamicCodegenUt, CompileDynamicProgramBodyRejectsInvalidSource) {
  std::vector<gert::GertModelDataFile> artifacts;
  gert::GertModelDataFile file;
  file.file_name = gert::GertMakeStr("incomplete.cpp");
  const std::string source = "invalid C++";
  file.data = gert::GertMakeFileData(source.data(), source.size());
  file.data_size = source.size();
  artifacts.push_back(std::move(file));
  gert::GertModelDataRuntime runtime;
  EXPECT_NE(Om2PackageHelper::CompileDynamicProgramBody("invalid", 0U, std::move(artifacts), runtime), SUCCESS);
  EXPECT_EQ(runtime.so_artifact.data_size, 0U);
}

TEST_F(Om2DynamicCodegenUt, CompileAndPackageOm2FailureKeepsPreparedResources) {
  gert::GertRuntimeStub runtime;
  runtime.StubByNodeTypes({"Rank"});
  auto graph = gert::ShareGraph::BuildRankGraph();
  ASSERT_EQ(graph->TopologicalSorting(), GRAPH_SUCCESS);
  const auto root = gert::GeModelBuilder(graph).BuildGeRootModel();
  ASSERT_NE(root, nullptr);
  om2_test::Om2CompileStub compiler(true, FAILED);
  gert::GertModelData data;
  gert::InitGertModelData(data);
  gert::InitGertModelDataUnit(data);
  data.so_bins = std::make_unique<gert::GertModelDataSoBins>();
  data.kernels->binaries.emplace_back(std::make_unique<gert::GertModelDataFile>());
  data.manifest->compatibility.used_features.emplace(gert::GertMakeStr("hccl_communication"), gert::GertMakeStr("1.0"));
  const auto *original_model = data.models[0].get();
  const auto *original_kernel = data.kernels->binaries[0].get();
  const auto *original_libraries = data.so_bins.get();
  // The public entry prepares and emits the graph, but a failed compiler must not publish partial resources.
  EXPECT_NE(Om2PackageHelper().BuildDynamicGertModelData(root, data), SUCCESS);
  ASSERT_EQ(data.models.size(), 1U);
  EXPECT_EQ(data.models[0].get(), original_model);
  ASSERT_EQ(data.kernels->binaries.size(), 1U);
  EXPECT_EQ(data.kernels->binaries[0].get(), original_kernel);
  EXPECT_EQ(data.so_bins.get(), original_libraries);
  EXPECT_EQ(data.manifest->compatibility.used_features.size(), 1U);
}

namespace {
constexpr const char *kRuntimeSources[] = {"runtime/om2_dyn_runtime.cc",
                                           "runtime/om2_dyn_kernel_context.cc",
                                           "runtime/om2_dyn_bindings.cc",
                                           "runtime/om2_dyn_constants.cc",

                                           "runtime/multithread/om2_dyn_planner.cc",
                                           "runtime/multithread/om2_dyn_load.cc"};
constexpr const char *kObjectFiles[] = {"om2_dyn_model.o",    "om2_dyn_runtime.o",   "om2_dyn_kernel_context.o",
                                        "om2_dyn_bindings.o", "om2_dyn_constants.o", "om2_dyn_planner.o",
                                        "om2_dyn_load.o"};

std::vector<gert::GertModelDataFile> CompilationArtifacts(const std::string &source,
                                                          const std::string &runtime_source = "",
                                                          const std::string &model = "模型甲") {
  std::vector<gert::GertModelDataFile> artifacts;
  const auto add = [&artifacts](const std::string &name, const std::string &content) {
    gert::GertModelDataFile file;
    file.file_name = gert::GertMakeStr(name);
    file.data = gert::GertMakeFileData(content.data(), content.size());
    file.data_size = content.size();
    artifacts.push_back(std::move(file));
  };
  add("om2_model_api.h", "#pragma once\n");
  if (runtime_source.empty()) {
    add("compile_probe.cpp", source);
    add("Makefile",
        "TARGET := libcompile_probe.so\nSRC_FILES := compile_probe.cpp\n"
        "all: $(TARGET)\n$(TARGET): $(SRC_FILES)\n"
        "\t$(CXX) $(CXXFLAGS) -std=c++17 -fPIC -shared -o $@ $^\n");
  } else {
    const auto model_source = model + "_program_body.cpp";
    const auto model_header = model + "_probe.h";
    add(model_header, "#pragma once\n");
    add(kRuntimeSources[0U], runtime_source);
    for (size_t i = 1U; i < sizeof(kRuntimeSources) / sizeof(kRuntimeSources[0]); ++i) {
      add(kRuntimeSources[i], "\n");
    }
    add(model_source, source);
    gert::om2::GeneratedProgramSources sources;
    for (const auto &file : artifacts) {
      const std::string_view name = gert::GertGetStr(file.file_name);
      const auto role = name == model_source                     ? gert::om2::GeneratedFileRole::kModelSource
                        : name.substr(name.size() - 3U) == ".cc" ? gert::om2::GeneratedFileRole::kRuntimeSource
                                                                 : gert::om2::GeneratedFileRole::kHeader;
      EXPECT_TRUE(sources.Add(name, role, std::string_view{}));
    }
    add("Makefile", gert::om2::EmitDynamicMakefile(model, sources));
  }
  return artifacts;
}
void SetCompilationVariable(std::vector<gert::GertModelDataFile> &artifacts, const std::string &variable,
                            const std::string &value) {
  auto &makefile = artifacts.back();
  std::string contents(reinterpret_cast<const char *>(makefile.data.get()), makefile.data_size);
  const auto start = contents.find(variable + " :=");
  ASSERT_NE(start, std::string::npos);
  contents.replace(start, contents.find('\n', start) - start, variable + " := " + value);
  makefile.data = gert::GertMakeFileData(contents.data(), contents.size());
  makefile.data_size = contents.size();
}

void ConfigureMakeInvocationProbe(const std::filesystem::path &root) {
  const auto marker = root / "make-invoked";
  const auto make = root / "make";
  {
    std::ofstream script(make);
    script << "#!/bin/sh\ntouch " << marker.string() << "\nexit 1\n";
  }
  ASSERT_EQ(chmod(make.c_str(), 0700), 0);
  GetThreadLocalContext().SetGraphOption({{"ge.buildConfig", make.string()}});
  gert::GertModelDataRuntime valid;
  EXPECT_NE(Om2PackageHelper::CompileDynamicProgramBody(
                "make_probe", 0U, CompilationArtifacts("int Probe();\n", "int Value() { return 1; }\n"), valid),
            SUCCESS);
  ASSERT_TRUE(std::filesystem::remove(marker));
}

void ExpectTemporaryObjectsRemoved(const std::filesystem::path &trace) {
  std::ifstream paths(trace);
  ASSERT_TRUE(paths.good());
  std::set<std::string> objects;
  std::string path;
  while (paths >> path) {
    EXPECT_TRUE(objects.insert(path).second);
    EXPECT_FALSE(std::filesystem::exists(path));
  }
  EXPECT_EQ(objects.size(), 7U);
}

void ExportCompilationObjectPaths(std::vector<gert::GertModelDataFile> &artifacts) {
  auto &makefile = artifacts.back();
  std::string contents(reinterpret_cast<const char *>(makefile.data.get()), makefile.data_size);
  contents += "\nexport OM2_PROBE_OBJECTS := $(OBJ_FILES)\n";
  makefile.data = gert::GertMakeFileData(contents.data(), contents.size());
  makefile.data_size = contents.size();
}

int ReadProbe(const gert::GertModelDataFile &artifact) {
  char path[] = "/tmp/om2-probe-XXXXXX";
  const int fd = mkstemp(path);
  if (fd < 0) {
    return -1;
  }
  GE_MAKE_GUARD(remove_probe_file, [&path]() { (void)unlink(path); });
  const auto written = write(fd, artifact.data.get(), artifact.data_size);
  (void)close(fd);
  if (written < 0 || static_cast<size_t>(written) != artifact.data_size) {
    return -1;
  }
  auto *library = dlopen(path, RTLD_NOW | RTLD_LOCAL);
  if (library == nullptr) {
    return -1;
  }
  GE_MAKE_GUARD(close_probe, [library]() { (void)dlclose(library); });
  const auto probe = reinterpret_cast<int (*)()>(dlsym(library, "Probe"));
  return probe == nullptr ? -1 : probe();
}
}  // namespace

TEST_F(Om2DynamicCodegenUt, CompilerCommandFailureDoesNotPublishSharedObject) {
  om2_test::Om2CompileStub compiler(true, FAILED);
  auto artifacts = CompilationArtifacts("extern \"C\" int probe() { return 1; }\n");
  gert::GertModelDataRuntime runtime;
  EXPECT_NE(Om2PackageHelper::CompileDynamicProgramBody("tool_failure", 0U, std::move(artifacts), runtime), SUCCESS);
  EXPECT_EQ(runtime.so_artifact.data_size, 0U);
  EXPECT_EQ(runtime.so_artifact.data, nullptr);
  EXPECT_EQ(runtime.source_artifacts.size(), 3U);
}

TEST_F(Om2DynamicCodegenUt, MissingRequiredGeneratedHeaderDoesNotPublishSharedObject) {
  auto artifacts = CompilationArtifacts(
      "#include \"om2_missing_generated_header.h\"\n"
      "extern \"C\" int probe() { return 1; }\n");
  gert::GertModelDataRuntime runtime;
  EXPECT_NE(Om2PackageHelper::CompileDynamicProgramBody("missing_header", 0U, std::move(artifacts), runtime), SUCCESS);
  EXPECT_EQ(runtime.so_artifact.data_size, 0U);
  EXPECT_EQ(runtime.so_artifact.data, nullptr);
  EXPECT_EQ(runtime.source_artifacts.size(), 3U);
}

TEST_F(Om2DynamicCodegenUt, LegacySingleSourceMakefileStillCompiles) {
  auto artifacts = CompilationArtifacts("extern \"C\" int probe() { return 1; }\n");
  gert::GertModelDataRuntime runtime;
  ASSERT_EQ(Om2PackageHelper::CompileDynamicProgramBody("legacy_probe", 0U, std::move(artifacts), runtime), SUCCESS);
  EXPECT_GT(runtime.so_artifact.data_size, 0U);
}

TEST_F(Om2DynamicCodegenUt, RuntimeDirectorySourceCompilesAndRunsInEitherArtifactOrder) {
  GetThreadLocalContext().SetGraphOption({{"ge.buildConfig", "make -j2 LDLIBS= CXXFLAGS='-std=c++17 -O2 -fPIC'"}});
  for (const bool reversed : {false, true}) {
    auto artifacts = CompilationArtifacts("extern int Value(); extern \"C\" int Probe() { return Value(); }\n",
                                          "int Value() { return 17; }\n");
    if (reversed) {
      std::reverse(artifacts.begin(), artifacts.end());
    }
    gert::GertModelDataRuntime runtime;
    ASSERT_EQ(Om2PackageHelper::CompileDynamicProgramBody("layout_probe", 0U, std::move(artifacts), runtime), SUCCESS);
    EXPECT_EQ(ReadProbe(runtime.so_artifact), 17) << reversed;
  }
}

TEST_F(Om2DynamicCodegenUt, ObjectMakefileRejectsMismatchedSourcesAndUnanchoredBlocksBeforeMake) {
  char directory[] = "/tmp/om2-mixed-layout-XXXXXX";
  ASSERT_NE(mkdtemp(directory), nullptr);
  GE_MAKE_GUARD(remove_test_dir, [&directory]() { std::filesystem::remove_all(directory); });
  const auto marker = std::filesystem::path(directory) / "make-invoked";
  ASSERT_NO_FATAL_FAILURE(ConfigureMakeInvocationProbe(marker.parent_path()));
  for (size_t mutation = 0U; mutation < 3U; ++mutation) {
    SCOPED_TRACE(mutation);
    auto artifacts = CompilationArtifacts("int Probe();\n", "int Value() { return 1; }\n");
    const auto source = std::find_if(artifacts.begin(), artifacts.end(), [](const auto &artifact) {
      return std::string_view(gert::GertGetStr(artifact.file_name)) == "runtime/om2_dyn_runtime.cc";
    });
    ASSERT_NE(source, artifacts.end());
    if (mutation == 0U) {
      gert::GertModelDataFile extra;
      extra.file_name = gert::GertMakeStr("unexpected_runtime.cpp");
      extra.data = gert::GertMakeFileData(source->data.get(), source->data_size);
      extra.data_size = source->data_size;
      artifacts.push_back(std::move(extra));
    } else if (mutation == 1U) {
      source->file_name = gert::GertMakeStr("om2_dyn_runtime.cc");
    } else {
      auto &makefile = artifacts.back();
      std::string contents(reinterpret_cast<const char *>(makefile.data.get()), makefile.data_size);
      const auto block = contents.find("MODEL_SOURCE :=");
      ASSERT_NE(block, std::string::npos);
      contents.insert(block, "x");
      makefile.data = gert::GertMakeFileData(contents.data(), contents.size());
      makefile.data_size = contents.size();
    }
    gert::GertModelDataRuntime runtime;
    EXPECT_NE(Om2PackageHelper::CompileDynamicProgramBody("layout_probe", 0U, std::move(artifacts), runtime), SUCCESS);
    EXPECT_EQ(runtime.so_artifact.data, nullptr);
    EXPECT_FALSE(std::filesystem::exists(marker));
  }
}

TEST_F(Om2DynamicCodegenUt, ObjectMakefileRejectsMissingOrDuplicateRuntimeArtifactsBeforeMake) {
  char directory[] = "/tmp/om2-runtime-artifacts-XXXXXX";
  ASSERT_NE(mkdtemp(directory), nullptr);
  GE_MAKE_GUARD(remove_test_dir, [&directory]() { std::filesystem::remove_all(directory); });
  const auto marker = std::filesystem::path(directory) / "make-invoked";
  ASSERT_NO_FATAL_FAILURE(ConfigureMakeInvocationProbe(marker.parent_path()));
  for (const auto *name : kRuntimeSources) {
    for (const bool duplicate : {false, true}) {
      SCOPED_TRACE(std::string(name) + (duplicate ? " duplicate" : " missing"));
      auto artifacts = CompilationArtifacts("int Probe();\n", "int Value() { return 1; }\n");
      const auto source = std::find_if(artifacts.begin(), artifacts.end(), [name](const auto &artifact) {
        return std::string_view(gert::GertGetStr(artifact.file_name)) == name;
      });
      ASSERT_NE(source, artifacts.end());
      if (duplicate) {
        gert::GertModelDataFile copy;
        copy.file_name = gert::GertMakeStr(name);
        copy.data = gert::GertMakeFileData(source->data.get(), source->data_size);
        copy.data_size = source->data_size;
        artifacts.push_back(std::move(copy));
      } else {
        artifacts.erase(source);
      }
      gert::GertModelDataRuntime runtime;
      EXPECT_NE(Om2PackageHelper::CompileDynamicProgramBody("invalid_source", 0U, std::move(artifacts), runtime),
                SUCCESS);
      EXPECT_EQ(runtime.so_artifact.data, nullptr);
      EXPECT_FALSE(std::filesystem::exists(marker));
    }
  }
}

TEST_F(Om2DynamicCodegenUt, ObjectMakefileRejectsIncompleteDuplicateUnknownAndReorderedListsBeforeMake) {
  char directory[] = "/tmp/om2-runtime-lists-XXXXXX";
  ASSERT_NE(mkdtemp(directory), nullptr);
  GE_MAKE_GUARD(remove_test_dir, [&directory]() { std::filesystem::remove_all(directory); });
  const auto marker = std::filesystem::path(directory) / "make-invoked";
  ASSERT_NO_FATAL_FAILURE(ConfigureMakeInvocationProbe(marker.parent_path()));
  for (const std::string variable : {"RUNTIME_SOURCE", "OBJ_FILES"}) {
    const std::vector<std::string> paths =
        variable == "OBJ_FILES" ? std::vector<std::string>(std::begin(kObjectFiles), std::end(kObjectFiles))
                                : std::vector<std::string>(std::begin(kRuntimeSources), std::end(kRuntimeSources));
    for (size_t mutation = 0U; mutation < 4U; ++mutation) {
      SCOPED_TRACE(variable + ":" + std::to_string(mutation));
      auto invalid = paths;
      if (mutation == 0U) {
        invalid.pop_back();
      } else if (mutation == 1U) {
        invalid.back() = invalid.front();
      } else if (mutation == 2U) {
        invalid.back() = variable == "OBJ_FILES" ? "unexpected.o" : "runtime/unexpected.cc";
      } else {
        std::swap(invalid.front(), invalid.back());
      }
      std::string value;
      for (const auto &path : invalid) {
        value += (value.empty() ? "" : " ") + path;
      }
      auto artifacts = CompilationArtifacts("int Probe();\n", "int Value() { return 1; }\n");
      ASSERT_NO_FATAL_FAILURE(SetCompilationVariable(artifacts, variable, value));
      gert::GertModelDataRuntime runtime;
      EXPECT_NE(Om2PackageHelper::CompileDynamicProgramBody("invalid_list", 0U, std::move(artifacts), runtime),
                SUCCESS);
      EXPECT_EQ(runtime.so_artifact.data, nullptr);
      EXPECT_FALSE(std::filesystem::exists(marker));
    }
  }
}

TEST_F(Om2DynamicCodegenUt, SdkHeaderCannotMaskMissingDeclaredGeneratedHeaderBeforeMake) {
  const std::string source =
      "#include \"acl/acl_rt.h\"\nextern int Value(); "
      "extern \"C\" int Probe() { return Value(); }\n";
  GetThreadLocalContext().SetGraphOption({{"ge.buildConfig", "make -j2 LDLIBS= CXXFLAGS='-std=c++17 -O2 -fPIC'"}});
  gert::GertModelDataRuntime valid;
  ASSERT_EQ(Om2PackageHelper::CompileDynamicProgramBody(
                "sdk_header_probe", 0U, CompilationArtifacts(source, "int Value() { return 17; }\n"), valid),
            SUCCESS);
  EXPECT_EQ(ReadProbe(valid.so_artifact), 17);
  char directory[] = "/tmp/om2-missing-sdk-header-XXXXXX";
  ASSERT_NE(mkdtemp(directory), nullptr);
  GE_MAKE_GUARD(remove_test_dir, [&directory]() { std::filesystem::remove_all(directory); });
  const auto marker = std::filesystem::path(directory) / "make-invoked";
  ASSERT_NO_FATAL_FAILURE(ConfigureMakeInvocationProbe(marker.parent_path()));
  auto artifacts = CompilationArtifacts(source, "int Value() { return 17; }\n");
  ASSERT_NO_FATAL_FAILURE(
      SetCompilationVariable(artifacts, "HDR_FILES", "acl/acl_rt.h om2_model_api.h 模型甲_probe.h"));
  gert::GertModelDataRuntime missing;
  EXPECT_NE(Om2PackageHelper::CompileDynamicProgramBody("missing_header", 0U, std::move(artifacts), missing), SUCCESS);
  EXPECT_EQ(missing.so_artifact.data, nullptr);
  EXPECT_FALSE(std::filesystem::exists(marker));
}

TEST_F(Om2DynamicCodegenUt, ConcurrentObjectMakefilesDoNotShareObjectFiles) {
  const auto compile = [](int marker) {
    GetThreadLocalContext().SetGraphOption({{"ge.buildConfig", "make -j2 LDLIBS= CXXFLAGS='-std=c++17 -O2 -fPIC'"}});
    auto artifacts = CompilationArtifacts("extern int Value(); extern \"C\" int Probe() { return Value(); }\n",
                                          "int Value() { return " + std::to_string(marker) + "; }\n");
    gert::GertModelDataRuntime runtime;
    const auto status =
        Om2PackageHelper::CompileDynamicProgramBody("concurrent_probe", 0U, std::move(artifacts), runtime);
    return status == SUCCESS ? ReadProbe(runtime.so_artifact) : -1;
  };
  auto first = std::async(std::launch::async, compile, 17);
  auto second = std::async(std::launch::async, compile, 31);
  EXPECT_EQ(first.get(), 17);
  EXPECT_EQ(second.get(), 31);
}

TEST_F(Om2DynamicCodegenUt, ObjectMakefileMatchesUnicodeArtifactNamesInDeclaredOrder) {
  GetThreadLocalContext().SetGraphOption({{"ge.buildConfig", "make -n CXX=false LDLIBS="}});
  for (const std::string model : {"模型甲", "模型 甲"}) {
    SCOPED_TRACE(model);
    auto artifacts = CompilationArtifacts("#include \"om2_model_api.h\"\n#include \"" + model +
                                              "_probe.h\"\n"
                                              "extern int Value(); int Probe() { return Value(); }\n",
                                          "int Value() { return 1; }\n", model);
    // Dry-run the real rules; this test checks filenames and ordering, not native code execution.
    auto &makefile = artifacts.back();
    const std::string contents(reinterpret_cast<const char *>(makefile.data.get()), makefile.data_size);
    const auto probe_makefile = contents + "\n$(file >$(TARGET),make-rule-probe)\n";
    makefile.data = gert::GertMakeFileData(probe_makefile.data(), probe_makefile.size());
    makefile.data_size = probe_makefile.size();
    gert::GertModelDataRuntime runtime;
    ASSERT_EQ(Om2PackageHelper::CompileDynamicProgramBody(model, 0U, std::move(artifacts), runtime), SUCCESS);
    ASSERT_NE(runtime.so_artifact.data, nullptr);
    EXPECT_GT(runtime.so_artifact.data_size, 0U);
    EXPECT_EQ(
        std::string(reinterpret_cast<const char *>(runtime.so_artifact.data.get()), runtime.so_artifact.data_size),
        "make-rule-probe\n");
    EXPECT_EQ(runtime.source_artifacts.size(), sizeof(kRuntimeSources) / sizeof(kRuntimeSources[0U]) + 4U);
  }
}

TEST_F(Om2DynamicCodegenUt, ObjectMakefileBuildsAndCleansSpaceNamesOnDisk) {
  char directory[] = "/tmp/om2 disk make-XXXXXX";
  ASSERT_NE(mkdtemp(directory), nullptr);
  GE_MAKE_GUARD(remove_test_dir, [&directory]() { std::filesystem::remove_all(directory); });
  const auto root = std::filesystem::path(directory);
  const std::string model = "模型 甲";
  const auto artifacts = CompilationArtifacts(
      "#include \"模型 甲_probe.h\"\n"
      "extern int Value(); extern \"C\" __attribute__((visibility(\"default\"))) int Probe() { return Value(); }\n",
      "int Value() { return 17; }\n", model);
  for (const auto &artifact : artifacts) {
    const auto path = root / gert::GertGetStr(artifact.file_name);
    std::filesystem::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary);
    output.write(reinterpret_cast<const char *>(artifact.data.get()), artifact.data_size);
    ASSERT_TRUE(output.good());
  }
  const auto make = "make -s -C \"" + root.string() + "\" LDLIBS=";
  ASSERT_EQ(std::system(make.c_str()), 0);
  const auto library = root / ("lib" + model + "_program_body.so");
  ASSERT_TRUE(std::filesystem::exists(library));
  auto *handle = dlopen(library.c_str(), RTLD_NOW | RTLD_LOCAL);
  ASSERT_NE(handle, nullptr);
  GE_MAKE_GUARD(close_library, [handle]() { (void)dlclose(handle); });
  const auto probe = reinterpret_cast<int (*)()>(dlsym(handle, "Probe"));
  ASSERT_NE(probe, nullptr);
  EXPECT_EQ(probe(), 17);
  ASSERT_EQ(std::system((make + " clean").c_str()), 0);
  EXPECT_FALSE(std::filesystem::exists(library));
  for (const auto *object : kObjectFiles) {
    EXPECT_FALSE(std::filesystem::exists(root / object));
  }
}

TEST_F(Om2DynamicCodegenUt, ObjectMakefileRejectsMissingAndDuplicateCanonicalVariablesBeforeMake) {
  char directory[] = "/tmp/om2-invalid-target-XXXXXX";
  ASSERT_NE(mkdtemp(directory), nullptr);
  GE_MAKE_GUARD(remove_test_dir, [&directory]() { std::filesystem::remove_all(directory); });
  const auto marker = std::filesystem::path(directory) / "make-invoked";
  ASSERT_NO_FATAL_FAILURE(ConfigureMakeInvocationProbe(marker.parent_path()));
  struct Assignment {
    const char *modifiers;
    const char *op;
  };
  constexpr Assignment assignments[] = {{"", ""},
                                        {"", ":="},
                                        {"override ", "="},
                                        {"", "::="},
                                        {"override export private ", "::="},
                                        {"private unexport export ", ":="}};
  for (const std::string variable :
       {"TARGET", "MODEL_SOURCE", "RUNTIME_SOURCE", "SRC_FILES", "OBJ_FILES", "HDR_FILES"}) {
    for (const auto &assignment : assignments) {
      SCOPED_TRACE(variable + " " + assignment.modifiers + assignment.op);
      auto artifacts = CompilationArtifacts("int Probe();\n", "int Value() { return 1; }\n");
      auto &makefile = artifacts.back();
      std::string contents(reinterpret_cast<const char *>(makefile.data.get()), makefile.data_size);
      if (assignment.op[0] == '\0') {
        const auto start = contents.find(variable + " :=");
        ASSERT_NE(start, std::string::npos);
        contents.erase(start, contents.find('\n', start) - start + 1U);
      } else {
        contents += "\n" + std::string(assignment.modifiers) + variable + " " + assignment.op + " unexpected-output\n";
      }
      makefile.data = gert::GertMakeFileData(contents.data(), contents.size());
      makefile.data_size = contents.size();
      gert::GertModelDataRuntime runtime;
      EXPECT_NE(Om2PackageHelper::CompileDynamicProgramBody("invalid_makefile", 0U, std::move(artifacts), runtime),
                SUCCESS);
      EXPECT_EQ(runtime.so_artifact.data, nullptr);
      EXPECT_FALSE(std::filesystem::exists(marker));
    }
  }
}

TEST_F(Om2DynamicCodegenUt, ObjectMakefileRemovesTemporaryObjectsAfterSecondCompileFails) {
  char directory[] = "/tmp/om2-compile-failure-XXXXXX";
  ASSERT_NE(mkdtemp(directory), nullptr);
  GE_MAKE_GUARD(remove_test_dir, [&directory]() { std::filesystem::remove_all(directory); });
  const auto root = std::filesystem::path(directory);
  const auto compiler = root / "cxx";
  const auto trace = root / "objects";
  const auto all_objects = root / "all-objects";
  {
    std::ofstream script(compiler);
    script << "#!/bin/sh\n"
           << "printf '%s\\n' \"$OM2_PROBE_OBJECTS\" > " << all_objects.string() << "\n"
           << "compile=\n"
           << "for arg in \"$@\"; do\n"
           << "  [ \"$arg\" != '-c' ] || compile=1\n"
           << "  output=\"$arg\"\n"
           << "done\n"
           << "if [ -z \"$compile\" ]; then echo link >> " << trace.string() << "; exit 1; fi\n"
           << "c++ \"$@\"\n"
           << "status=$?\n"
           << "if [ \"$status\" = 0 ]; then test -s \"$output\" || exit 1; fi\n"
           << "printf '%s %s\\n' \"$status\" \"$output\" >> " << trace.string() << "\n"
           << "exit \"$status\"\n";
  }
  ASSERT_EQ(chmod(compiler.c_str(), 0700), 0);
  GetThreadLocalContext().SetGraphOption({{"ge.buildConfig", "make -j1 CXX=" + compiler.string() + " LDLIBS="}});
  auto artifacts = CompilationArtifacts("int Probe() { return 1; }\n", "#error intentional runtime compile failure\n");
  ExportCompilationObjectPaths(artifacts);
  gert::GertModelDataRuntime runtime;
  EXPECT_NE(Om2PackageHelper::CompileDynamicProgramBody("compile_failure", 0U, std::move(artifacts), runtime), SUCCESS);
  EXPECT_EQ(runtime.so_artifact.data, nullptr);
  std::ifstream paths(trace);
  std::string first;
  std::string second;
  std::string unexpected;
  int first_status = -1;
  int second_status = -1;
  ASSERT_TRUE(static_cast<bool>(paths >> first_status >> first >> second_status >> second));
  EXPECT_EQ(first_status, 0);
  EXPECT_GT(second_status, 0);
  EXPECT_FALSE(static_cast<bool>(paths >> unexpected));
  EXPECT_NE(first, second);
  EXPECT_FALSE(std::filesystem::exists(first));
  EXPECT_FALSE(std::filesystem::exists(second));
  ASSERT_NO_FATAL_FAILURE(ExpectTemporaryObjectsRemoved(all_objects));
}

TEST_F(Om2DynamicCodegenUt, ObjectMakefileRemovesAllFiveTemporaryObjectsAfterLinkFailure) {
  char directory[] = "/tmp/om2-link-failure-XXXXXX";
  ASSERT_NE(mkdtemp(directory), nullptr);
  GE_MAKE_GUARD(remove_test_dir, [&directory]() { std::filesystem::remove_all(directory); });
  const auto root = std::filesystem::path(directory);
  const auto compiler = root / "cxx";
  const auto trace = root / "objects";
  {
    std::ofstream script(compiler);
    script << "#!/bin/sh\n"
           << "for arg in \"$@\"; do\n"
           << "  if [ \"$arg\" = '-c' ]; then exec c++ \"$@\"; fi\n"
           << "done\n"
           << "for arg in \"$@\"; do\n"
           << "  case \"$arg\" in *.o) test -s \"$arg\" || exit 1; printf '%s\\n' \"$arg\";; esac\n"
           << "done > " << trace.string() << "\n"
           << "exit 1\n";
  }
  ASSERT_EQ(chmod(compiler.c_str(), 0700), 0);
  GetThreadLocalContext().SetGraphOption({{"ge.buildConfig", "make -j2 CXX=" + compiler.string() + " LDLIBS="}});
  auto artifacts = CompilationArtifacts("int Probe();\n", "int Value() { return 1; }\n");
  gert::GertModelDataRuntime runtime;
  EXPECT_NE(Om2PackageHelper::CompileDynamicProgramBody("link_failure", 0U, std::move(artifacts), runtime), SUCCESS);
  EXPECT_EQ(runtime.so_artifact.data, nullptr);
  ASSERT_NO_FATAL_FAILURE(ExpectTemporaryObjectsRemoved(trace));
}

}  // namespace ge
