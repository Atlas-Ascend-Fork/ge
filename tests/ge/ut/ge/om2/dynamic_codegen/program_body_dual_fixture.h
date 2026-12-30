/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef GE_TESTS_OM2_PROGRAM_BODY_DUAL_FIXTURE_H_
#define GE_TESTS_OM2_PROGRAM_BODY_DUAL_FIXTURE_H_

void RunProbeLifecycle(const GertModelDataFile &so, const std::vector<uint8_t> &blob, bool check_events) {
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_TRUE(runner.Open(so)) << runner.Error();
  std::array<uintptr_t, 10U> events{};
  GertModelDynamicLoadConfig dynamic;
  dynamic.rt_session = events.data();
  dynamic.exec_const_data = blob.data();
  dynamic.exec_const_size = blob.size();
  GertModelLoadConfig load;
  load.dynamic_config = &dynamic;
  ASSERT_EQ(runner.Load(load), ACL_SUCCESS);
  EXPECT_EQ(runner.Run(GertModelRunConfig{}), ACL_SUCCESS);
  EXPECT_EQ(runner.Unload(), ACL_SUCCESS);
  if (check_events) {
    EXPECT_EQ(events[0], 1U);
    EXPECT_EQ(events[1], 1U);
    EXPECT_EQ(events[2], 1U);
  }
}

constexpr char kMtIncludeProbeSource[] = R"(};
const om2::KernelDef kProbeMain[] = {
  {nullptr, nullptr, {}, {}, 0U, om2::kRunFuncImpl, 0U, false},
  {nullptr, nullptr, {}, {}, 0U, om2::kRunFuncImpl, 0U, false},
  {nullptr, nullptr, {}, {}, 0U, om2::kRunFuncImpl, 0U, false},
  {nullptr, nullptr, {}, {}, 0U, om2::kRunFuncImpl, 0U, true},
  {nullptr, nullptr, {}, {}, 0U, om2::kRunFuncImpl, 0U, true},
  {nullptr, nullptr, {}, {}, 0U, om2::kRunFuncImpl, 0U, false}};
int32_t MtIncludeProbe() {
  for (size_t c = 0U; c < 4U; ++c) {
    om2::multithread::MultiThreadSchedule schedule;
    om2::multithread::Diagnostic diagnostic;
    if (om2::multithread::BuildMultiThreadSchedule(kProbeInput, om2::KernelArrayRef{kProbeMain, 6U}, kProbeCounts[c], schedule, diagnostic)
        != om2::multithread::BuildStatus::kOk) { return 1; }
    size_t kernels = 0U;
    for (size_t lane = 0U; lane < kProbeCounts[c]; ++lane) {
      for (size_t row = schedule.worker_offsets[lane]; row < schedule.worker_offsets[lane + 1U]; ++row) {
        const auto &entry = schedule.rows[row];
        if (entry.op != om2::multithread::ScheduleOp::kRunKernel || entry.a >= 6U || kExpectedLanes[c][entry.a] != lane) { return 2; }
        ++kernels;
      }
    }
    if (kernels != 6U) { return 3; }
  }
  return 0;
}
}
)";

void BuildMtIncludeProbe(std::string &source) {
  ProgramBlock role_program;
  role_program.regions.resize(1U);
  role_program.root_region_index = 0U;
  for (const auto *type : {"BuildTensor", "BuildTensorStorage", "BuildTensorPureShape", "MtFactCustomMemory",
                           "MtFactCustomLaunch", "UnregisteredMtProbe"}) {
    KernelProgramInfo kernel;
    kernel.kernel_type = type;
    kernel.execution_node_name = type;
    kernel.is_custom_kernel = std::string(type).find("MtFactCustom") == 0U;
    ProgramStep step;
    step.kernel_index = static_cast<uint32_t>(role_program.kernels.size());
    role_program.kernels.push_back(kernel);
    role_program.regions[0U].steps.push_back(step);
  }
  MultiThreadScheduleDescStorage input;
  ASSERT_EQ(BuildMultiThreadScheduleDesc(role_program, input), ge::GRAPH_SUCCESS);
  codegen_detail::PlanArrays arrays;
  const auto initializer = codegen_detail::EmitMultiThreadScheduleDesc(input, arrays);
  std::ostringstream probe;
  probe << "#include \"runtime/om2_dyn_runtime_api.h\"\n#include "
           "\"runtime/multithread/om2_dyn_multithread_schedule.h\"\nnamespace om2 { "
           "namespace shared_data {\n"
        << (arrays.MovedSource() + arrays.LocalSource())
        << "}}\nnamespace {\nconst om2::multithread::MultiThreadScheduleDesc kProbeInput = " << initializer << ";\n";
  probe << "constexpr size_t kProbeCounts[] = {2U, 3U, 4U, 10U};\n"
           "constexpr size_t kExpectedLanes[][6U] = {\n";
  for (size_t n : {2U, 3U, 4U, 10U}) {
    std::vector<ExecTaskType> roles;
    for (const auto &kernel : role_program.kernels) {
      const auto &key = kernel.is_custom_kernel ? kernel.execution_node_name : kernel.kernel_type;
      roles.push_back(ClassifyKernelTask(key.c_str(), n));
    }
    MultiThreadProgramPlan reference;
    ASSERT_TRUE(BuildMultiThreadProgramPlan(role_program, roles, n, reference));
    std::vector<size_t> lanes(role_program.kernels.size(), n);
    for (size_t lane = 0U; lane < reference.workers.size(); ++lane) {
      for (const auto &unit : reference.workers[lane].units) {
        lanes[unit.kernel_index] = lane;
      }
    }
    probe << "{";
    for (const auto lane : lanes) {
      probe << lane << "U,";
    }
    probe << "},\n";
  }
  probe << kMtIncludeProbeSource;
  source = std::regex_replace(probe.str(), std::regex("kSharedArray"), "kProbeSharedArray");
}

TEST_F(ProgramBodyCodegenUT, CompilesMtBuilderThroughRealMemfdHeaderRewriting) {
  // slow_test_limit = 20000
  // Compile all seven translation units and execute the emitted input inside the SO.
  ge::GetThreadLocalContext().SetGraphOption(
      {{"ge.buildConfig", "make -s CXXFLAGS='-std=c++17 -fPIC -O0 -D_GLIBCXX_USE_CXX11_ABI=0'"}});
  ProgramBodyCodegenOption option;
  option.model_name = "mt_builder_include_probe";
  option.source_file_name = "mt_builder_include_probe.cpp";
  option.makefile_file_name = "Makefile";
  ProgramBodyCodegenResult generated;
  auto program = LifecycleProgram();
  ASSERT_EQ(program_body_fixture::GenerateLoadFixture(program, option, generated), ge::SUCCESS);
  const auto file = std::find_if(generated.artifacts.begin(), generated.artifacts.end(), [&](const auto &artifact) {
    return option.source_file_name == GertGetStr(artifact.file_name);
  });
  ASSERT_NE(file, generated.artifacts.end());
  std::string probe;
  ASSERT_NO_FATAL_FAILURE(BuildMtIncludeProbe(probe));
  std::string model(reinterpret_cast<const char *>(file->data.get()), file->data_size);
  const std::string entry = "aclError RunMainProgram() {";
  const auto main = model.find(entry);
  ASSERT_NE(main, std::string::npos);
  model.insert(main + entry.size(), "\n    OM2_ASSERT_SUCCESS(MtIncludeProbe());\n");
  const std::string source = probe + model;
  file->data = GertMakeFileData(source.data(), source.size());
  file->data_size = source.size();
  GertModelDataFile so;
  ASSERT_EQ(
      ge::Om2Utils::CompileGeneratedCppToSo(generated.artifacts, {option.model_name, option.model_name, 0U}, so, false),
      ge::SUCCESS);
  ASSERT_NO_FATAL_FAILURE(RunProbeLifecycle(so, {}, false));
}

static_assert(_GLIBCXX_USE_CXX11_ABI == 0, "These checks exercise real ABI0 layout");
static_assert(sizeof(ProgramBodyCodegenOption) == 48U, "Codegen option ABI0 layout");
static_assert(offsetof(ProgramBodyCodegenOption, reserved_thread_num) == 24U, "Reserved slot offset");
static_assert(offsetof(ProgramBodyCodegenOption, stream_cube_cores) == 32U, "Cube cores offset");
static_assert(offsetof(ProgramBodyCodegenOption, stream_vector_cores) == 36U, "Vector cores offset");
static_assert(offsetof(ProgramBodyCodegenOption, set_deterministic_level) == 40U, "Determinism flag offset");
static_assert(offsetof(ProgramBodyCodegenOption, deterministic_level) == 44U, "Determinism level offset");
static_assert(sizeof(ProgramBodyCodegenResult) == 24U, "Legacy result ABI0 layout");
static_assert(sizeof(ProgramBodyCodegenResult) == sizeof(std::vector<GertModelDataFile>),
              "Legacy codegen result layout must remain unchanged");

ProgramBodyCodegenOption DualOption(const char *name) {
  ProgramBodyCodegenOption option;
  option.model_name = name;
  option.source_file_name = option.model_name + ".cpp";
  option.makefile_file_name = "Makefile";
  option.reserved_thread_num = 256U;  // Deliberately ignored by the dual-view generator.
  return option;
}

void CompileDualFixture(ProgramBodyCodegenResult &generated, const ProgramBodyCodegenOption &option,
                        GertModelDataFile &so, const std::string &probe = "", bool optimized = false) {
  ge::GetThreadLocalContext().SetGraphOption(
      {{"ge.buildConfig", optimized ? "make -s CXXFLAGS='-std=c++17 -fPIC -O2 -DNDEBUG -D_GLIBCXX_USE_CXX11_ABI=0'"
                                    : "make -s CXXFLAGS='-std=c++17 -fPIC -O0 -D_GLIBCXX_USE_CXX11_ABI=0'"}});
  size_t tus = 0U;
  for (auto &artifact : generated.artifacts) {
    const std::string name = GertGetStr(artifact.file_name);
    tus += name.size() >= 3U &&
           (name.substr(name.size() - 3U) == ".cc" || (name.size() >= 4U && name.substr(name.size() - 4U) == ".cpp"));
    if (name == option.source_file_name && !probe.empty()) {
      std::string source(reinterpret_cast<const char *>(artifact.data.get()), artifact.data_size);
      const std::string entry = "  aclError RunMainProgram() {\n";
      const auto main = source.find(entry);
      ASSERT_NE(main, std::string::npos);
      source.insert(main + entry.size(), "    OM2_ASSERT_SUCCESS(CheckDualFixture(*this));\n");
      source =
          "#include <cstdint>\nnamespace om2 { class Om2DynamicProgramBody; "
          "int32_t CheckDualFixture(Om2DynamicProgramBody &); }\n" +
          source + probe;
      const auto *dump_root = std::getenv("GE_OM2_DEBUG_DUMP_ROOT");
      if (dump_root != nullptr && *dump_root != '\0') {
        std::ofstream output(std::string(dump_root) + "/" + option.model_name + "/memfd_model.cpp");
        ASSERT_TRUE(output.is_open());
        output << source;
      }
      artifact.data = GertMakeFileData(source.data(), source.size());
      artifact.data_size = source.size();
    }
  }
  ASSERT_EQ(tus, 7U);
  ASSERT_EQ(
      ge::Om2Utils::CompileGeneratedCppToSo(generated.artifacts, {option.model_name, option.model_name, 0U}, so, false),
      ge::SUCCESS);
  const auto *root = std::getenv("GE_OM2_DEBUG_DUMP_ROOT");
  if (root != nullptr && *root != '\0') {
    std::ofstream output(std::string(root) + "/" + option.model_name + "/memfd.so", std::ios::binary);
    ASSERT_TRUE(output.is_open());
    output.write(reinterpret_cast<const char *>(so.data.get()), so.data_size);
  }
}

#endif  // GE_TESTS_OM2_PROGRAM_BODY_DUAL_FIXTURE_H_
