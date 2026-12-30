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
#include <limits>
#include <sys/wait.h>
#include <unistd.h>

#include "common/om2/dynamic_codegen/pass/memory_fast_path_pass.h"
#include "common/om2/dynamic_codegen/pass/program_optimizer.h"
#include "core/utils/rt2_tensor_utils.h"
#include "exe_graph/runtime/continuous_vector.h"
#include "exe_graph/runtime/runtime_tensor.h"
#include "graph/fast_graph/execute_graph.h"
#include "program_body_codegen_fixture.h"
#include "register/kernel_registry.h"

namespace gert {
namespace om2 {
namespace {
constexpr uint32_t kAllocator = 1U;
constexpr uint32_t kSizes = 2U;
constexpr uint32_t kAddrs = 3U;
constexpr uint32_t kMemory = 4U;
constexpr uint32_t kTensor = 5U;

ProgramInfo NewMemoryProgram() {
  ProgramInfo program;
  program.resources = program_body_fixture::LifecycleProgram().resources;
  program.main.root_region_index = 0U;
  program.main.regions.resize(1U);
  program.chains.resize(9U);
  for (uint32_t i = 0U; i < program.chains.size(); ++i) {
    program.chains[i] = {i, ChainSourceKind::kKernelOutput};
  }
  program.chains[0U] = {0U, ChainSourceKind::kRuntimeBinding, ChainBindingPhase::kLoad, ChainBindingKind::kRtSession};
  return program;
}

KernelProgramInfo MemoryKernel(const std::string &type) {
  KernelProgramInfo kernel;
  kernel.kernel_type = type;
  kernel.output_policy = OutputCreatePolicy::kOutputsCreator;
  kernel.inputs = {{kAddrs, Om2ValueType::kUnknown}};
  if (type == "AllocBatchHbm") {
    kernel.inputs = {{kAllocator, Om2ValueType::kUnknown}, {kSizes, Om2ValueType::kUnknown}};
    kernel.outputs = {{kAddrs, Om2ValueType::kUnknown}};
  } else if (type == "FreeMemory") {
    kernel.inputs[0U].chain_index = kMemory;
  } else if (type == "FreeTensorMemory") {
    kernel.inputs[0U].chain_index = kTensor;
  }
  return kernel;
}

void AppendMemoryKernel(ProgramBlock &block, KernelProgramInfo kernel) {
  ProgramStep step;
  step.kernel_index = static_cast<uint32_t>(block.kernels.size());
  kernel.execution_node_name = kernel.kernel_type + std::to_string(step.kernel_index);
  block.kernels.push_back(std::move(kernel));
  block.regions[0U].steps.push_back(step);
}

void SetConstantSizes(ProgramInfo &program, const size_t size) {
  auto buffer = ContinuousVector::Create<size_t>(size);
  ASSERT_NE(buffer, nullptr);
  auto *vector = reinterpret_cast<TypedContinuousVector<size_t> *>(buffer.get());
  ASSERT_EQ(vector->SetSize(size), ge::GRAPH_SUCCESS);
  for (size_t i = 0U; i < size; ++i) {
    vector->MutableData()[i] = 32U;
  }
  ExecConstPacker packer;
  ASSERT_EQ(packer.Add(kSizes, buffer.get(), sizeof(ContinuousVector) + size * sizeof(size_t), false),
            ge::GRAPH_SUCCESS);
  ASSERT_EQ(packer.Finalize(program), ge::GRAPH_SUCCESS);
  program.chains[kSizes].source_kind = ChainSourceKind::kConstant;
}

void RunMemoryPass(ProgramInfo &program, const bool expect_changed) {
  MemoryFastPathPass pass;
  EXPECT_STREQ(pass.Name(), "MemoryFastPath");
  bool changed = !expect_changed;
  ASSERT_EQ(pass.Run(program, ProgramOptimizeOption{}, changed), ge::SUCCESS);
  EXPECT_EQ(changed, expect_changed);
}

TEST(MemoryFastPathPassUT, PrunesOnlyConstantEmptyBatchAndPreservesCreator) {
  for (const size_t size : {0U, 1U}) {
    auto program = NewMemoryProgram();
    ASSERT_NO_FATAL_FAILURE(SetConstantSizes(program, size));
    AppendMemoryKernel(program.main, MemoryKernel("AllocBatchHbm"));
    AppendMemoryKernel(program.main, MemoryKernel("FreeBatchHbm"));
    ASSERT_NO_FATAL_FAILURE(RunMemoryPass(program, true));
    const auto expected = size == 0U ? KernelImplType::kEmptyImpl : KernelImplType::kCodegenImpl;
    EXPECT_EQ(program.main.kernels[0U].impl_type, expected);
    EXPECT_EQ(program.main.kernels[1U].impl_type, expected);
    EXPECT_EQ(program.main.kernels[0U].output_policy, OutputCreatePolicy::kCodegenImpl);
    ASSERT_NE(program.main.kernels[0U].code_builder, nullptr);
    const auto spec = program.main.kernels[0U].code_builder->GetOutputInitSpec();
    ASSERT_NE(spec.initializer, nullptr);
    EXPECT_EQ(spec.initializer->symbol, size == 0U ? "InitEmptyBatchHbmOutput" : "InitLightweightBatchHbmOutput");
    EXPECT_EQ(spec.chain_index, 3U);
    ASSERT_NO_FATAL_FAILURE(RunMemoryPass(program, false));
  }
}

TEST(MemoryFastPathPassUT, RewritesDynamicMemoryKernelsAndIsIdempotent) {
  auto program = NewMemoryProgram();
  for (const auto *type : {"AllocBatchHbm", "FreeBatchHbm", "FreeMemory", "FreeTensorMemory"}) {
    AppendMemoryKernel(program.main, MemoryKernel(type));
  }
  ASSERT_NO_FATAL_FAILURE(RunMemoryPass(program, true));
  std::vector<std::shared_ptr<KernelCodeBuilder>> builders;
  for (const auto &kernel : program.main.kernels) {
    EXPECT_EQ(kernel.impl_type, KernelImplType::kCodegenImpl);
    EXPECT_EQ(kernel.output_policy, kernel.kernel_type == "AllocBatchHbm" ? OutputCreatePolicy::kCodegenImpl
                                                                          : OutputCreatePolicy::kGraphBound);
    ASSERT_NE(kernel.code_builder, nullptr);
    builders.push_back(kernel.code_builder);
  }
  ASSERT_NO_FATAL_FAILURE(RunMemoryPass(program, false));
  for (size_t i = 0U; i < builders.size(); ++i) {
    EXPECT_EQ(program.main.kernels[i].code_builder, builders[i]);
  }
}

TEST(MemoryFastPathPassUT, RejectsSharedUnreferencedMalformedAndLifecycleKernels) {
  for (const auto *type : {"AllocBatchHbm", "FreeBatchHbm", "FreeMemory", "FreeTensorMemory"}) {
    auto program = NewMemoryProgram();
    AppendMemoryKernel(program.main, MemoryKernel(type));
    program.main.regions[0U].steps.push_back(program.main.regions[0U].steps[0U]);
    program.main.kernels.push_back(MemoryKernel(type));
    auto malformed = MemoryKernel(type);
    malformed.inputs.clear();
    AppendMemoryKernel(program.main, malformed);
    malformed = MemoryKernel(type);
    malformed.outputs.push_back({kMemory, Om2ValueType::kUnknown});
    AppendMemoryKernel(program.main, malformed);
    malformed = MemoryKernel(type);
    malformed.inputs[0U].chain_index = kInvalidProgramIndex;
    AppendMemoryKernel(program.main, malformed);
    for (const auto policy : {OutputCreatePolicy::kTemporary, OutputCreatePolicy::kRuntimeAllocated}) {
      malformed = MemoryKernel(type);
      malformed.output_policy = policy;
      AppendMemoryKernel(program.main, malformed);
    }
    for (auto *block : {&program.init, &program.deinit}) {
      block->regions.resize(1U);
      block->root_region_index = 0U;
      AppendMemoryKernel(*block, MemoryKernel(type));
    }
    ASSERT_NO_FATAL_FAILURE(RunMemoryPass(program, false));
    for (const auto *block : {&program.init, &program.main, &program.deinit}) {
      for (const auto &kernel : block->kernels) {
        EXPECT_EQ(kernel.impl_type, KernelImplType::kRunFuncImpl);
        EXPECT_EQ(kernel.code_builder, nullptr);
      }
    }
  }
}

TEST(MemoryFastPathPassUT, RejectsUnsafeConstantMetadataAndMultipleOutputWriters) {
  for (size_t scenario = 0U; scenario < 10U; ++scenario) {
    SCOPED_TRACE(scenario);
    auto program = NewMemoryProgram();
    ASSERT_NO_FATAL_FAILURE(SetConstantSizes(program, 0U));
    AppendMemoryKernel(program.main, MemoryKernel("AllocBatchHbm"));
    AppendMemoryKernel(program.main, MemoryKernel("FreeBatchHbm"));
    auto &entry = program.exec_const_entries[0U];
    if (scenario == 0U) {
      entry.is_string = true;
    } else if (scenario == 1U) {
      entry.is_inline = true;
    } else if (scenario == 2U) {
      entry.size = sizeof(ContinuousVector) - 1U;
    } else if (scenario == 3U) {
      entry.blob_offset = program.exec_const_blob.size();
    } else if (scenario == 4U) {
      entry.blob_offset = std::numeric_limits<uint64_t>::max();
    } else if (scenario == 5U) {
      entry.chain_index = kMemory;
    } else if (scenario == 6U) {
      program.chains[kSizes].source_kind = ChainSourceKind::kKernelOutput;
    } else if (scenario == 7U) {
      program.chains[kAddrs].source_kind = ChainSourceKind::kModelOutput;
    } else {
      KernelProgramInfo writer;
      writer.kernel_type = "OtherWriter";
      writer.outputs = {{scenario == 8U ? kSizes : kAddrs, Om2ValueType::kUnknown}};
      AppendMemoryKernel(program.main, writer);
    }
    ASSERT_NO_FATAL_FAILURE(RunMemoryPass(program, true));
    EXPECT_NE(program.main.kernels[0U].impl_type, KernelImplType::kEmptyImpl);
    EXPECT_NE(program.main.kernels[1U].impl_type, KernelImplType::kEmptyImpl);
  }
}

TEST(MemoryFastPathPassUT, ThreeThreadsBypassPassAndRetainHoldAddrKernels) {
  auto program = NewMemoryProgram();
  ASSERT_NO_FATAL_FAILURE(SetConstantSizes(program, 0U));
  for (const auto *type : {"AllocBatchHbm", "FreeBatchHbm", "FreeMemory", "FreeTensorMemory", "FreeBatchHbmHoldAddr",
                           "FreeMemoryHoldAddr"}) {
    AppendMemoryKernel(program.main, MemoryKernel(type));
  }
  MemoryFastPathPass pass;
  bool changed = true;
  ASSERT_EQ(pass.Run(program, ProgramOptimizeOption{ProgramOptimizeMode::kMultithread}, changed), ge::SUCCESS);
  EXPECT_FALSE(changed);
  ASSERT_EQ(ProgramOptimizer(ProgramOptimizeOption{ProgramOptimizeMode::kMultithread}).Run(program), ge::SUCCESS);
  for (const auto &kernel : program.main.kernels) {
    EXPECT_EQ(kernel.impl_type, KernelImplType::kRunFuncImpl);
    EXPECT_EQ(kernel.code_builder, nullptr);
  }
}

ge::graphStatus SeedBatch(KernelContext *context) {
  auto **io = context->GetInputValue<void **>(0U);
  context->GetOutput(0U)->Set(io[0U], nullptr);
  if (context->GetOutputNum() > 1U) {
    context->GetOutput(1U)->Set(io[1U], nullptr);
  }
  return ge::GRAPH_SUCCESS;
}
ge::graphStatus ObserveMemoryBatch(KernelContext *context) {
  auto **io = context->GetInputValue<void **>(0U);
  const auto *addrs = context->GetInputPointer<gert::TypedContinuousVector<gert::GertTensorData *>>(1U);
  if (addrs == nullptr) {
    return ge::GRAPH_FAILED;
  }
  auto *result = static_cast<size_t *>(io[2U]);
  result[0U] = addrs->GetSize();
  result[1U] = addrs->GetCapacity();
  result[2U] = 0U;
  for (size_t i = 0U; i < addrs->GetSize(); ++i) {
    if (addrs->GetData()[i]->GetAddr() != nullptr) {
      ++result[2U];
    }
  }
  if (context->GetInputNum() > 2U) {
    result[3U] = 0U;
    const auto *requests = context->GetInputPointer<gert::TypedContinuousVector<size_t>>(2U);
    const auto *allocator = context->GetInputValue<gert::GertAllocator *>(3U);
    for (size_t i = 0U; i < addrs->GetSize(); ++i) {
      const auto *data = addrs->GetData()[i];
      if (requests->GetData()[i] == 0U &&
          (data->GetAddr() != nullptr || data->GetSize() != 0U || data->GetPlacement() != allocator->GetPlacement() ||
           data->GetGertMemBlock() != nullptr)) {
        return ge::GRAPH_FAILED;
      }
      result[3U] += data->GetSize();
    }
  }
  return ge::GRAPH_SUCCESS;
}
ge::graphStatus SeedFreeInputs(KernelContext *context) {
  auto **io = context->GetInputValue<void **>(0U);
  context->GetOutput(0U)->Set(io[0U], nullptr);
  context->GetOutput(1U)->Set(io[1U], nullptr);
  context->GetOutput(2U)->Set(io[2U], nullptr);
  *context->GetOutputPointer<ge::DataType>(3U) = ge::DT_FLOAT;
  context->GetOutput(4U)->Set(io[3U], nullptr);
  return ge::GRAPH_SUCCESS;
}
ge::graphStatus ObserveFreeResult(KernelContext *context) {
  auto **io = context->GetInputValue<void **>(0U);
  *static_cast<uint64_t *>(io[4U]) = context->GetInputValue<uint64_t>(1U);
  return ge::GRAPH_SUCCESS;
}
REGISTER_KERNEL(Om2SeedBatchProbe).RunFunc(SeedBatch);
REGISTER_KERNEL(Om2ObserveBatchProbe).RunFunc(ObserveMemoryBatch);
REGISTER_KERNEL(Om2SeedFreeProbe).RunFunc(SeedFreeInputs);
REGISTER_KERNEL(Om2ObserveFreeProbe).RunFunc(ObserveFreeResult);

void AppendMemoryProbe(ProgramInfo &program, const char *type, const std::vector<uint32_t> &inputs,
                       const std::vector<uint32_t> &outputs = {}) {
  KernelProgramInfo kernel;
  kernel.kernel_type = type;
  kernel.impl_type = KernelImplType::kRunFuncImpl;
  kernel.inputs = {{0U, Om2ValueType::kVoidPtr}};
  for (const auto id : inputs) {
    kernel.inputs.push_back({id, Om2ValueType::kVoidPtr});
  }
  for (const auto id : outputs) {
    kernel.outputs.push_back({id, Om2ValueType::kVoidPtr});
  }
  AppendMemoryKernel(program.main, std::move(kernel));
}

class MemoryModelRunner {
 public:
  ~MemoryModelRunner() {
    if (model_ != nullptr) {
      (void)Unload();
    }
    if (library_ != nullptr) {
      (void)dlclose(library_);
    }
  }
  void Open(const GertModelDataFile &so) {
    char path[] = "/tmp/ge-om2-step24-XXXXXX";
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
    ASSERT_NE(load_, nullptr);
    ASSERT_NE(run_, nullptr);
    ASSERT_NE(unload_, nullptr);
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

void WriteMemoryAuditFile(const GertModelDataFile &so, char *path) {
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

void AuditMemoryUndefinedSymbols(const GertModelDataFile &so) {
  char path[] = "/tmp/ge-om2-step24-sym-XXXXXX";
  ASSERT_NO_FATAL_FAILURE(WriteMemoryAuditFile(so, path));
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
  for (const auto *name : {"GertTensorData", "AllocLightweightBatchHbm", "FreeLightweight", "InitEmptyBatchHbmOutput",
                           "InitLightweightBatchHbmOutput"}) {
    EXPECT_EQ(undefined_symbols.find(name), std::string::npos) << undefined_symbols;
  }
}

class MemoryFastPathSoUT : public ge::om2_test::DynamicPackageTest {
 protected:
  void SetUp() override {
    DynamicPackageTest::SetUp();
    ge::GetThreadLocalContext().SetGraphOption(
        {{"ge.buildConfig",
          "make -s CXXFLAGS='-std=c++17 -fPIC -O0 -D_GLIBCXX_USE_CXX11_ABI=0' "
          "LDLIBS='-lgert -lregister -lopp_registry -lmetadef -lacl_rt -lc_sec'"}});
  }
  void Compile(ProgramInfo &program, GertModelDataFile &so, std::string &source) {
    ASSERT_EQ(ProgramOptimizer(ProgramOptimizeOption{}).Run(program), ge::SUCCESS);
    ProgramBodyCodegenOption option;
    option.model_name = "memory_fast_path";
    option.source_file_name = "memory_fast_path.cpp";
    option.makefile_file_name = "Makefile";
    ProgramBodyCodegenResult generated;
    ASSERT_EQ(ProgramBodyCodegen().Generate(program, option, generated), ge::SUCCESS);
    source.clear();
    for (const auto &artifact : generated.artifacts) {
      source.append(reinterpret_cast<const char *>(artifact.data.get()), artifact.data_size);
    }
    ASSERT_EQ(ge::Om2Utils::CompileGeneratedCppToSo(generated.artifacts, {option.model_name, option.model_name, 0U}, so,
                                                    false),
              ge::SUCCESS);
    ASSERT_NO_FATAL_FAILURE(AuditMemoryUndefinedSymbols(so));
  }
};

class MemoryBackingAllocator final : public ge::Allocator {
 public:
  ge::MemBlock *Malloc(size_t) override {
    return nullptr;
  }
  void Free(ge::MemBlock *block) override {
    delete block;
  }
};

class MemoryCountedBlock final : public memory::MultiStreamMemBlock {
 public:
  MemoryCountedBlock(size_t &free_count, size_t &duplicate_count, const bool has_address, size_t actual_size)
      : free_count_(free_count), duplicate_count_(duplicate_count), has_address_(has_address) {
    static MemoryBackingAllocator allocator;
    SetMemBlock(new ge::MemBlock(allocator, this, actual_size));
  }
  void *GetAddr() override {
    return has_address_ ? this : nullptr;
  }
  void Free(int64_t) override {
    if (freed_) {
      ++duplicate_count_;
    } else {
      ++free_count_;
      freed_ = true;
    }
  }

 private:
  size_t &free_count_;
  size_t &duplicate_count_;
  const bool has_address_;
  bool freed_ = false;
};

class MemoryCountingAllocator final : public GertAllocator {
 public:
  MemoryCountingAllocator() : GertAllocator(0, kOnDeviceHbm) {}
  GertMemBlock *Malloc(size_t size) override {
    sizes.push_back(size);
    const auto index = sizes.size() - 1U;
    if (index == fail_index) {
      return nullptr;
    }
    blocks_.push_back(
        std::make_unique<MemoryCountedBlock>(free_count, duplicate_count, index != null_addr_index, size + 128U));
    return blocks_.back().get();
  }
  GertTensorData MallocTensorData(size_t size) override {
    return TensorUtils::ToGertTensorData(static_cast<memory::MultiStreamMemBlock *>(Malloc(size)), GetPlacement(),
                                         GetStreamId());
  }
  TensorData MallocTensorDataFromL1(size_t) override {
    return {};
  }
  void Free(GertMemBlock *block) override {
    block->Free(GetStreamId());
  }
  ge::graphStatus FreeAt(int64_t stream, GertMemBlock *block) override {
    block->Free(stream);
    return ge::GRAPH_SUCCESS;
  }
  ge::graphStatus ShareFromTensorData(const TensorData &, GertTensorData &) override {
    return ge::GRAPH_SUCCESS;
  }
  int64_t GetStreamNum() override {
    return 1;
  }
  ge::graphStatus SetL1Allocator(ge::Allocator *) override {
    return ge::GRAPH_SUCCESS;
  }
  size_t fail_index = std::numeric_limits<size_t>::max();
  size_t null_addr_index = std::numeric_limits<size_t>::max();
  size_t free_count = 0U;
  size_t duplicate_count = 0U;
  std::vector<size_t> sizes;

 private:
  std::vector<std::unique_ptr<MemoryCountedBlock>> blocks_;
};

void BindBatchInputs(ProgramInfo &program, const bool constant_sizes) {
  AppendMemoryProbe(program, "Om2SeedBatchProbe", {},
                    constant_sizes ? std::vector<uint32_t>{1U} : std::vector<uint32_t>{1U, 2U});
}

void ObserveBatch(ProgramInfo &program, const bool observe_sizes = false) {
  AppendMemoryProbe(program, "Om2ObserveBatchProbe",
                    observe_sizes ? std::vector<uint32_t>{3U, 2U, 1U} : std::vector<uint32_t>{3U});
}

TEST_F(MemoryFastPathSoUT, ConstantEmptyBatchHasNoRuntimeStepsAndPublishesEmptyVector) {
  // slow_test_limit = 5000
  // Compiles generated model SOs as part of this test.
  auto program = NewMemoryProgram();
  ASSERT_NO_FATAL_FAILURE(SetConstantSizes(program, 0U));
  AppendMemoryKernel(program.main, MemoryKernel("AllocBatchHbm"));
  AppendMemoryKernel(program.main, MemoryKernel("FreeBatchHbm"));
  ObserveBatch(program);
  GertModelDataFile so;
  std::string source;
  ASSERT_NO_FATAL_FAILURE(Compile(program, so, source));
  EXPECT_NE(source.find("kMainSequence[] = {2U,};"), std::string::npos);
  EXPECT_NE(source.find("kMainSequenceOps[] = {0U,};"), std::string::npos);
  EXPECT_EQ(program.main.kernels[0U].impl_type, KernelImplType::kEmptyImpl);
  EXPECT_EQ(program.main.kernels[1U].impl_type, KernelImplType::kEmptyImpl);
  EXPECT_EQ(source.find("aclError RunKernelImplM0()"), std::string::npos);
  EXPECT_EQ(source.find("aclError RunKernelImplM1()"), std::string::npos);
  EXPECT_NE(source.find("{1U, false, 3U, 0U}"), std::string::npos);
  EXPECT_EQ(source.find("{0U, true, false, 1U, 0U, 0U}"), std::string::npos);
  EXPECT_NE(source.find("MakePlan<false>({serial_view::kOutputInitActions, 1U}"), std::string::npos);
  EXPECT_EQ(source.find("if (AllocLightweightBatchHbm("), std::string::npos);
  std::array<size_t, 3U> result{99U, 99U, 99U};
  std::array<void *, 3U> io{nullptr, nullptr, result.data()};
  MemoryModelRunner runner;
  ASSERT_NO_FATAL_FAILURE(runner.Open(so));
  ASSERT_EQ(runner.Load(program, io.data()), ACL_SUCCESS);
  for (size_t i = 0U; i < 2U; ++i) {
    ASSERT_EQ(runner.Run(), ACL_SUCCESS);
    EXPECT_EQ(result, (std::array<size_t, 3U>{0U, 0U, 0U}));
  }
  EXPECT_EQ(runner.Unload(), ACL_SUCCESS);
}

TEST_F(MemoryFastPathSoUT, EntirelyPrunedMainLoadsAndRunsWithZeroDirectSteps) {
  // slow_test_limit = 5000
  // Compiles generated model SOs as part of this test.
  auto program = NewMemoryProgram();
  ASSERT_NO_FATAL_FAILURE(SetConstantSizes(program, 0U));
  AppendMemoryKernel(program.main, MemoryKernel("AllocBatchHbm"));
  AppendMemoryKernel(program.main, MemoryKernel("FreeBatchHbm"));
  GertModelDataFile so;
  std::string source;
  ASSERT_NO_FATAL_FAILURE(Compile(program, so, source));
  EXPECT_EQ(source.find("kMainSequenceOps[]"), std::string::npos);
  EXPECT_EQ(source.find("kMainSequence[]"), std::string::npos);
  EXPECT_NE(source.find("{nullptr, {nullptr, 0U}}"), std::string::npos);
  EXPECT_NE(source.find("{1U, false, 3U, 0U}"), std::string::npos);
  std::array<void *, 3U> io{};
  MemoryModelRunner runner;
  ASSERT_NO_FATAL_FAILURE(runner.Open(so));
  ASSERT_EQ(runner.Load(program, io.data()), ACL_SUCCESS);
  ASSERT_EQ(runner.Run(), ACL_SUCCESS);
  ASSERT_EQ(runner.Run(), ACL_SUCCESS);
  EXPECT_EQ(runner.Unload(), ACL_SUCCESS);
}

void GetRt2BatchCapacity(size_t &capacity) {
  const auto *funcs = KernelRegistry::GetInstance().FindKernelFuncs("AllocBatchHbm");
  ASSERT_NE(funcs, nullptr);
  ASSERT_NE(funcs->outputs_creator, nullptr);
  Chain output{};
  KernelContext context{};
  auto *run_context = context.GetContext();
  run_context->input_size = 0U;
  run_context->output_size = 1U;
  run_context->output_start = run_context->values;
  run_context->values[0U] = reinterpret_cast<AsyncAnyValue *>(&output);
  ASSERT_EQ(funcs->outputs_creator(nullptr, &context), ge::GRAPH_SUCCESS);
  const auto *addrs = output.GetPointer<TypedContinuousVector<GertTensorData *>>();
  ASSERT_NE(addrs, nullptr);
  capacity = addrs->GetCapacity();
  EXPECT_TRUE(output.HasDeleter());
  output.Set(nullptr, nullptr);
}

void CheckBatchCapacityRange(size_t capacity, TypedContinuousVector<size_t> *sizes, MemoryCountingAllocator &allocator,
                             MemoryModelRunner &runner, std::array<size_t, 4U> &result) {
  for (size_t count = 9U; count <= capacity; ++count) {
    SCOPED_TRACE(count);
    ASSERT_EQ(sizes->SetSize(count), ge::GRAPH_SUCCESS);
    auto expected_requests = allocator.sizes;
    size_t allocated_count = 0U;
    size_t actual_bytes = 0U;
    for (size_t i = 0U; i < count; ++i) {
      const size_t request = i % 3U == 0U ? 0U : (i + 1U) * 32U;
      sizes->MutableData()[i] = request;
      if (request != 0U) {
        expected_requests.push_back(request);
        ++allocated_count;
        actual_bytes += request + 128U;
      }
    }
    const size_t frees_before = allocator.free_count;
    ASSERT_EQ(runner.Run(), ACL_SUCCESS);
    EXPECT_EQ(result, (std::array<size_t, 4U>{count, capacity, allocated_count, actual_bytes}));
    EXPECT_EQ(allocator.sizes, expected_requests);
    EXPECT_EQ(allocator.free_count, frees_before + allocated_count);
    EXPECT_EQ(allocator.duplicate_count, 0U);
  }
}

TEST_F(MemoryFastPathSoUT, DynamicBatchHandlesEmptyZeroSizedCapacityAndRepeatedAllocation) {
  // slow_test_limit = 5000
  // Compiles generated model SOs as part of this test.
  size_t capacity = 0U;
  ASSERT_NO_FATAL_FAILURE(GetRt2BatchCapacity(capacity));
  ASSERT_GE(capacity, 9U);
  auto program = NewMemoryProgram();
  BindBatchInputs(program, false);
  AppendMemoryKernel(program.main, MemoryKernel("AllocBatchHbm"));
  ObserveBatch(program, true);
  AppendMemoryKernel(program.main, MemoryKernel("FreeBatchHbm"));
  GertModelDataFile so;
  std::string source;
  ASSERT_NO_FATAL_FAILURE(Compile(program, so, source));
  auto buffer = ContinuousVector::Create<size_t>(capacity + 1U);
  auto *sizes = reinterpret_cast<TypedContinuousVector<size_t> *>(buffer.get());
  ASSERT_EQ(sizes->SetSize(0U), ge::GRAPH_SUCCESS);
  MemoryCountingAllocator allocator;
  std::array<size_t, 4U> result{};
  std::array<void *, 3U> io{&allocator, sizes, result.data()};
  MemoryModelRunner runner;
  ASSERT_NO_FATAL_FAILURE(runner.Open(so));
  ASSERT_EQ(runner.Load(program, io.data()), ACL_SUCCESS);
  ASSERT_EQ(runner.Run(), ACL_SUCCESS);
  EXPECT_TRUE(allocator.sizes.empty());
  EXPECT_EQ(result[0U], 0U);
  EXPECT_EQ(result[1U], capacity);
  ASSERT_EQ(sizes->SetSize(3U), ge::GRAPH_SUCCESS);
  sizes->MutableData()[0U] = 32U;
  sizes->MutableData()[1U] = 0U;
  sizes->MutableData()[2U] = 64U;
  for (size_t i = 0U; i < 2U; ++i) {
    ASSERT_EQ(runner.Run(), ACL_SUCCESS);
    EXPECT_EQ(result, (std::array<size_t, 4U>{3U, capacity, 2U, 352U}));
    EXPECT_EQ(allocator.free_count, (i + 1U) * 2U);
  }
  EXPECT_EQ(allocator.sizes, (std::vector<size_t>{32U, 64U, 32U, 64U}));
  ASSERT_NO_FATAL_FAILURE(CheckBatchCapacityRange(capacity, sizes, allocator, runner, result));
  const size_t allocated_count = allocator.sizes.size();
  ASSERT_EQ(sizes->SetSize(capacity + 1U), ge::GRAPH_SUCCESS);
  EXPECT_NE(runner.Run(), ACL_SUCCESS);
  EXPECT_EQ(allocator.sizes.size(), allocated_count);
  EXPECT_EQ(allocator.free_count, allocated_count);
  ASSERT_EQ(sizes->SetSize(0U), ge::GRAPH_SUCCESS);
  ASSERT_EQ(runner.Run(), ACL_SUCCESS);
  EXPECT_EQ(runner.Unload(), ACL_SUCCESS);
  EXPECT_EQ(allocator.free_count, allocated_count);
  EXPECT_EQ(allocator.duplicate_count, 0U);
}

TEST_F(MemoryFastPathSoUT, BatchRollsBackOomAndUnloadReleasesOutstandingBlocks) {
  // slow_test_limit = 8000
  // Compiles generated model SOs as part of this test.
  size_t capacity = 0U;
  ASSERT_NO_FATAL_FAILURE(GetRt2BatchCapacity(capacity));
  ASSERT_GE(capacity, 10U);
  auto program = NewMemoryProgram();
  BindBatchInputs(program, false);
  AppendMemoryKernel(program.main, MemoryKernel("AllocBatchHbm"));
  ObserveBatch(program);
  GertModelDataFile so;
  std::string source;
  ASSERT_NO_FATAL_FAILURE(Compile(program, so, source));
  for (const size_t failure_index : {1U, 9U}) {
    for (const bool null_addr : {false, true}) {
      SCOPED_TRACE(failure_index);
      SCOPED_TRACE(null_addr);
      MemoryCountingAllocator allocator;
      if (null_addr) {
        allocator.null_addr_index = failure_index;
      } else {
        allocator.fail_index = failure_index;
      }
      auto buffer = ContinuousVector::Create<size_t>(capacity);
      auto *sizes = reinterpret_cast<TypedContinuousVector<size_t> *>(buffer.get());
      ASSERT_EQ(sizes->SetSize(capacity), ge::GRAPH_SUCCESS);
      for (size_t i = 0U; i < capacity; ++i) {
        sizes->MutableData()[i] = 32U;
      }
      std::array<size_t, 3U> result{};
      std::array<void *, 3U> io{&allocator, sizes, result.data()};
      MemoryModelRunner runner;
      ASSERT_NO_FATAL_FAILURE(runner.Open(so));
      ASSERT_EQ(runner.Load(program, io.data()), ACL_SUCCESS);
      EXPECT_NE(runner.Run(), ACL_SUCCESS);
      const size_t rolled_back_count = failure_index + (null_addr ? 1U : 0U);
      EXPECT_EQ(allocator.sizes.size(), failure_index + 1U);
      EXPECT_EQ(allocator.free_count, rolled_back_count);
      EXPECT_EQ(allocator.duplicate_count, 0U);
      allocator.fail_index = std::numeric_limits<size_t>::max();
      allocator.null_addr_index = std::numeric_limits<size_t>::max();
      ASSERT_EQ(runner.Run(), ACL_SUCCESS);
      EXPECT_EQ(result, (std::array<size_t, 3U>{capacity, capacity, capacity}));
      EXPECT_EQ(allocator.sizes.size(), failure_index + 1U + capacity);
      EXPECT_EQ(allocator.free_count, rolled_back_count);
      EXPECT_EQ(runner.Unload(), ACL_SUCCESS);
      EXPECT_EQ(allocator.free_count, rolled_back_count + capacity);
      EXPECT_EQ(allocator.duplicate_count, 0U);
    }
  }
}

ge::graphStatus CountTensorRelease(void *address, TensorOperateType operation, void **) {
  if (operation == kFreeTensor) {
    ++*static_cast<size_t *>(address);
  }
  return ge::GRAPH_SUCCESS;
}

void BuildFreeMemoryProgram(ProgramInfo &program) {
  AppendMemoryProbe(program, "Om2SeedFreeProbe", {}, {4U, 5U, 3U, 6U, 7U});
  for (const auto *type : {"FreeMemory", "FreeTensorMemory", "FreeBatchHbm"}) {
    AppendMemoryKernel(program.main, MemoryKernel(type));
  }
  auto builder = KernelCodeBuilderFactory::GetInstance().Create("CalcTensorSizeFromShape");
  ASSERT_NE(builder, nullptr);
  ge::ExecuteGraph graph("memory_calc");
  const auto *node = graph.AddNode(std::make_shared<ge::OpDesc>("calc", "CalcTensorSizeFromShape"));
  ASSERT_NE(node, nullptr);
  KernelProgramInfo calc;
  const std::vector<uint32_t> inputs{6U, 7U};
  const std::vector<uint32_t> outputs{8U};
  ASSERT_EQ(builder->Collect(KernelCollectContext(*node, inputs, outputs, {}, {}), calc), ge::GRAPH_SUCCESS);
  calc.impl_type = builder->GetImplType();
  calc.code_builder = std::move(builder);
  AppendMemoryKernel(program.main, std::move(calc));
  AppendMemoryProbe(program, "Om2ObserveFreeProbe", {8U});
}

TEST_F(MemoryFastPathSoUT, FreeMemoryTensorAndBatchFuseWithCalcAndRejectNullInputs) {
  // slow_test_limit = 5000
  // Compiles generated model SOs as part of this test.
  auto program = NewMemoryProgram();
  ASSERT_NO_FATAL_FAILURE(BuildFreeMemoryProgram(program));
  GertModelDataFile so;
  std::string source;
  ASSERT_NO_FATAL_FAILURE(Compile(program, so, source));
  EXPECT_NE(source.find("main_fused_r0_s1\""), std::string::npos);
  for (size_t index = 1U; index < 5U; ++index) {
    EXPECT_EQ(source.find("aclError RunKernelImplM" + std::to_string(index) + "()"), std::string::npos);
  }
  MemoryCountingAllocator allocator;
  auto data = allocator.MallocTensorData(64U);
  size_t tensor_frees = 0U;
  Tensor tensor;
  tensor.SetData(TensorData(&tensor_frees, CountTensorRelease, 64U, kOnHost));
  auto buffer = ContinuousVector::Create<GertTensorData *>(0U);
  auto *batch = reinterpret_cast<TypedContinuousVector<GertTensorData *> *>(buffer.get());
  ASSERT_EQ(batch->SetSize(0U), ge::GRAPH_SUCCESS);
  Shape shape{7};
  uint64_t output = 0U;
  std::array<void *, 5U> io{&data, &tensor, batch, &shape, &output};
  MemoryModelRunner runner;
  ASSERT_NO_FATAL_FAILURE(runner.Open(so));
  ASSERT_EQ(runner.Load(program, io.data()), ACL_SUCCESS);
  ASSERT_EQ(runner.Run(), ACL_SUCCESS);
  EXPECT_EQ(allocator.free_count, 1U);
  EXPECT_EQ(tensor_frees, 1U);
  EXPECT_GT(output, 0U);
  ASSERT_EQ(runner.Run(), ACL_SUCCESS);
  EXPECT_EQ(allocator.free_count, 1U);
  EXPECT_EQ(tensor_frees, 1U);
  for (size_t i = 0U; i < 3U; ++i) {
    auto *previous = io[i];
    io[i] = nullptr;
    EXPECT_NE(runner.Run(), ACL_SUCCESS);
    io[i] = previous;
  }
  EXPECT_EQ(runner.Unload(), ACL_SUCCESS);
  EXPECT_EQ(allocator.duplicate_count, 0U);
}

TEST(MemoryFastPathPassUT, PreservesCustomAllocAndFreeKernelsIncludingEmptyBatches) {
  for (const bool empty_batch : {false, true}) {
    SCOPED_TRACE(empty_batch);
    auto program = NewMemoryProgram();
    if (empty_batch) {
      ASSERT_NO_FATAL_FAILURE(SetConstantSizes(program, 0U));
    }
    constexpr uint32_t builtin_addrs = kAddrs + 3U;
    auto builtin_alloc = MemoryKernel("AllocBatchHbm");
    builtin_alloc.outputs[0U].chain_index = builtin_addrs;
    AppendMemoryKernel(program.main, std::move(builtin_alloc));

    for (const auto *type : {"AllocBatchHbm", "FreeBatchHbm", "FreeMemory", "FreeTensorMemory"}) {
      auto custom = MemoryKernel(type);
      custom.is_custom_kernel = true;
      if (custom.kernel_type == "FreeBatchHbm") {
        custom.inputs[0U].chain_index = builtin_addrs;
      }
      AppendMemoryKernel(program.main, std::move(custom));
    }

    ASSERT_NO_FATAL_FAILURE(RunMemoryPass(program, true));
    const auto &kernels = program.main.kernels;
    EXPECT_EQ(kernels[0U].impl_type, empty_batch ? KernelImplType::kEmptyImpl : KernelImplType::kCodegenImpl);
    for (size_t i = 1U; i < kernels.size(); ++i) {
      EXPECT_EQ(kernels[i].impl_type, KernelImplType::kRunFuncImpl);
      EXPECT_EQ(kernels[i].output_policy, OutputCreatePolicy::kOutputsCreator);
      EXPECT_EQ(kernels[i].code_builder, nullptr);
    }
  }
}
}  // namespace

TEST(MemoryFastPathPassUT, ExplicitViewModeKeepsSerialOptimizationSeparateFromMt) {
  auto serial = NewMemoryProgram();
  auto mt = NewMemoryProgram();
  AppendMemoryKernel(serial.main, MemoryKernel("FreeMemory"));
  AppendMemoryKernel(mt.main, MemoryKernel("FreeMemory"));
  ProgramOptimizeOption serial_option;
  serial_option.mode = ProgramOptimizeMode::kSerial;
  ProgramOptimizeOption mt_option;
  mt_option.mode = ProgramOptimizeMode::kMultithread;
  ASSERT_EQ(ProgramOptimizer(serial_option).Run(serial), ge::SUCCESS);
  ASSERT_EQ(ProgramOptimizer(mt_option).Run(mt), ge::SUCCESS);
  EXPECT_EQ(serial.main.kernels[0U].impl_type, KernelImplType::kCodegenImpl);
  EXPECT_EQ(mt.main.kernels[0U].impl_type, KernelImplType::kRunFuncImpl);
  EXPECT_EQ(mt.main.kernels[0U].code_builder, nullptr);
  EXPECT_TRUE(serial.has_serial_fused_groups);
  EXPECT_FALSE(mt.has_serial_fused_groups);
}
}  // namespace om2
}  // namespace gert
