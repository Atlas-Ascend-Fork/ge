/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include <array>
#include <cerrno>
#include <cstdio>
#include <dlfcn.h>
#include <tuple>
#include <sys/wait.h>
#include <unistd.h>

#include "common/om2/dynamic_codegen/prepare/gert_metadata_preparer.h"
#include "common/om2/dynamic_codegen/prepare/gert_graph_attrs.h"
#include "exe_graph/lowering/exe_graph_attrs.h"
#include "exe_graph/runtime/gert_tensor_data.h"
#include "graph/fast_graph/execute_graph.h"
#include "graph/fast_graph/gert_graph_attributes.h"
#include "graph/utils/attr_utils.h"
#include "program_body_codegen_fixture.h"
#include "register/kernel_registry.h"
#include "stub/gert_runtime_stub.h"

namespace gert {
namespace om2 {
namespace {
ge::graphStatus SeedGather(KernelContext *context) {
  auto *events = context->GetInputValue<uintptr_t *>(0U);
  context->GetOutput(0U)->Set(reinterpret_cast<void *>(events[0U]), nullptr);
  context->GetOutput(1U)->Set(reinterpret_cast<void *>(events[1U]), nullptr);
  return ge::GRAPH_SUCCESS;
}
ge::graphStatus ObserveGather(KernelContext *context) {
  auto *events = context->GetInputValue<uintptr_t *>(0U);
  events[2U] = reinterpret_cast<uintptr_t>(context->GetInputPointer<gert::GertTensorData>(1U));
  return ge::GRAPH_SUCCESS;
}
REGISTER_KERNEL(Om2SeedGatherProbe).RunFunc(SeedGather);
REGISTER_KERNEL(Om2ObserveGatherProbe).RunFunc(ObserveGather);

void AppendGatherStep(ProgramBlock &block, KernelProgramInfo kernel) {
  ProgramStep step;
  step.kernel_index = static_cast<uint32_t>(block.kernels.size());
  block.kernels.push_back(std::move(kernel));
  block.regions[0U].steps.push_back(step);
}

void AppendGatherProbe(ProgramBlock &block, bool observe) {
  KernelProgramInfo kernel;
  kernel.execution_node_name = observe ? "observe_gather" : "seed_gather";
  kernel.kernel_type = observe ? "Om2ObserveGatherProbe" : "Om2SeedGatherProbe";
  kernel.impl_type = KernelImplType::kRunFuncImpl;
  kernel.output_policy = OutputCreatePolicy::kTemporary;
  kernel.inputs = {{0U, Om2ValueType::kVoidPtr}};
  if (observe) {
    kernel.inputs.push_back({3U, Om2ValueType::kGertTensorDataPtr});
  } else {
    kernel.outputs = {{1U, Om2ValueType::kVoidPtr}, {2U, Om2ValueType::kVoidPtr}};
  }
  AppendGatherStep(block, std::move(kernel));
}

void GatherMetadata(ge::ExecuteGraph &graph, ge::FastNode &node, ge::DataType dtype, ProgramInfo &program) {
  const std::string type = dtype == ge::DT_INT32 ? "DT_INT32" : "DT_INT64";
  const std::string source = R"({"version":1,"name":"gather","type":"GatherShapes",
    "inputs":[{"dtype":"DT_FLOAT","origin_format":2,"storage_format":2},
              {"dtype":"DT_FLOAT","origin_format":2,"storage_format":2}],
    "outputs":[{"dtype":")" + type +
                             R"(","origin_format":2,"storage_format":2}],
    "ir_inputs":[],"ir_outputs":[],"attrs":[
      {"name":"axes","type":"list<list<int64>>","value":[[1,2],[0,1]]},
      {"name":"dtype","type":"int64","value":)" +
                             std::to_string(static_cast<int32_t>(dtype)) + "}]}";
  ASSERT_TRUE(ge::AttrUtils::SetStr(node.GetOpDescBarePtr(), attr::kSourceOp, source));
  ASSERT_EQ(PrepareExecuteGraphMetadata(graph, {}), ge::GRAPH_SUCCESS);
  for (const auto &entry : std::vector<std::pair<const char *, std::vector<uint8_t> *>>{
           {kBuffer, &program.resources.buffer},
           {kComputeNodeInfo, &program.resources.compute_node_infos},
           {kKernelExtendInfo, &program.resources.kernel_extend_infos}}) {
    ge::Buffer buffer;
    ASSERT_TRUE(ge::AttrUtils::GetZeroCopyBytes(graph, entry.first, buffer));
    entry.second->assign(buffer.data(), buffer.data() + buffer.size());
  }
}

void AuditGatherSymbols(const char *path) {
  int fds[2];
  ASSERT_EQ(pipe(fds), 0);
  const pid_t pid = fork();
  if (pid == 0) {
    (void)close(fds[0]);
    if (dup2(fds[1], STDOUT_FILENO) < 0) {
      _exit(127);
    }
    (void)close(fds[1]);
    execlp("nm", "nm", "-u", "--demangle", path, nullptr);
    _exit(127);
  }
  (void)close(fds[1]);
  if (pid < 0) {
    (void)close(fds[0]);
    FAIL() << "fork failed";
  }
  std::string symbols;
  std::array<char, 4096U> buffer{};
  ssize_t count;
  do {
    count = read(fds[0], buffer.data(), buffer.size());
    if (count > 0) {
      symbols.append(buffer.data(), static_cast<size_t>(count));
    }
  } while (count > 0 || (count < 0 && errno == EINTR));
  (void)close(fds[0]);
  int status = 0;
  pid_t waited;
  do {
    waited = waitpid(pid, &status, 0);
  } while (waited < 0 && errno == EINTR);
  ASSERT_EQ(count, 0);
  ASSERT_EQ(waited, pid);
  ASSERT_TRUE(WIFEXITED(status) && WEXITSTATUS(status) == 0);
  EXPECT_EQ(symbols.find("GertTensorData"), std::string::npos) << symbols;
  EXPECT_EQ(symbols.find("ShareFrom"), std::string::npos) << symbols;
  EXPECT_EQ(symbols.find("WanderFrom"), std::string::npos) << symbols;
  EXPECT_EQ(symbols.find("IsSharedWith"), std::string::npos) << symbols;
}

class GatherModelRunner {
 public:
  ~GatherModelRunner() {
    if (model_ != nullptr) {
      (void)Unload();
    }
    if (library_ != nullptr) {
      (void)dlclose(library_);
    }
  }
  void Open(const GertModelDataFile &so) {
    char path[] = "/tmp/ge-om2-step24-share-XXXXXX";
    const int fd = mkstemp(path);
    ASSERT_GE(fd, 0);
    FILE *file = fdopen(fd, "wb");
    ASSERT_NE(file, nullptr);
    const auto written = std::fwrite(so.data.get(), 1U, so.data_size, file);
    ASSERT_EQ(std::fclose(file), 0);
    ASSERT_EQ(written, so.data_size);
    ASSERT_NO_FATAL_FAILURE(AuditGatherSymbols(path));
    library_ = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    (void)unlink(path);
    ASSERT_NE(library_, nullptr) << dlerror();
    load_ = reinterpret_cast<decltype(load_)>(dlsym(library_, "GertModelLoad"));
    run_ = reinterpret_cast<decltype(run_)>(dlsym(library_, "GertModelRun"));
    unload_ = reinterpret_cast<decltype(unload_)>(dlsym(library_, "GertModelUnload"));
    ASSERT_NE(load_, nullptr);
    ASSERT_NE(run_, nullptr);
    ASSERT_NE(unload_, nullptr);
  }
  aclError Load(uintptr_t *events) {
    GertModelDynamicLoadConfig dynamic;
    dynamic.rt_session = events;
    GertModelLoadConfig config;
    config.dynamic_config = &dynamic;
    GertModelLoadOutput output;
    return load_(&config, &model_, &output);
  }
  aclError Run() {
    GertModelRunConfig config;
    GertModelRunOutput output;
    return run_(model_, &config, &output);
  }
  aclError Unload() {
    GertModelUnloadConfig config;
    GertModelUnloadOutput output;
    const auto ret = unload_(model_, &config, &output);
    model_ = nullptr;
    return ret;
  }

 private:
  void *library_ = nullptr;
  GertModelHandle model_ = nullptr;
  decltype(&GertModelLoad) load_ = nullptr;
  decltype(&GertModelRun) run_ = nullptr;
  decltype(&GertModelUnload) unload_ = nullptr;
};

class GatherShapesReleaseUT : public ge::om2_test::DynamicPackageTest,
                              public testing::WithParamInterface<std::tuple<ge::DataType, bool>> {};

void CheckGatherNativeOutput(const ge::FastNode *node, ge::DataType dtype, size_t &native_size) {
  Chain native_output{};
  KernelContext native_context{};
  auto *native_run = native_context.GetContext();
  native_run->output_size = 1U;
  native_run->output_start = native_run->values;
  native_run->values[0U] = reinterpret_cast<AsyncAnyValue *>(&native_output);
  const auto *funcs = KernelRegistry::GetInstance().FindKernelFuncs("GatherShapesKernel");
  ASSERT_NE(funcs, nullptr);
  ASSERT_NE(funcs->outputs_creator, nullptr);
  ASSERT_EQ(funcs->outputs_creator(node, &native_context), ge::GRAPH_SUCCESS);
  const auto *native = native_output.GetPointer<GertTensorData>();
  ASSERT_NE(native, nullptr);
  native_size = native->GetSize();
  EXPECT_EQ(native_size, Shape::kMaxDimNum * (dtype == ge::DT_INT32 ? sizeof(int32_t) : sizeof(int64_t)));
  EXPECT_EQ(native->GetStreamId(), -1);
  EXPECT_EQ(native->GetPlacement(), kOnHost);
  EXPECT_NE(native->GetAddr(), nullptr);
  EXPECT_TRUE(native_output.HasDeleter());
  native_output.Set(nullptr, nullptr);
}

void PrepareGatherProgram(ProgramInfo &program, ge::DataType dtype, size_t &native_size) {
  program.init = {};
  program.deinit = {};
  program.main = {};
  program.main.root_region_index = 0U;
  program.main.regions.resize(1U);
  program.chains.resize(4U);
  for (uint32_t i = 1U; i < program.chains.size(); ++i) {
    program.chains[i] = {i, ChainSourceKind::kKernelOutput};
  }
  ge::ExecuteGraph graph("gather_release");
  auto *node = graph.AddNode(std::make_shared<ge::OpDesc>("gather", "GatherShapesKernel"));
  ASSERT_NE(node, nullptr);
  node->GetOpDescBarePtr()->SetStreamId(19);
  ASSERT_TRUE(ge::AttrUtils::SetInt(node->GetOpDescBarePtr(), "dtype", dtype));
  ASSERT_NO_FATAL_FAILURE(GatherMetadata(graph, *node, dtype, program));
  auto builder = KernelCodeBuilderFactory::GetInstance().Create("GatherShapesKernel");
  ASSERT_NE(builder, nullptr);
  const std::vector<uint32_t> inputs{1U, 2U}, outputs{3U};
  KernelProgramInfo gather;
  ASSERT_EQ(builder->Collect(KernelCollectContext(*node, inputs, outputs, {}, {}), gather), ge::GRAPH_SUCCESS);
  gather.impl_type = builder->GetImplType();
  gather.code_builder = std::move(builder);
  ASSERT_EQ(gather.impl_type, KernelImplType::kRunFuncImpl);
  ASSERT_EQ(gather.output_policy, OutputCreatePolicy::kCodegenImpl);
  AppendGatherProbe(program.main, false);
  AppendGatherStep(program.main, std::move(gather));
  AppendGatherProbe(program.main, true);

  ASSERT_NO_FATAL_FAILURE(CheckGatherNativeOutput(node, dtype, native_size));
}

void CompileGatherProgram(ProgramInfo &program, GertModelDataFile &so) {
  ProgramBodyCodegenOption option;
  option.model_name = "gather_release";
  option.source_file_name = "gather_release.cpp";
  option.makefile_file_name = "Makefile";
  ProgramBodyCodegenResult generated;
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, option, generated), ge::SUCCESS);
  std::string source;
  for (const auto &artifact : generated.artifacts) {
    source.append(reinterpret_cast<const char *>(artifact.data.get()), artifact.data_size);
  }
  const size_t size = program.main.kernels[1U].code_builder->GetOutputInitSpec().argument;
  EXPECT_NE(source.find("{1U, true, false, 1U, 3U, " + std::to_string(size) + "U}"), std::string::npos);
  EXPECT_EQ(source.find("InitInlineGertTensorDataOutput"), std::string::npos);
  ASSERT_EQ(
      ge::Om2Utils::CompileGeneratedCppToSo(generated.artifacts, {option.model_name, option.model_name, 0U}, so, false),
      ge::SUCCESS);
}

void RunGatherProgram(const GertModelDataFile &so, ge::DataType dtype, size_t native_size) {
  GatherModelRunner runner;
  ASSERT_NO_FATAL_FAILURE(runner.Open(so));
  StorageShape first{{10, 20, 30}, {100, 200, 300}};
  StorageShape second{{40, 50, 60}, {400, 500, 600}};
  std::array<uintptr_t, 3U> events{reinterpret_cast<uintptr_t>(&first), reinterpret_cast<uintptr_t>(&second), 0U};
  for (size_t cycle = 0U; cycle < 2U; ++cycle) {
    ASSERT_EQ(runner.Load(events.data()), ACL_SUCCESS);
    for (size_t round = 0U; round < 2U; ++round) {
      first.MutableOriginShape().SetDim(1U, 20 + cycle * 10 + round);
      second.MutableOriginShape().SetDim(2U, 60 + cycle * 10 + round);
      ASSERT_EQ(runner.Run(), ACL_SUCCESS);
      const auto *output = reinterpret_cast<const GertTensorData *>(events[2U]);
      ASSERT_NE(output, nullptr);
      ASSERT_NE(output->GetAddr(), nullptr);
      EXPECT_EQ(output->GetSize(), native_size);
      EXPECT_EQ(output->GetPlacement(), kOnHost);
      EXPECT_EQ(output->GetStreamId(), -1);
      EXPECT_EQ(output->GetGertMemBlock(), nullptr);
      EXPECT_EQ(reinterpret_cast<const uint8_t *>(output->GetAddr()),
                reinterpret_cast<const uint8_t *>(output) + sizeof(GertTensorData));
      if (dtype == ge::DT_INT32) {
        const auto *values = static_cast<const int32_t *>(output->GetAddr());
        EXPECT_EQ(values[0U], second.GetOriginShape().GetDim(2U));
        EXPECT_EQ(values[1U], first.GetOriginShape().GetDim(1U));
      } else {
        const auto *values = static_cast<const int64_t *>(output->GetAddr());
        EXPECT_EQ(values[0U], second.GetOriginShape().GetDim(2U));
        EXPECT_EQ(values[1U], first.GetOriginShape().GetDim(1U));
      }
    }
    EXPECT_EQ(runner.Unload(), ACL_SUCCESS);
  }
}

TEST_P(GatherShapesReleaseUT, GeneratedSoPreservesNativeOutputAndHasNoPrivateTensorSymbols) {
  GertRuntimeStub runtime;
  const auto dtype = std::get<0U>(GetParam());
  const bool release = std::get<1U>(GetParam());
  ge::GetThreadLocalContext().SetGraphOption(
      {{"ge.buildConfig", std::string("make -s CXXFLAGS='-std=c++17 -fPIC -D_GLIBCXX_USE_CXX11_ABI=0 ") +
                              (release ? "-O2 -fvisibility=hidden" : "-O0") +
                              "' LDLIBS='-lgert -lregister -lopp_registry -lmetadef -lacl_rt -lc_sec'"}});
  auto program = program_body_fixture::LifecycleProgram();
  size_t native_size = 0U;
  ASSERT_NO_FATAL_FAILURE(PrepareGatherProgram(program, dtype, native_size));
  GertModelDataFile so;
  ASSERT_NO_FATAL_FAILURE(CompileGatherProgram(program, so));
  ASSERT_NO_FATAL_FAILURE(RunGatherProgram(so, dtype, native_size));
}

INSTANTIATE_TEST_SUITE_P(IntegerWidthAndOptimization, GatherShapesReleaseUT,
                         testing::Combine(testing::Values(ge::DT_INT32, ge::DT_INT64), testing::Bool()));
}  // namespace
}  // namespace om2
}  // namespace gert
