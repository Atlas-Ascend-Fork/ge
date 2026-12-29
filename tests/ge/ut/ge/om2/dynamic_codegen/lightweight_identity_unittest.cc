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
#include <cstdint>
#include <cstdio>
#include <dlfcn.h>
#include <tuple>
#include <sys/wait.h>
#include <unistd.h>
#include <gtest/gtest.h>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "common/gert_model_data_utils.h"
#include "common/om2/dynamic_codegen/info_collect/exec_const_packer.h"
#include "common/om2/dynamic_codegen/pass/program_optimizer.h"
#include "common/om2/dynamic_codegen/prepare/gert_metadata_preparer.h"
#include "common/om2/dynamic_codegen/prepare/gert_graph_attrs.h"
#include "exe_graph/lowering/exe_graph_attrs.h"
#include "graph/fast_graph/gert_graph_attributes.h"
#include "graph/utils/attr_utils.h"
#include "exe_graph/runtime/gert_tensor_data.h"
#include "exe_graph/runtime/continuous_buffer.h"
#include "exe_graph/runtime/compute_node_info.h"
#include "graph/fast_graph/execute_graph.h"
#include "kernel/memory/multi_stream_mem_block.h"
#include "kernel/tensor_attr.h"
#include "program_body_codegen_fixture.h"
#include "stub/gert_runtime_stub.h"

namespace gert {
namespace om2 {
namespace {
class LightweightIdentityUT : public ge::om2_test::DynamicPackageTest,
                              public testing::WithParamInterface<std::tuple<uint32_t, bool>> {};

ge::graphStatus SeedIdentity(KernelContext *context) {
  auto *events = context->GetInputValue<uintptr_t *>(0U);
  if (events == nullptr) {
    return ge::GRAPH_FAILED;
  }
  context->GetOutput(0U)->Set(reinterpret_cast<void *>(events[0U]), nullptr);
  context->GetOutput(1U)->Set(reinterpret_cast<void *>(events[1U]), nullptr);
  context->GetOutput(2U)->Set(nullptr, nullptr);
  return ge::GRAPH_SUCCESS;
}
ge::graphStatus ObserveIdentity(KernelContext *context) {
  auto *events = context->GetInputValue<uintptr_t *>(0U);
  if (events == nullptr) {
    return ge::GRAPH_FAILED;
  }
  events[2U] = reinterpret_cast<uintptr_t>(context->GetInputPointer<gert::Tensor>(1U));
  events[3U] = reinterpret_cast<uintptr_t>(context->GetInputPointer<gert::StorageShape>(2U));
  events[4U] = reinterpret_cast<uintptr_t>(context->GetInputPointer<gert::GertTensorData>(3U));
  events[5U] = reinterpret_cast<uintptr_t>(context->GetInputPointer<gert::Tensor>(4U));
  events[6U] = reinterpret_cast<uintptr_t>(context->GetInputPointer<gert::GertTensorData>(5U));
  events[7U] = reinterpret_cast<uintptr_t>(context->GetInputValue<void *>(6U));
  events[8U] = context->GetInput(6U)->HasDeleter() || context->GetInput(7U)->HasDeleter();
  events[9U] = reinterpret_cast<uintptr_t>(context->GetInputValue<void *>(7U));
  return ge::GRAPH_SUCCESS;
}
REGISTER_KERNEL(Om2SeedIdentityProbe).RunFunc(SeedIdentity);
REGISTER_KERNEL(Om2ObserveIdentityProbe).RunFunc(ObserveIdentity);

void AppendProbe(ProgramBlock &block, const char *name, const char *type, const std::vector<uint32_t> &inputs,
                 const std::vector<uint32_t> &outputs) {
  KernelProgramInfo info;
  info.execution_node_name = name;
  info.kernel_type = type;
  info.impl_type = KernelImplType::kRunFuncImpl;
  info.output_policy = OutputCreatePolicy::kTemporary;
  info.inputs.push_back({0U, Om2ValueType::kVoidPtr});
  for (const auto chain : inputs) {
    info.inputs.push_back({chain, Om2ValueType::kVoidPtr});
  }
  for (const auto chain : outputs) {
    info.outputs.push_back({chain, Om2ValueType::kVoidPtr});
  }
  block.kernels.push_back(std::move(info));
}

void AppendIdentityBuiltin(ProgramBlock &block, const std::shared_ptr<ge::OpDesc> &desc, const char *type,
                           const std::vector<uint32_t> &inputs, const std::vector<uint32_t> &outputs) {
  KernelProgramInfo info;
  info.execution_node_name = type;
  info.kernel_type = type;
  info.impl_type = KernelImplType::kRunFuncImpl;
  info.output_policy = OutputCreatePolicy::kOutputsCreator;
  info.require_compute_node_info = std::string(type) == "IdentityShapeAndAddr";
  for (const auto index : inputs) {
    info.inputs.push_back({index, Om2ValueType::kUnknown});
  }
  for (const auto index : outputs) {
    info.outputs.push_back({index, Om2ValueType::kUnknown});
  }
  if (info.require_compute_node_info) {
    ASSERT_TRUE(ge::AttrUtils::SetStr(desc, attr::kSourceOp, R"({
      "version":1,"name":"identity_source","type":"NetOutput",
      "inputs":[{"dtype":"DT_INT32","origin_format":1,"storage_format":0,"expand_dims":"010"}],
      "outputs":[],"ir_inputs":[{"start":0,"count":1}],"ir_outputs":[],"attrs":[]
    })"));
  }
  block.kernels.push_back(std::move(info));
}

void AppendBuiltin(ProgramBlock &block, ge::ExecuteGraph &graph, const char *type, const std::vector<uint32_t> &inputs,
                   const std::vector<uint32_t> &outputs) {
  auto desc = std::make_shared<ge::OpDesc>(type, type);
  for (size_t i = 0U; i < inputs.size(); ++i) {
    ASSERT_EQ(desc->AddInputDesc(ge::GeTensorDesc{}), ge::GRAPH_SUCCESS);
  }
  for (size_t i = 0U; i < outputs.size(); ++i) {
    ASSERT_EQ(desc->AddOutputDesc(ge::GeTensorDesc{}), ge::GRAPH_SUCCESS);
  }
  const auto *node = graph.AddNode(desc);
  ASSERT_NE(node, nullptr);
  auto builder = KernelCodeBuilderFactory::GetInstance().Create(type);
  if (std::string(type) == "IdentityAddr" || std::string(type) == "IdentityShapeAndAddr") {
    ASSERT_EQ(builder, nullptr);
    ASSERT_NO_FATAL_FAILURE(AppendIdentityBuiltin(block, desc, type, inputs, outputs));
    return;
  }
  ASSERT_NE(builder, nullptr);
  const std::vector<Chain> input_chains;
  const std::vector<uint32_t> restored_indices;
  KernelCollectContext context(*node, inputs, outputs, input_chains, restored_indices);
  KernelProgramInfo info;
  ASSERT_EQ(builder->Collect(context, info), ge::GRAPH_SUCCESS);
  info.impl_type = builder->GetImplType();
  ASSERT_EQ(info.impl_type, KernelImplType::kCodegenImpl);
  EXPECT_EQ(info.output_policy, std::string(type) == "PointFromInputs" ? OutputCreatePolicy::kGraphBound
                                                                       : OutputCreatePolicy::kCodegenImpl);
  ASSERT_EQ(info.inputs.size(), inputs.size());
  ASSERT_EQ(info.outputs.size(), outputs.size());
  for (size_t i = 0U; i < inputs.size(); ++i) {
    EXPECT_EQ(info.inputs[i].chain_index, inputs[i]);
  }
  for (size_t i = 0U; i < outputs.size(); ++i) {
    EXPECT_EQ(info.outputs[i].chain_index, outputs[i]);
  }
  info.code_builder = std::move(builder);
  block.kernels.push_back(std::move(info));
}

class CountedBlock final : public memory::MultiStreamMemBlock {
 public:
  CountedBlock() {
    (void)AddCount(0);
  }

  void *GetAddr() override {
    return &data_;
  }

  void Free(int64_t stream_id) override {
    (void)SubCount(stream_id);
  }

 private:
  std::array<uint8_t, 64U> data_{};
};

TEST(LightweightIdentityBuilderUT, BuildRefTensorRejectsMissingAttrInput) {
  ge::ExecuteGraph graph("missing_tensor_attr");
  const auto *node = graph.AddNode(std::make_shared<ge::OpDesc>("BuildRefTensor", "BuildRefTensor"));
  ASSERT_NE(node, nullptr);
  auto builder = KernelCodeBuilderFactory::GetInstance().Create("BuildRefTensor");
  ASSERT_NE(builder, nullptr);
  const std::vector<uint32_t> inputs{0U, 1U};
  const std::vector<uint32_t> outputs{2U};
  KernelProgramInfo info;
  EXPECT_NE(builder->Collect(KernelCollectContext(*node, inputs, outputs, {}, {}), info), ge::GRAPH_SUCCESS);
}

TEST(LightweightIdentityBuilderUT, AddressSharingUsesNativeKernelsAndShapeAndPointKeepCodegen) {
  for (const auto *type : {"IdentityAddr", "IdentityShapeAndAddr"}) {
    EXPECT_EQ(KernelCodeBuilderFactory::GetInstance().Create(type), nullptr);
  }
  for (const auto *type : {"IdentityShape", "PointFromInputs"}) {
    EXPECT_NE(KernelCodeBuilderFactory::GetInstance().Create(type), nullptr);
  }
}

void BindNativeIdentityMetadata(ProgramInfo &program, ge::ExecuteGraph &graph) {
  ASSERT_EQ(PrepareExecuteGraphMetadata(graph, GertModelDescInfo{}), ge::GRAPH_SUCCESS);
  for (const auto &binding : std::vector<std::pair<const char *, std::vector<uint8_t> *>>{
           {kBuffer, &program.resources.buffer},
           {kComputeNodeInfo, &program.resources.compute_node_infos},
           {kKernelExtendInfo, &program.resources.kernel_extend_infos}}) {
    ge::Buffer bytes;
    ASSERT_TRUE(ge::AttrUtils::GetZeroCopyBytes(graph, binding.first, bytes));
    binding.second->assign(bytes.data(), bytes.data() + bytes.size());
  }
  for (auto &kernel : program.main.kernels) {
    if (!kernel.require_compute_node_info) {
      continue;
    }
    const ge::FastNode *node = nullptr;
    for (const auto *candidate : graph.GetAllNodes()) {
      if (kernel.execution_node_name == candidate->GetNamePtr()) {
        node = candidate;
        break;
      }
    }
    ASSERT_NE(node, nullptr);
    int64_t index = -1;
    ASSERT_TRUE(ge::AttrUtils::GetInt(node->GetOpDescBarePtr(), kComputeNodeIndex, index));
    ASSERT_GE(index, 0);
    kernel.compute_node_index = static_cast<uint32_t>(index);
  }
}

class IdentityModelRunner {
 public:
  ~IdentityModelRunner() {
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
    library_ = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    (void)unlink(path);
    ASSERT_EQ(written, so.data_size);
    ASSERT_NE(library_, nullptr) << dlerror();
    load_ = reinterpret_cast<decltype(load_)>(dlsym(library_, "GertModelLoad"));
    run_ = reinterpret_cast<decltype(run_)>(dlsym(library_, "GertModelRun"));
    unload_ = reinterpret_cast<decltype(unload_)>(dlsym(library_, "GertModelUnload"));
    evidence_ = reinterpret_cast<decltype(evidence_)>(dlsym(library_, "Om2IdentityLoadEvidence"));
    ASSERT_NE(load_, nullptr);
    ASSERT_NE(run_, nullptr);
    ASSERT_NE(unload_, nullptr);
    ASSERT_NE(evidence_, nullptr);
  }
  aclError Load(const ProgramInfo &program, void **io) {
    GertModelDynamicLoadConfig dynamic;
    dynamic.rt_session = io;
    dynamic.exec_const_data = program.exec_const_blob.empty() ? nullptr : program.exec_const_blob.data();
    dynamic.exec_const_size = program.exec_const_blob.size();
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
  uint32_t LoadEvidence() const {
    return evidence_(model_);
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
  uint32_t (*evidence_)(GertModelHandle) = nullptr;
};

void WriteIdentityAuditFile(const GertModelDataFile &so, char *path) {
  const int fd = mkstemp(path);
  ASSERT_GE(fd, 0);
  FILE *file = fdopen(fd, "wb");
  if (file == nullptr) {
    (void)close(fd);
    (void)unlink(path);
    FAIL() << "fdopen failed";
  }
  const auto written = std::fwrite(so.data.get(), 1U, so.data_size, file);
  const auto close_result = std::fclose(file);
  if (written != so.data_size || close_result != 0) {
    (void)unlink(path);
    FAIL() << "writing generated SO failed";
  }
}

void AuditIdentityUndefinedSymbols(const GertModelDataFile &so) {
  char path[] = "/tmp/ge-om2-step24-share-symbols-XXXXXX";
  ASSERT_NO_FATAL_FAILURE(WriteIdentityAuditFile(so, path));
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
  std::string undefined_symbols;
  std::array<char, 4096U> buffer{};
  ssize_t count;
  do {
    count = read(fds[0], buffer.data(), buffer.size());
    if (count > 0) {
      undefined_symbols.append(buffer.data(), static_cast<size_t>(count));
    }
  } while (count > 0 || (count < 0 && errno == EINTR));
  (void)close(fds[0]);
  int status = 0;
  pid_t waited;
  do {
    waited = waitpid(pid, &status, 0);
  } while (waited < 0 && errno == EINTR);
  (void)unlink(path);
  ASSERT_EQ(count, 0);
  ASSERT_EQ(waited, pid);
  ASSERT_TRUE(WIFEXITED(status) && WEXITSTATUS(status) == 0);
  EXPECT_EQ(undefined_symbols.find("GertTensorData"), std::string::npos) << undefined_symbols;
}

void CheckIdentityOutput(const std::array<uintptr_t, 10U> &events, StorageShape &shape,
                         const kernel::BuildTensorAttr &attr, GertTensorData &data_ref) {
  auto *data = &data_ref;
  auto *tensor = reinterpret_cast<gert::Tensor *>(events[2U]);
  ASSERT_NE(tensor, nullptr);
  EXPECT_EQ(tensor->GetOriginShape(), shape.GetOriginShape());
  EXPECT_EQ(tensor->GetStorageShape(), shape.GetStorageShape());
  EXPECT_EQ(tensor->GetDataType(), attr.data_type);
  EXPECT_EQ(tensor->GetFormat(), attr.storage_format);
  EXPECT_EQ(tensor->GetPlacement(), data->GetPlacement());
  EXPECT_EQ(tensor->GetSize(), data->GetSize());
  EXPECT_EQ(tensor->GetAddr(), data->GetAddr());
  EXPECT_EQ(tensor->MutableTensorData().Free(), ge::GRAPH_SUCCESS);
  EXPECT_EQ(tensor->GetAddr(), data->GetAddr());
  const auto *identity_tensor = reinterpret_cast<const Tensor *>(events[5U]);
  ASSERT_NE(identity_tensor, nullptr);
  EXPECT_EQ(identity_tensor->GetOriginShape(), shape.GetOriginShape());
  EXPECT_EQ(identity_tensor->GetStorageShape(), shape.GetStorageShape());
  EXPECT_EQ(identity_tensor->GetDataType(), attr.data_type);
  EXPECT_EQ(identity_tensor->GetFormat(), attr.storage_format);
  const auto *out_shape = reinterpret_cast<const StorageShape *>(events[3U]);
  ASSERT_NE(out_shape, nullptr);
  EXPECT_NE(out_shape, &shape);
  EXPECT_EQ(out_shape->GetOriginShape(), shape.GetOriginShape());
  EXPECT_EQ(out_shape->GetStorageShape(), shape.GetStorageShape());
  for (const auto index : {4U, 6U}) {
    const auto *out_data = reinterpret_cast<const GertTensorData *>(events[index]);
    ASSERT_NE(out_data, nullptr);
    EXPECT_NE(out_data, data);
    EXPECT_EQ(out_data->GetAddr(), data->GetAddr());
    EXPECT_EQ(out_data->GetSize(), data->GetSize());
    EXPECT_EQ(out_data->GetPlacement(), data->GetPlacement());
    EXPECT_EQ(out_data->GetStreamId(), data->GetStreamId());
    EXPECT_EQ(out_data->GetGertMemBlock(), data->GetGertMemBlock());
  }
  EXPECT_EQ(events[7U], events[2U]);
  EXPECT_EQ(events[8U], 0U);
  EXPECT_EQ(events[9U], 0U);
}

void BuildIdentityGraph(ProgramInfo &program, const kernel::BuildTensorAttr &attr) {
  auto &main = program.main;
  auto &steps = main.regions[0U].steps;
  AppendProbe(main, "seed_identity_inputs", "Om2SeedIdentityProbe", {}, {1U, 2U, 10U});
  ge::ExecuteGraph graph("lightweight_identity");
  ASSERT_NO_FATAL_FAILURE(AppendBuiltin(main, graph, "BuildRefTensor", {1U, 2U, 3U}, {4U}));
  ASSERT_NO_FATAL_FAILURE(AppendBuiltin(main, graph, "IdentityShape", {1U}, {5U}));
  ASSERT_NO_FATAL_FAILURE(AppendBuiltin(main, graph, "IdentityAddr", {2U}, {6U}));
  ASSERT_NO_FATAL_FAILURE(AppendBuiltin(main, graph, "IdentityShapeAndAddr", {5U, 6U}, {7U, 8U}));
  ASSERT_NO_FATAL_FAILURE(AppendBuiltin(main, graph, "PointFromInputs", {4U, 10U}, {9U, 11U}));
  AppendProbe(main, "observe_identity_outputs", "Om2ObserveIdentityProbe", {4U, 5U, 6U, 7U, 8U, 9U, 11U}, {});
  ASSERT_NO_FATAL_FAILURE(BindNativeIdentityMetadata(program, graph));
  const auto *metadata = reinterpret_cast<const ContinuousBuffer *>(program.resources.compute_node_infos.data());
  const auto *source_info = metadata->Get<ComputeNodeInfo>(main.kernels[4U].compute_node_index);
  ASSERT_NE(source_info, nullptr);
  const auto *source_desc = source_info->GetInputTdInfo(0U);
  ASSERT_NE(source_desc, nullptr);
  EXPECT_EQ(source_desc->GetFormat(), attr.storage_format);
  EXPECT_EQ(source_desc->GetExpandDimsType().GetFullSize(), 3U);
  for (uint32_t i = 0U; i < main.kernels.size(); ++i) {
    ProgramStep step;
    step.kernel_index = i;
    steps.push_back(step);
  }
  main.kernel_dependencies = {{0U, 1U}, {0U, 2U}, {0U, 3U}, {0U, 5U}, {1U, 5U}, {1U, 6U},
                              {2U, 4U}, {2U, 6U}, {3U, 4U}, {3U, 6U}, {4U, 6U}, {5U, 6U}};
}

void PrepareIdentityProgram(ProgramInfo &program, kernel::BuildTensorAttr &attr) {
  auto &main = program.main;
  main.kernels.clear();
  auto &steps = main.regions[0U].steps;
  steps.clear();
  program.chains.resize(12U);
  for (uint32_t i = 1U; i < program.chains.size(); ++i) {
    program.chains[i] = {i, ChainSourceKind::kKernelOutput};
  }
  program.chains[3U].source_kind = ChainSourceKind::kConstant;

  attr.placement = kOnDeviceHbm;
  attr.data_type = ge::DT_INT32;
  attr.storage_format.SetOriginFormat(ge::FORMAT_NHWC);
  attr.storage_format.SetStorageFormat(ge::FORMAT_NCHW);
  attr.storage_format.SetExpandDimsType(ExpandDimsType("010"));
  ExecConstPacker packer;
  ASSERT_EQ(packer.Add(3U, &attr, sizeof(attr), false), ge::GRAPH_SUCCESS);
  ASSERT_EQ(packer.Finalize(program), ge::GRAPH_SUCCESS);

  ASSERT_NO_FATAL_FAILURE(BuildIdentityGraph(program, attr));
}

void AddIdentityLoadEvidence(ProgramBodyCodegenResult &generated) {
  for (auto &artifact : generated.artifacts) {
    if (std::string(GertGetStr(artifact.file_name)) != "runtime/om2_dyn_runtime.cc") {
      continue;
    }
    std::string source(reinterpret_cast<const char *>(artifact.data.get()), artifact.data_size);
    source += R"PROBE(
extern "C" OM2_EXPORT uint32_t Om2IdentityLoadEvidence(GertModelHandle handle) {
  auto &runtime = om2::AsRuntime(*static_cast<om2::Runtime *>(handle));
  const auto &main = runtime.kOm2Model.program.main;
  if (main.size < 5U || runtime.chains_.size() < 9U) { return 0U; }
  uint32_t flags = 0U;
  for (uint32_t i = 0U; i < 2U; ++i) {
    const auto kernel = main[3U + i];
    if (kernel.impl_type == om2::kRunFuncImpl && kernel.output_policy == om2::kOutputsCreator) { flags |= 1U << i; }
  }
  for (uint32_t i = 0U; i < 3U; ++i) {
    auto &chain = runtime.chains_[6U + i];
    if (chain.GetValue<void *>() != nullptr && chain.HasDeleter()) { flags |= 4U << i; }
  }
  return flags;
}
)PROBE";
    artifact.data = GertMakeFileData(source.data(), source.size());
    artifact.data_size = source.size();
    return;
  }
  FAIL() << "Generated runtime TU is missing";
}

void CompileIdentityProgram(ProgramInfo &program, size_t threads, bool release, GertModelDataFile &so) {
  auto &main = program.main;
  const std::string optimization = release ? "-O2 -fvisibility=hidden" : "-O0";
  ge::GetThreadLocalContext().SetGraphOption(
      {{"ge.buildConfig", "make -s CXXFLAGS='-std=c++17 -fPIC " + optimization +
                              " -D_GLIBCXX_USE_CXX11_ABI=0' "
                              "LDLIBS='-lgert -lregister -lopp_registry -lmetadef -lacl_rt -lc_sec'"}});
  ProgramBodyCodegenOption option;
  option.model_name = "lightweight_identity_probe";
  option.source_file_name = option.model_name + ".cpp";
  option.makefile_file_name = "Makefile";
  option.reserved_thread_num = threads;
  ProgramBodyCodegenResult generated;
  ASSERT_EQ(program_body_fixture::GenerateLoadFixture(program, option, generated, threads > 1U), ge::SUCCESS);
  std::string source;
  for (const auto &artifact : generated.artifacts) {
    source.append(reinterpret_cast<const char *>(artifact.data.get()), artifact.data_size);
  }
  EXPECT_EQ(main.kernels[3U].impl_type, KernelImplType::kRunFuncImpl);
  EXPECT_EQ(main.kernels[4U].impl_type, KernelImplType::kRunFuncImpl);
  EXPECT_EQ(main.kernels[4U].output_policy, OutputCreatePolicy::kOutputsCreator);
  EXPECT_TRUE(main.kernels[4U].require_compute_node_info);
  // Native creator actions are reconstructed from decoded policies instead of stored slot-zero records.
  EXPECT_EQ(source.find("{0U, true, false, 3U, 0U, 0U}"), std::string::npos);
  EXPECT_EQ(source.find("{0U, true, false, 4U, 0U, 0U}"), std::string::npos);
  EXPECT_EQ(source.find("ShareFrom("), std::string::npos);
  ASSERT_NO_FATAL_FAILURE(AddIdentityLoadEvidence(generated));
  ASSERT_EQ(
      ge::Om2Utils::CompileGeneratedCppToSo(generated.artifacts, {option.model_name, option.model_name, 0U}, so, false),
      ge::SUCCESS);

  ASSERT_NO_FATAL_FAILURE(AuditIdentityUndefinedSymbols(so));
}

void ExecuteIdentityProgram(ProgramInfo &program, const kernel::BuildTensorAttr &attr, const GertModelDataFile &so) {
  CountedBlock first_block;
  GertTensorData first(48U, kOnHost, 0, &first_block);
  CountedBlock second_block;
  GertTensorData second(24U, kOnHost, 0, &second_block);
  StorageShape shape{{2, 3}, {4, 6}};
  std::array<uintptr_t, 10U> events{};
  events[1U] = reinterpret_cast<uintptr_t>(&first);
  IdentityModelRunner runner;
  ASSERT_NO_FATAL_FAILURE(runner.Open(so));
  ASSERT_EQ(runner.Load(program, reinterpret_cast<void **>(events.data())), ACL_SUCCESS);
  // Before any Run, both native policies decode correctly and all creator-owned outputs exist.
  EXPECT_EQ(runner.LoadEvidence(), 31U);

  EXPECT_NE(runner.Run(), ACL_SUCCESS);
  events[0U] = reinterpret_cast<uintptr_t>(&shape);
  for (auto *data : {&first, &first, &second}) {
    events[1U] = reinterpret_cast<uintptr_t>(data);
    ASSERT_EQ(runner.Run(), ACL_SUCCESS);
    ASSERT_NO_FATAL_FAILURE(CheckIdentityOutput(events, shape, attr, *data));
    EXPECT_EQ(first_block.GetCount(0), data == &first ? 3U : 1U);
    EXPECT_EQ(second_block.GetCount(0), data == &second ? 3U : 1U);
  }
  ASSERT_EQ(runner.Unload(), ACL_SUCCESS);
  EXPECT_EQ(first_block.GetCount(0), 1U);
  EXPECT_EQ(second_block.GetCount(0), 1U);
  ASSERT_EQ(runner.Load(program, reinterpret_cast<void **>(events.data())), ACL_SUCCESS);
  EXPECT_EQ(runner.LoadEvidence(), 31U);
  events[1U] = reinterpret_cast<uintptr_t>(&first);
  ASSERT_EQ(runner.Run(), ACL_SUCCESS);
  EXPECT_EQ(first_block.GetCount(0), 3U);
  EXPECT_EQ(second_block.GetCount(0), 1U);
  const auto *reloaded = reinterpret_cast<const GertTensorData *>(events[6U]);
  ASSERT_NE(reloaded, nullptr);
  EXPECT_EQ(reloaded->GetAddr(), first.GetAddr());
  EXPECT_EQ(reloaded->GetGertMemBlock(), first.GetGertMemBlock());
  ASSERT_EQ(runner.Unload(), ACL_SUCCESS);
  EXPECT_EQ(first_block.GetCount(0), 1U);
  EXPECT_EQ(second_block.GetCount(0), 1U);
}

TEST_P(LightweightIdentityUT, GeneratedSoPreservesShapesAddressOwnershipAndBorrowedChainsAcrossRuns) {
  const ge::om2_test::ScopedEnvVar workers("MAX_RUNTIME_CORE_NUMBER", std::to_string(std::get<0>(GetParam())).c_str());
  GertRuntimeStub stub;
  auto program = program_body_fixture::RegistryBindingProgram(false);
  kernel::BuildTensorAttr attr{};
  ASSERT_NO_FATAL_FAILURE(PrepareIdentityProgram(program, attr));
  GertModelDataFile so;
  ASSERT_NO_FATAL_FAILURE(CompileIdentityProgram(program, std::get<0>(GetParam()), std::get<1>(GetParam()), so));
  ASSERT_NO_FATAL_FAILURE(ExecuteIdentityProgram(program, attr, so));
}

void CountPointOldValue(void *value) {
  ++*static_cast<uintptr_t *>(value);
}

ge::graphStatus SeedPointOwnership(KernelContext *context) {
  auto *events = context->GetInputValue<uintptr_t *>(0U);
  context->GetOutput(0U)->Set(&events[0U], CountPointOldValue);
  context->GetOutput(1U)->Set(reinterpret_cast<void *>(events[2U]), nullptr);
  context->GetOutput(2U)->Set(&events[1U], CountPointOldValue);
  return ge::GRAPH_SUCCESS;
}
ge::graphStatus ObservePointOwnership(KernelContext *context) {
  auto *events = context->GetInputValue<uintptr_t *>(0U);
  if (context->GetInputValue<void *>(1U) != reinterpret_cast<void *>(events[2U]) ||
      context->GetInputValue<void *>(2U) != &events[1U] ||
      context->GetInputValue<void *>(3U) != reinterpret_cast<void *>(events[2U])) {
    return ge::GRAPH_FAILED;
  }
  for (size_t i = 1U; i < 4U; ++i) {
    if (context->GetInput(i)->HasDeleter()) {
      return ge::GRAPH_FAILED;
    }
  }
  ++events[3U];
  return ge::GRAPH_SUCCESS;
}
REGISTER_KERNEL(Om2SeedPointOwnership).RunFunc(SeedPointOwnership);
REGISTER_KERNEL(Om2ObservePointOwnership).RunFunc(ObservePointOwnership);

void CheckPointOwnershipRuns(const GertModelDataFile &so) {
  std::array<uintptr_t, 4U> events{};
  std::array<uintptr_t, 2U> borrowed{{17U, 29U}};
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_TRUE(runner.Open(so)) << runner.Error();
  GertModelDynamicLoadConfig dynamic;
  dynamic.rt_session = events.data();
  GertModelLoadConfig load;
  load.dynamic_config = &dynamic;
  ASSERT_EQ(runner.Load(load), ACL_SUCCESS);
  for (uintptr_t i = 1U; i <= 3U; ++i) {
    events[2U] = reinterpret_cast<uintptr_t>(&borrowed[i % borrowed.size()]);
    ASSERT_EQ(runner.Run(GertModelRunConfig{}), ACL_SUCCESS);
    EXPECT_EQ(events[0U], i);
    EXPECT_EQ(events[1U], i);
    EXPECT_EQ(events[3U], i);
  }
  ASSERT_EQ(runner.Unload(), ACL_SUCCESS);
  EXPECT_EQ(events[0U], 3U);
  EXPECT_EQ(events[1U], 3U);
}

TEST_P(LightweightIdentityUT, PointPreservesOldDeleterBorrowingSelfAliasAndEmptyOrMultiplePairs) {
  GertRuntimeStub stub;
  auto program = program_body_fixture::RegistryBindingProgram(false);
  program.main.kernels.clear();
  program.main.regions[0U].steps.clear();
  program.chains.resize(5U);
  for (uint32_t i = 1U; i < program.chains.size(); ++i) {
    program.chains[i] = {i, ChainSourceKind::kKernelOutput};
  }
  auto &main = program.main;
  AppendProbe(main, "seed_point_ownership", "Om2SeedPointOwnership", {}, {1U, 2U, 3U});
  main.kernels.push_back(program_body_fixture::PointKernel());
  main.kernels.push_back(program_body_fixture::PointKernel({2U, 3U, 2U}, {1U, 3U, 4U}));
  AppendProbe(main, "observe_point_ownership", "Om2ObservePointOwnership", {1U, 3U, 4U}, {});
  for (uint32_t i = 0U; i < main.kernels.size(); ++i) {
    ProgramStep step;
    step.kernel_index = i;
    main.regions[0U].steps.push_back(step);
    if (i > 0U) {
      main.kernel_dependencies.push_back({i - 1U, i});
    }
  }
  const auto threads = std::get<0>(GetParam());
  const ge::om2_test::ScopedEnvVar workers("MAX_RUNTIME_CORE_NUMBER", std::to_string(threads).c_str());
  ASSERT_EQ(ProgramOptimizer(
                ProgramOptimizeOption{threads > 1U ? ProgramOptimizeMode::kMultithread : ProgramOptimizeMode::kSerial})
                .Run(program),
            ge::SUCCESS);
  const std::string flags = std::get<1>(GetParam()) ? "-O2 -fvisibility=hidden" : "-O0";
  ge::GetThreadLocalContext().SetGraphOption(
      {{"ge.buildConfig", "make -s CXXFLAGS='-std=c++17 -fPIC " + flags +
                              " -D_GLIBCXX_USE_CXX11_ABI=0' "
                              "LDLIBS='-lgert -lregister -lopp_registry -lmetadef -lacl_rt -lc_sec'"}});
  ProgramBodyCodegenOption option;
  option.model_name = "point_ownership";
  option.source_file_name = "point_ownership.cpp";
  option.makefile_file_name = "Makefile";
  option.reserved_thread_num = threads;
  ProgramBodyCodegenResult generated;
  ASSERT_EQ(program_body_fixture::GenerateLoadFixture(program, option, generated, threads > 1U), ge::SUCCESS);
  for (const auto &artifact : generated.artifacts) {
    const std::string_view source(reinterpret_cast<const char *>(artifact.data.get()), artifact.data_size);
    EXPECT_EQ(source.find("PointInputPairs"), std::string_view::npos);
    EXPECT_EQ(source.find("OM2_RUNTIME_POINT"), std::string_view::npos);
  }
  GertModelDataFile so;
  ASSERT_EQ(
      ge::Om2Utils::CompileGeneratedCppToSo(generated.artifacts, {option.model_name, option.model_name, 0U}, so, false),
      ge::SUCCESS);
  ASSERT_NO_FATAL_FAILURE(CheckPointOwnershipRuns(so));
}
INSTANTIATE_TEST_SUITE_P(SequentialAndMultiThreadDebugAndRelease, LightweightIdentityUT,
                         testing::Combine(testing::Values(1U, 3U), testing::Values(false, true)));
}  // namespace
}  // namespace om2
}  // namespace gert
