/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef GE_TESTS_OM2_PROGRAM_BODY_CODEGEN_FIXTURE_H_
#define GE_TESTS_OM2_PROGRAM_BODY_CODEGEN_FIXTURE_H_

#include <gtest/gtest.h>
#include <cstring>
#include "register/kernel_registry.h"
#include "graph/fast_graph/execute_graph.h"
#include "graph/utils/attr_utils.h"
#include "base/registry/op_impl_space_registry_v2.h"
#include "framework/runtime/model_desc.h"
#include "securec.h"

#include <array>
#include <cstdint>
#include <memory>
#include <fstream>
#include <sys/mman.h>
#include <unistd.h>
#include <string>
#include <set>

#include "common/helper/om2/om2_utils.h"
#include "common/om2/dynamic_codegen/info_collect/exec_const_packer.h"
#include "common/om2/dynamic_codegen/info_collect/kernel_code_builder.h"
#include "common/om2/dynamic_codegen/info_collect/kernel/memory/memory_kernel_code_builder.h"
#include "common/om2/dynamic_codegen/program_body_codegen.h"
#include "common/om2/codegen/emitter/stable_parts/stable_part_provider.h"
#include "common/om2/dynamic_codegen/multithread_schedule_desc.h"
#include "common/om2/dynamic_runtime/om2_dyn_runtime_api.h"
#include "exe_graph/lowering/buffer_pool.h"
#include "common/om2/dynamic_codegen/prepare/model_desc_builder.h"
#include "depends/ascendcl/src/ascendcl_stub.h"
#include "../../graph/load/om2_package_test_utils.h"
#include "../../../../common/om2_generated_model_runner.h"

namespace gert {
namespace om2 {
namespace program_body_fixture {
// Test-only adapter: compilation chooses available views; Load chooses worker count.
inline ge::Status GenerateLoadFixture(ProgramInfo &program, const ProgramBodyCodegenOption &option,
                                      ProgramVariantsCodegenResult &generated, const bool include_mt = true) {
  ProgramVariants variants;
  variants.serial = program;
  if (include_mt) {
    variants.multithread = std::make_unique<ProgramInfo>(program);
  }
  const auto status = ProgramBodyCodegen().Generate(variants, option, generated);
  if (status == ge::SUCCESS) {
    program.exec_const_blob = generated.exec_const_blob;
  }
  return status;
}
inline ge::Status GenerateLoadFixture(ProgramInfo &program, const ProgramBodyCodegenOption &option,
                                      ProgramBodyCodegenResult &generated, const bool include_mt = true) {
  ProgramVariantsCodegenResult variants;
  const auto status = GenerateLoadFixture(program, option, variants, include_mt);
  generated.artifacts = std::move(variants.artifacts);
  return status;
}
inline bool BuildFixtureSchedule(const ProgramInfo &program, const size_t workers,
                                 ::om2::multithread::MultiThreadSchedule &schedule) {
  MultiThreadScheduleDescStorage input;
  if (BuildMultiThreadScheduleDesc(program.main, input) != ge::GRAPH_SUCCESS) {
    return false;
  }
  std::vector<::om2::KernelDef> main(program.main.kernels.size());
  for (size_t i = 0U; i < main.size(); ++i) {
    main[i].impl_type = static_cast<uint32_t>(program.main.kernels[i].impl_type);
  }
  ::om2::multithread::MultiThreadScheduleDescControl control{};
  ::om2::multithread::Diagnostic diagnostic;
  return ::om2::multithread::BuildMultiThreadSchedule(input.View(control),
                                                      ::om2::KernelArrayRef{main.data(), main.size()}, workers,
                                                      schedule, diagnostic) == ::om2::multithread::BuildStatus::kOk;
}
inline ge::graphStatus LifecycleInit(KernelContext *context) {
  auto *events = context->GetInputValue<uintptr_t *>(0U);
  if (events == nullptr) {
    return ge::GRAPH_FAILED;
  }
  ++events[0];
  events[3] = reinterpret_cast<uintptr_t>(context->GetInputValue<void *>(1U));
  context->GetOutput(0U)->Set(new uint64_t(0U), nullptr);
  return ge::GRAPH_SUCCESS;
}
inline ge::graphStatus LifecycleMain(KernelContext *context) {
  auto *events = context->GetInputValue<uintptr_t *>(0U);
  auto *resource = context->GetInputValue<uint64_t *>(2U);
  if (events == nullptr || resource == nullptr || events[1] >= 4U) {
    return ge::GRAPH_FAILED;
  }
  events[4U + events[1]] = reinterpret_cast<uintptr_t>(context->GetInputValue<void *>(1U));
  ++events[1];
  ++*resource;
  return ge::GRAPH_SUCCESS;
}
inline ge::graphStatus LifecycleDeinit(KernelContext *context) {
  auto *events = context->GetInputValue<uintptr_t *>(0U);
  auto *resource = context->GetOutput(0U)->GetValue<uint64_t *>();
  if (events == nullptr || resource == nullptr) {
    return ge::GRAPH_FAILED;
  }
  ++events[2];
  events[8] = reinterpret_cast<uintptr_t>(context->GetInputValue<void *>(1U));
  events[9] = *resource;
  delete resource;
  context->GetOutput(0U)->Set(nullptr, nullptr);
  return ge::GRAPH_SUCCESS;
}
inline ge::graphStatus PartialInitFailure(KernelContext *context) {
  auto *events = context->GetInputValue<uintptr_t *>(0U);
  if (events == nullptr) {
    return ge::GRAPH_FAILED;
  }
  ++events[0];
  context->GetOutput(0U)->Set(new uintptr_t *(events), [](void *pointer) {
    auto *owned = static_cast<uintptr_t **>(pointer);
    ++(*owned)[2];
    delete owned;
  });
  return ge::GRAPH_FAILED;
}
inline ge::graphStatus ReadModelRegistry(KernelContext *context) {
  auto *events = context->GetInputValue<uintptr_t *>(0U);
  auto *model = context->GetInputValue<gert::ModelDesc *>(1U);
  if (events == nullptr || model == nullptr || model->GetSpaceRegistries() == nullptr) {
    return ge::GRAPH_FAILED;
  }
  auto *registries = model->GetSpaceRegistries();
  auto *registry = registries->at(static_cast<size_t>(gert::OppImplVersionTag::kOpp)).get();
  events[1] = reinterpret_cast<uintptr_t>(model);
  events[2] = reinterpret_cast<uintptr_t>(registries);
  events[3] = reinterpret_cast<uintptr_t>(registry);
  ++events[4];
  return registry != nullptr ? ge::GRAPH_SUCCESS : ge::GRAPH_FAILED;
}
inline ge::graphStatus ReadRegistryValue(KernelContext *context) {
  auto *events = context->GetInputValue<uintptr_t *>(0U);
  if (events == nullptr) {
    return ge::GRAPH_FAILED;
  }
  events[1] = reinterpret_cast<uintptr_t>(context->GetInputValue<void *>(1U));
  ++events[4];
  return ge::GRAPH_SUCCESS;
}
inline ge::graphStatus CheckExecConst(KernelContext *context) {
  const uint64_t expected[] = {0U, 0xABU, 0x12345678U, 0xFEDCBA9876543210ULL};
  for (size_t i = 0U; i < 4U; ++i) {
    if (reinterpret_cast<uintptr_t>(context->GetInputValue<void *>(i)) != expected[i]) {
      return ge::GRAPH_FAILED;
    }
  }
  const auto *text = context->GetInputValue<const char *>(4U);
  const auto *empty = context->GetInputValue<const char *>(6U);
  auto *first = context->GetInputValue<char *>(7U);
  const auto *second = context->GetInputValue<const char *>(8U);
  if (text == nullptr || empty == nullptr || first == nullptr || second == nullptr ||
      text != context->GetInputValue<const char *>(5U) || std::strcmp(text, "abc") != 0 || *empty != '\0' ||
      first == second || reinterpret_cast<uintptr_t>(text) % 16U != 0U ||
      reinterpret_cast<uintptr_t>(empty) % 16U != 0U || reinterpret_cast<uintptr_t>(first) % 16U != 0U ||
      reinterpret_cast<uintptr_t>(second) % 16U != 0U || std::memcmp(first, "abcdefghijklmnop", 16U) != 0) {
    return ge::GRAPH_FAILED;
  }
  first[0] = 'X';
  return std::memcmp(second, "abcdefghijklmnop", 16U) == 0 ? ge::GRAPH_SUCCESS : ge::GRAPH_FAILED;
}

inline void UseRegisteredKernel(KernelProgramInfo &kernel, const char *type, std::vector<KernelPortInfo> inputs,
                                std::vector<KernelPortInfo> outputs = {}) {
  kernel.kernel_type = type;
  kernel.impl_type = KernelImplType::kRunFuncImpl;
  kernel.code_builder.reset();
  kernel.inputs = std::move(inputs);
  kernel.outputs = std::move(outputs);
}

inline std::vector<uint8_t> SerializePool(const bg::BufferPool &pool) {
  size_t size = 0U;
  const auto bytes = pool.Serialize(size);
  if (bytes == nullptr) {
    ADD_FAILURE() << "BufferPool serialization failed";
    return {};
  }
  return {bytes.get(), bytes.get() + size};
}

inline KernelProgramInfo PointKernel(const std::vector<uint32_t> &inputs = {},
                                     const std::vector<uint32_t> &outputs = {}) {
  ge::ExecuteGraph graph("point_probe");
  const auto *node = graph.AddNode(std::make_shared<ge::OpDesc>("point", "PointFromInputs"));
  auto builder = KernelCodeBuilderFactory::GetInstance().Create("PointFromInputs");
  KernelProgramInfo kernel;
  if (node == nullptr || builder == nullptr) {
    ADD_FAILURE() << "Point builder unavailable";
    return kernel;
  }
  EXPECT_EQ(builder->Collect(KernelCollectContext(*node, inputs, outputs, {}, {}), kernel), ge::GRAPH_SUCCESS);
  kernel.impl_type = builder->GetImplType();
  kernel.code_builder = std::move(builder);
  return kernel;
}

inline ProgramInfo RegistryBindingProgram(const bool bind_registry_directly) {
  ProgramInfo program;
  bg::BufferPool empty;
  program.resources.buffer = SerializePool(empty);
  program.resources.compute_node_infos = SerializePool(empty);
  program.resources.kernel_extend_infos = SerializePool(empty);
  bg::BufferPool model;
  bg::BufferPool::BufId model_id = 0U;
  EXPECT_EQ(BuildModelDescBuffer({}, {}, {}, model, model_id), ge::GRAPH_SUCCESS);
  program.resources.model_desc = SerializePool(model);
  program.chains.resize(bind_registry_directly ? 3U : 2U);
  for (uint32_t i = 0U; i < program.chains.size(); ++i) {
    program.chains[i].index = i;
  }
  program.chains[0].source_kind = ChainSourceKind::kRuntimeBinding;
  program.chains[0].binding_kind = ChainBindingKind::kRtSession;
  program.chains[0].binding_phase = ChainBindingPhase::kLoad;
  program.chains[1].source_kind = ChainSourceKind::kRuntimeBinding;
  program.chains[1].binding_kind = ChainBindingKind::kModelDesc;
  program.chains[1].binding_phase = ChainBindingPhase::kLoad;
  program.chains[1].source_index = 0;
  if (bind_registry_directly) {
    program.chains[2].source_kind = ChainSourceKind::kRuntimeBinding;
    program.chains[2].binding_kind = ChainBindingKind::kSpaceRegistry;
    program.chains[2].binding_phase = ChainBindingPhase::kLoad;
    program.chains[2].source_index = 0;
  }
  KernelProgramInfo kernel;
  kernel.execution_node_name = "registry_binding_probe";
  kernel.kernel_type = "Om2TestRegistryBindingProbe";
  kernel.impl_type = KernelImplType::kCodegenImpl;
  kernel.output_policy = OutputCreatePolicy::kTemporary;
  UseRegisteredKernel(kernel, "Om2TestReadModelRegistry", {{0U, Om2ValueType::kVoidPtr}, {1U, Om2ValueType::kVoidPtr}});
  program.main.kernels.push_back(std::move(kernel));
  program.main.regions.resize(1U);
  program.main.root_region_index = 0U;
  ProgramStep step;
  step.kernel_index = 0U;
  program.main.regions[0].steps.push_back(step);
  return program;
}

inline ProgramInfo LifecycleProgram() {
  ProgramInfo program;
  bg::BufferPool empty;
  program.resources.buffer = SerializePool(empty);
  program.resources.compute_node_infos = SerializePool(empty);
  program.resources.kernel_extend_infos = SerializePool(empty);
  bg::BufferPool model;
  bg::BufferPool::BufId id = 0U;
  EXPECT_EQ(BuildModelDescBuffer({}, {}, {}, model, id), ge::GRAPH_SUCCESS);
  program.resources.model_desc = SerializePool(model);
  program.chains.resize(3U);
  for (uint32_t i = 0U; i < program.chains.size(); ++i) {
    program.chains[i].index = i;
  }
  program.chains[0].source_kind = ChainSourceKind::kRuntimeBinding;
  program.chains[0].binding_kind = ChainBindingKind::kRtSession;
  program.chains[0].binding_phase = ChainBindingPhase::kLoad;
  program.chains[1].source_kind = ChainSourceKind::kRuntimeBinding;
  program.chains[1].binding_kind = ChainBindingKind::kExternalAllocator;
  // The collector assigns this lifecycle slot to Load; each Run then rebinds it.
  program.chains[1].binding_phase = ChainBindingPhase::kLoad;
  program.chains[2].source_kind = ChainSourceKind::kKernelOutput;
  ProgramBlock *blocks[] = {&program.init, &program.main, &program.deinit};
  for (size_t phase = 0U; phase < 3U; ++phase) {
    KernelProgramInfo kernel;
    kernel.execution_node_name = "lifecycle_\"probe\\phase\n" + std::to_string(phase);
    kernel.kernel_type = "Om2TestLifecycleProbe";
    kernel.impl_type = KernelImplType::kCodegenImpl;
    kernel.output_policy = OutputCreatePolicy::kTemporary;
    const char *types[] = {"Om2TestLifecycleInit", "Om2TestLifecycleMain", "Om2TestLifecycleDeinit"};
    std::vector<KernelPortInfo> inputs{{0U, Om2ValueType::kVoidPtr}, {1U, Om2ValueType::kVoidPtr}};
    if (phase == 1U) {
      inputs.push_back({2U, Om2ValueType::kVoidPtr});
    }
    UseRegisteredKernel(
        kernel, types[phase], std::move(inputs),
        phase == 1U ? std::vector<KernelPortInfo>{} : std::vector<KernelPortInfo>{{2U, Om2ValueType::kVoidPtr}});
    blocks[phase]->kernels.push_back(std::move(kernel));
    blocks[phase]->regions.resize(1U);
    blocks[phase]->root_region_index = 0U;
    ProgramStep step;
    step.kernel_index = 0U;
    blocks[phase]->regions[0].steps.push_back(step);
  }
  return program;
}

inline ProgramInfo StreamCoreProgram() {
  auto program = LifecycleProgram();
  program.init = {};
  program.deinit = {};
  program.chains.clear();
  auto &kernel = program.main.kernels[0U];
  UseRegisteredKernel(kernel, "Om2TestStreamCoreProbe", {});
  return program;
}

inline ProgramBodyCodegenOption StreamCoreOption(const size_t threads, const bool enable_limits = true) {
  ProgramBodyCodegenOption option;
  option.model_name = "stream_core_" + std::to_string(threads) + (enable_limits ? "" : "_disabled");
  option.source_file_name = option.model_name + ".cpp";
  option.makefile_file_name = "Makefile";
  option.reserved_thread_num = threads;
  if (enable_limits) {
    option.stream_cube_cores = 10;
    option.stream_vector_cores = 20;
    option.set_deterministic_level = true;
    option.deterministic_level = 2;
  }
  return option;
}

inline KernelProgramInfo MixedOutputKernel(const char *name, const char *type, std::vector<KernelPortInfo> inputs,
                                           std::vector<KernelPortInfo> outputs = {}) {
  KernelProgramInfo kernel;
  kernel.execution_node_name = name;
  UseRegisteredKernel(kernel, type, std::move(inputs), std::move(outputs));
  kernel.output_policy = OutputCreatePolicy::kOutputsCreator;
  return kernel;
}

inline KernelProgramInfo SparseCopyOutputKernel() {
  ge::ExecuteGraph graph("output_init");
  auto desc = std::make_shared<ge::OpDesc>("sparse_copy_outputs", "PrepareCopyFlowResult");
  EXPECT_TRUE(ge::AttrUtils::SetInt(desc, "copy_flow_count", 2));
  const auto *node = graph.AddNode(desc);
  auto builder = KernelCodeBuilderFactory::GetInstance().Create("PrepareCopyFlowResult");
  const std::vector<uint32_t> inputs(12U, 0U), outputs{6U, 4U};
  KernelProgramInfo copy;
  EXPECT_EQ(builder->Collect(KernelCollectContext(*node, inputs, outputs, {}, {}), copy), ge::GRAPH_SUCCESS);
  copy.execution_node_name = "sparse_copy_outputs";
  copy.impl_type = KernelImplType::kEmptyImpl;
  copy.code_builder = std::move(builder);
  return copy;
}

inline ProgramInfo MixedOutputInitProgram() {
  auto program = LifecycleProgram();
  program.chains.resize(7U);
  for (uint32_t index = 3U; index < program.chains.size(); ++index) {
    program.chains[index] = {index, ChainSourceKind::kKernelOutput};
  }
  program.init.kernels.clear();
  program.main.kernels.clear();
  program.init.kernels.push_back(MixedOutputKernel("registered_output", "Om2MixedOutputInitProbe",
                                                   {{0U, Om2ValueType::kVoidPtr}}, {{2U, Om2ValueType::kVoidPtr}}));
  KernelProgramInfo batch;
  batch.execution_node_name = "empty_batch";
  batch.kernel_type = "AllocBatchHbm";
  batch.impl_type = KernelImplType::kEmptyImpl;
  batch.output_policy = OutputCreatePolicy::kCodegenImpl;
  batch.code_builder = CreateEmptyBatchHbmOutputCodeBuilder(3U);
  program.init.kernels.push_back(batch);
  auto identity = batch;
  identity.execution_node_name = "empty_identity";
  identity.kernel_type = "IdentityShape";
  identity.code_builder = KernelCodeBuilderFactory::GetInstance().Create("IdentityShape");
  program.init.kernels.push_back(std::move(identity));
  program.init.kernels.push_back(MixedOutputKernel("check_init", "Om2MixedOutputCheckInit",
                                                   {{0U, Om2ValueType::kVoidPtr},
                                                    {3U, Om2ValueType::kVoidPtr},
                                                    {4U, Om2ValueType::kVoidPtr},
                                                    {6U, Om2ValueType::kVoidPtr}}));

  program.main.kernels.push_back(SparseCopyOutputKernel());
  program.main.kernels.push_back(MixedOutputKernel("fail_output", "Om2MixedOutputFail",
                                                   {{0U, Om2ValueType::kVoidPtr},
                                                    {4U, Om2ValueType::kVoidPtr},
                                                    {6U, Om2ValueType::kVoidPtr},
                                                    {5U, Om2ValueType::kVoidPtr}}));
  program.main.kernels.push_back(
      MixedOutputKernel("later_output", "Om2MixedOutputLater", {{0U, Om2ValueType::kVoidPtr}}));
  return program;
}

inline void BuildExecConstProgram(ProgramInfo &program) {
  program = LifecycleProgram();
  program.init = {};
  program.deinit = {};
  program.chains.resize(11U);
  for (uint32_t i = 2U; i < program.chains.size(); ++i) {
    program.chains[i].index = i;
    program.chains[i].source_kind = ChainSourceKind::kConstant;
  }
  std::vector<KernelPortInfo> inputs;
  for (uint32_t id = 2U; id < 11U; ++id) {
    inputs.push_back({id, Om2ValueType::kVoidPtr});
  }
  UseRegisteredKernel(program.main.kernels[0], "Om2TestExecConst", std::move(inputs));
  ExecConstPacker packer;
  const uint8_t byte = 0xABU;
  const uint32_t word = 0x12345678U;
  const uint64_t long_word = 0xFEDCBA9876543210ULL;
  ASSERT_EQ(packer.Add(2U, nullptr, 0U, false), ge::GRAPH_SUCCESS);
  ASSERT_EQ(packer.Add(3U, &byte, sizeof(byte), false), ge::GRAPH_SUCCESS);
  ASSERT_EQ(packer.Add(4U, &word, sizeof(word), false), ge::GRAPH_SUCCESS);
  ASSERT_EQ(packer.Add(5U, &long_word, sizeof(long_word), false), ge::GRAPH_SUCCESS);
  ASSERT_EQ(packer.Add(6U, "abc", 4U, true), ge::GRAPH_SUCCESS);
  ASSERT_EQ(packer.Add(7U, "abc", 4U, true), ge::GRAPH_SUCCESS);
  ASSERT_EQ(packer.Add(8U, nullptr, 0U, true), ge::GRAPH_SUCCESS);
  ASSERT_EQ(packer.Add(9U, "abcdefghijklmnop", 16U, false), ge::GRAPH_SUCCESS);
  ASSERT_EQ(packer.Add(10U, "abcdefghijklmnop", 16U, false), ge::GRAPH_SUCCESS);
  ASSERT_EQ(packer.Finalize(program), ge::GRAPH_SUCCESS);
}

// A distinct class name prevents the real runtime from supplying the weak overload.
inline std::string LegacyCustomDeserializerSource() {
  std::string factory;
  std::string deserialize;
  EXPECT_EQ(ge::ResolveStablePart(ge::StablePartId::kCreateClassCustomOpFactory, factory), ge::SUCCESS);
  EXPECT_EQ(ge::ResolveStablePart(ge::StablePartId::kCustomKernelDeserializer, deserialize), ge::SUCCESS);
  return R"(#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>
#include "acl/acl_rt.h"
#include "graph/ascend_string.h"
#include "graph/custom_op.h"
#define CustomOpFactory Om2LegacyCustomOpFactory
#define OM2_LOGI(...) ((void)0)
#define OM2_LOGW(...) ((void)0)
#define OM2_LOGE(...) ((void)0)
namespace ge {
)" + factory +
         R"(
BaseCustomOp *CustomOpFactory::CreateOrGetCustomOp(const AscendString &) { return nullptr; }
}
namespace om2 {
struct BinDataInfo { const void *data; uint64_t size; };
)" + deserialize +
         R"(
}
extern "C" int Om2LegacyBackendAvailable() {
  using Factory = ge::BaseCustomOp *(*)(const ge::AscendString &, ge::OpBackend);
  return static_cast<Factory>(&ge::CustomOpFactory::CreateOrGetCustomOp) != nullptr;
}
extern "C" int Om2LegacyDeserialize() {
  const uint8_t bytes[] = {1U, 2U};
  std::unordered_map<std::string, om2::BinDataInfo> binaries{
      {"LegacyRestore_123_CustomKernel.bin", {bytes, sizeof(bytes)}}};
  return om2::DeserializeCustKernelBinaries(binaries);
}
)";
}

}  // namespace program_body_fixture
}  // namespace om2
}  // namespace gert

#endif  // GE_TESTS_OM2_PROGRAM_BODY_CODEGEN_FIXTURE_H_
