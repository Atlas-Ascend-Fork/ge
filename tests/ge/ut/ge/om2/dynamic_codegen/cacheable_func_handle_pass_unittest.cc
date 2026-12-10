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
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <thread>
#include <unistd.h>
#include <utility>

#include "securec.h"
#include "common/om2/dynamic_codegen/info_collect/kernel/engine/aicore/resolve_func_handle_kernel_code_builder.h"
#include "common/om2/dynamic_codegen/pass/cacheable_func_handle_pass.h"
#include "common/om2/dynamic_codegen/pass/program_optimizer.h"
#include "program_body_codegen_fixture.h"
#include "stub/gert_runtime_stub.h"

namespace gert {
namespace om2 {
namespace {
constexpr uint32_t kBin = 1U;
constexpr uint32_t kTilingKey = 2U;
constexpr uint32_t kName = 3U;
constexpr uint32_t kFlag = 4U;
constexpr uint32_t kHandle = 5U;
constexpr char kResolve[] = "ResolveKernelFuncHandle";
constexpr char kConstName[] = "cacheable_const_kernel";

KernelProgramInfo ResolveKernel() {
  KernelProgramInfo kernel;
  kernel.execution_node_name = "resolve";
  kernel.kernel_type = kResolve;
  kernel.inputs = {{kBin, "binary", Om2ValueType::kVoidPtr},
                   {kTilingKey, "tiling_key", Om2ValueType::kUInt64T},
                   {kName, "kernel_name", Om2ValueType::kCStringPtr},
                   {kFlag, "with_handle", Om2ValueType::kUInt32T}};
  kernel.outputs = {{kHandle, "function", Om2ValueType::kVoidPtr}};
  return kernel;
}

ProgramStep Step(const uint32_t index) {
  ProgramStep step;
  step.kernel_index = index;
  return step;
}

uint32_t AddKernel(ProgramBlock &block, KernelProgramInfo kernel, const size_t region = 0U) {
  const auto index = static_cast<uint32_t>(block.kernels.size());
  kernel.execution_node_name += "_" + std::to_string(index);
  block.kernels.push_back(std::move(kernel));
  block.regions[region].steps.push_back(Step(index));
  return index;
}

ProgramInfo NewProgram() {
  ProgramInfo program;
  program.main.root_region_index = 0U;
  program.main.regions.resize(1U);
  program.chains.resize(kHandle + 1U);
  for (uint32_t i = 0U; i < program.chains.size(); ++i) {
    program.chains[i] = {i, i + 1U, ChainSourceKind::kKernelOutput};
  }
  return program;
}

void ExpectPassRun(ProgramInfo &program, const bool expected_changed) {
  bool changed = !expected_changed;
  auto pass = CacheableFuncHandlePass();
  EXPECT_STREQ(pass.Name(), "CacheableFuncHandle");
  ASSERT_EQ(pass.Run(program, ProgramOptimizeOption{}, changed), ge::SUCCESS);
  EXPECT_EQ(changed, expected_changed);
}

void ExpectRewrite(const KernelProgramInfo &kernel, const uint32_t slot, const bool const_name) {
  EXPECT_EQ(kernel.kernel_type, kResolve);
  EXPECT_EQ(kernel.impl_type, KernelImplType::kCodegenImpl);
  EXPECT_EQ(kernel.output_policy, OutputCreatePolicy::kGraphBound);
  ASSERT_EQ(kernel.inputs.size(), 4U);
  ASSERT_EQ(kernel.outputs.size(), 1U);
  EXPECT_EQ(kernel.inputs[0U].chain_index, kBin);
  EXPECT_EQ(kernel.inputs[1U].chain_index, kTilingKey);
  EXPECT_EQ(kernel.inputs[2U].chain_index, kName);
  EXPECT_EQ(kernel.inputs[3U].chain_index, kFlag);
  EXPECT_EQ(kernel.outputs[0U].chain_index, kHandle);
  ASSERT_NE(kernel.code_builder, nullptr);
  const auto expected =
      CreateCacheableResolveFuncHandleCodeBuilder(slot, kBin, kTilingKey, kName, kFlag, kHandle, const_name);
  ASSERT_NE(expected, nullptr);
  std::string actual_code;
  std::string expected_code;
  ASSERT_EQ(kernel.code_builder->GenerateKernelCode("Resolve", actual_code), ge::GRAPH_SUCCESS);
  ASSERT_EQ(expected->GenerateKernelCode("Resolve", expected_code), ge::GRAPH_SUCCESS);
  EXPECT_EQ(actual_code, expected_code);
}

TEST(CacheableFuncHandlePassUT, AssignsConsecutiveSlotsAndIsIdempotent) {
  auto program = NewProgram();
  auto &main = program.main;
  main.regions.resize(2U);
  const auto first = AddKernel(main, ResolveKernel());
  auto unrelated = ResolveKernel();
  unrelated.kernel_type = "OtherResolve";
  AddKernel(main, std::move(unrelated));
  const auto nested = AddKernel(main, ResolveKernel(), 1U);
  const auto last = AddKernel(main, ResolveKernel());
  ASSERT_NO_FATAL_FAILURE(ExpectPassRun(program, true));
  ASSERT_EQ(program.func_handle_cache_slot_count, 3U);
  ASSERT_NO_FATAL_FAILURE(ExpectRewrite(main.kernels[first], 0U, false));
  ASSERT_NO_FATAL_FAILURE(ExpectRewrite(main.kernels[nested], 1U, false));
  ASSERT_NO_FATAL_FAILURE(ExpectRewrite(main.kernels[last], 2U, false));
  auto converted_builder = main.kernels[first].code_builder;
  ASSERT_NO_FATAL_FAILURE(ExpectPassRun(program, false));
  EXPECT_EQ(program.func_handle_cache_slot_count, 3U);
  EXPECT_EQ(main.kernels[first].code_builder, converted_builder);

  const auto new_kernel = AddKernel(main, ResolveKernel());
  ASSERT_NO_FATAL_FAILURE(ExpectPassRun(program, true));
  EXPECT_EQ(program.func_handle_cache_slot_count, 4U);
  ASSERT_NO_FATAL_FAILURE(ExpectRewrite(main.kernels[new_kernel], 3U, false));
}

TEST(CacheableFuncHandlePassUT, OnlyRewritesSingleReferenceMainKernels) {
  auto program = NewProgram();
  auto &main = program.main;
  main.regions.resize(2U);
  const auto shared = AddKernel(main, ResolveKernel());
  main.regions[1U].steps.push_back(Step(shared));
  const auto unreferenced = static_cast<uint32_t>(main.kernels.size());
  main.kernels.push_back(ResolveKernel());
  const auto eligible = AddKernel(main, ResolveKernel(), 1U);

  for (auto *block : {&program.init, &program.deinit}) {
    block->root_region_index = 0U;
    block->regions.resize(1U);
    AddKernel(*block, ResolveKernel());
  }
  ASSERT_NO_FATAL_FAILURE(ExpectPassRun(program, true));
  EXPECT_EQ(program.func_handle_cache_slot_count, 1U);
  ASSERT_NO_FATAL_FAILURE(ExpectRewrite(main.kernels[eligible], 0U, false));
  for (const auto *kernel :
       {&main.kernels[shared], &main.kernels[unreferenced], &program.init.kernels[0U], &program.deinit.kernels[0U]}) {
    EXPECT_EQ(kernel->impl_type, KernelImplType::kRunFuncImpl);
    EXPECT_EQ(kernel->code_builder, nullptr);
  }
}

TEST(CacheableFuncHandlePassUT, RejectsWrongImplementationPolicyArityAndInvalidChains) {
  auto program = NewProgram();
  auto &main = program.main;
  auto incorrect_type = ResolveKernel();
  incorrect_type.kernel_type = "OtherResolve";
  AddKernel(main, incorrect_type);
  for (const auto kind : {KernelImplType::kEmptyImpl, KernelImplType::kCodegenImpl}) {
    auto kernel = ResolveKernel();
    kernel.impl_type = kind;
    AddKernel(main, std::move(kernel));
  }
  for (const auto policy :
       {OutputCreatePolicy::kRuntimeAllocated, OutputCreatePolicy::kTemporary, OutputCreatePolicy::kCodegenImpl}) {
    auto kernel = ResolveKernel();
    kernel.output_policy = policy;
    AddKernel(main, std::move(kernel));
  }
  for (const size_t count : {0U, 3U, 5U}) {
    auto kernel = ResolveKernel();
    kernel.inputs.resize(count);
    AddKernel(main, std::move(kernel));
  }
  for (const size_t count : {0U, 2U}) {
    auto kernel = ResolveKernel();
    kernel.outputs.resize(count);
    AddKernel(main, std::move(kernel));
  }
  for (size_t port = 0U; port < 5U; ++port) {
    auto kernel = ResolveKernel();
    auto &chain = port == 4U ? kernel.outputs[0U] : kernel.inputs[port];
    chain.chain_index = kInvalidProgramIndex;
    AddKernel(main, std::move(kernel));
  }
  const auto original = main.kernels;
  ASSERT_NO_FATAL_FAILURE(ExpectPassRun(program, false));
  EXPECT_EQ(program.func_handle_cache_slot_count, 0U);
  ASSERT_EQ(main.kernels.size(), original.size());
  for (size_t i = 0U; i < original.size(); ++i) {
    EXPECT_EQ(main.kernels[i].impl_type, original[i].impl_type);
    EXPECT_EQ(main.kernels[i].output_policy, original[i].output_policy);
    EXPECT_EQ(main.kernels[i].code_builder, original[i].code_builder);
  }
}

TEST(CacheableFuncHandlePassUT, AcceptsDefaultOutputsCreatorAndRewritesToGraphBound) {
  auto program = NewProgram();
  auto resolver = ResolveKernel();
  resolver.output_policy = OutputCreatePolicy::kOutputsCreator;
  const auto index = AddKernel(program.main, std::move(resolver));
  ASSERT_NO_FATAL_FAILURE(ExpectPassRun(program, true));
  EXPECT_EQ(program.func_handle_cache_slot_count, 1U);
  ASSERT_NO_FATAL_FAILURE(ExpectRewrite(program.main.kernels[index], 0U, false));
}

TEST(CacheableFuncHandlePassUT, RequiresConstantNameWithoutAMainProducer) {
  for (const auto source : {ChainSourceKind::kConstant, ChainSourceKind::kKernelOutput}) {
    for (const bool main_producer : {false, true}) {
      SCOPED_TRACE(static_cast<int>(source));
      SCOPED_TRACE(main_producer);
      auto program = NewProgram();
      program.chains[kName].source_kind = source;
      auto &main = program.main;
      if (main_producer) {
        KernelProgramInfo write_name;
        write_name.kernel_type = "ReplaceName";
        write_name.outputs = {{kName, "written_name", Om2ValueType::kCStringPtr}};
        AddKernel(main, std::move(write_name));
      }
      const auto resolve = AddKernel(main, ResolveKernel());
      ASSERT_NO_FATAL_FAILURE(ExpectPassRun(program, true));
      ASSERT_NO_FATAL_FAILURE(
          ExpectRewrite(main.kernels[resolve], 0U, (source == ChainSourceKind::kConstant) && !main_producer));
    }
  }
}

class ResolveProbeBuilder final : public KernelCodeBuilder {
 public:
  explicit ResolveProbeBuilder(std::string body) : body_(std::move(body)) {}

  ge::graphStatus Collect(const KernelCollectContext &, KernelProgramInfo &) override {
    return ge::GRAPH_PARAM_INVALID;
  }

  ge::graphStatus GenerateKernelCode(const std::string &symbol, std::string &code) const override {
    code = "  aclError " + symbol + "() {\n    auto *values = chains_[0U].GetValue<uintptr_t *>();\n" + body_ +
           "    return kOk;\n  }\n";
    return ge::GRAPH_SUCCESS;
  }

 private:
  std::string body_;
};

void AddProbe(ProgramBlock &block, const char *name, std::string body, std::vector<KernelPortInfo> inputs,
              std::vector<KernelPortInfo> outputs) {
  KernelProgramInfo kernel;
  kernel.execution_node_name = name;
  kernel.kernel_type = "Om2ResolveFuncTestProbe";
  kernel.impl_type = KernelImplType::kCodegenImpl;
  kernel.inputs = std::move(inputs);
  kernel.outputs = std::move(outputs);
  kernel.code_builder = std::make_shared<ResolveProbeBuilder>(std::move(body));
  AddKernel(block, std::move(kernel));
}

struct ResolveOptions {
  bool const_name = false;
  bool inspect_previous_output = false;
  size_t threads = 1U;
};

void PrepareResolveProgram(const ResolveOptions &options, ProgramInfo &program) {
  program = NewProgram();
  program.resources = program_body_fixture::LifecycleProgram().resources;
  program.chains[0U] = {0U, 1U, ChainSourceKind::kRuntimeBinding, ChainBindingPhase::kLoad,
                        ChainBindingKind::kRtSession};
  auto &main = program.main;
  auto resolve = ResolveKernel();
  // A standard REGISTER_KERNEL(RunFunc) supplies the collector with a default NullCreator.
  resolve.output_policy = OutputCreatePolicy::kOutputsCreator;
  auto seed_ports = resolve.inputs;
  std::string seed_body = R"(    if (values[6U] != 0U) {
      reinterpret_cast<void (*)(void *)>(values[6U])(reinterpret_cast<void *>(values[7U]));
    }
    chains_[1U].Set(reinterpret_cast<void *>(values[0U]), nullptr);
    chains_[2U].GetValue<uint64_t>() = values[1U];
    chains_[4U].GetValue<uint32_t>() = static_cast<uint32_t>(values[3U]);
)";
  if (options.const_name) {
    program.chains[kName].source_kind = ChainSourceKind::kConstant;
    ExecConstPacker packer;
    ASSERT_EQ(packer.Add(kName, kConstName, sizeof(kConstName), true), ge::GRAPH_SUCCESS);
    ASSERT_EQ(packer.Finalize(program), ge::GRAPH_SUCCESS);
    seed_ports.erase(seed_ports.begin() + 2U);
  } else {
    seed_body += "    chains_[3U].Set(reinterpret_cast<void *>(values[2U]), nullptr);\n";
  }
  std::vector<KernelPortInfo> seed_inputs;
  if (options.inspect_previous_output) {
    seed_body += "    values[5U] = reinterpret_cast<uintptr_t>(chains_[5U].GetValue<void *>());\n";
    seed_inputs = resolve.outputs;
  }
  AddProbe(main, "seed_func_handle_inputs", std::move(seed_body), std::move(seed_inputs), std::move(seed_ports));
  AddKernel(main, resolve);
  AddProbe(main, "observe_func_handle",
           "    values[4U] = reinterpret_cast<uintptr_t>(chains_[5U].GetValue<void *>());\n", resolve.outputs, {});
  main.kernel_dependencies = {{0U, 1U}, {1U, 2U}};
}

void BuildResolveSo(const ResolveOptions &options, ProgramInfo &program, GertModelDataFile &so) {
  ASSERT_NO_FATAL_FAILURE(PrepareResolveProgram(options, program));
  auto &main = program.main;

  ProgramBodyCodegenOption codegen;
  codegen.model_name = "cacheable_func_handle";
  codegen.interface_file_name = "cacheable_func_handle.h";
  codegen.source_file_name = "cacheable_func_handle.cpp";
  codegen.makefile_file_name = "Makefile";
  codegen.thread_num = options.threads;
  ProgramBodyCodegenResult generated;
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, codegen, generated), ge::SUCCESS);
  constexpr char kCreateResolveOutput[] = "CreateContextOutput(kOm2Model.program.main[1U])";
  bool has_creator_call = false;
  for (const auto &artifact : generated.artifacts) {
    const std::string source(reinterpret_cast<const char *>(artifact.data.get()), artifact.data_size);
    EXPECT_EQ(source.find("func_handle_cache_"), std::string::npos);
    EXPECT_EQ(source.find("ResolveCachedFuncHandle"), std::string::npos);
    has_creator_call = has_creator_call || source.find(kCreateResolveOutput) != std::string::npos;
  }
  EXPECT_TRUE(has_creator_call);

  ASSERT_EQ(ProgramOptimizer(ProgramOptimizeOption{options.threads}).Run(program), ge::SUCCESS);
  ASSERT_EQ(program.func_handle_cache_slot_count, 1U);
  ASSERT_NO_FATAL_FAILURE(ExpectRewrite(main.kernels[1U], 0U, options.const_name));
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, codegen, generated), ge::SUCCESS);
  std::string source;
  for (const auto &artifact : generated.artifacts) {
    source.append(reinterpret_cast<const char *>(artifact.data.get()), artifact.data_size);
  }
  EXPECT_EQ(source.find(kCreateResolveOutput), std::string::npos);
  if (options.threads > 1U) {
    EXPECT_NE(source.find("aclError main_fused_w2_u0()"), std::string::npos);
    EXPECT_NE(source.find("GeOm2RunStaticWorkerPool(worker_pool_"), std::string::npos);
  } else {
    EXPECT_NE(source.find("aclError main_fused_r0_s0()"), std::string::npos);
  }
  EXPECT_EQ(source.find("aclError RunKernelImplM1()"), std::string::npos);
  EXPECT_NE(source.find("std::array<FuncHandleCacheSlot, 1U>"), std::string::npos);
  ASSERT_EQ(ge::Om2Utils::CompileGeneratedCppToSo(generated.artifacts, {codegen.model_name, codegen.model_name, 0U}, so,
                                                  false),
            ge::SUCCESS);
}

enum class LookupResult { kHandle, kFailure, kNull };

class FuncLookupObserver final : public ge::AclRuntimeStub {
 public:
  struct Call {
    aclrtBinHandle bin;
    uint64_t key;
    std::string name;
    bool by_entry;
    std::thread::id thread;
  };

  FuncLookupObserver() : previous_(ge::AclRuntimeStub::GetInstance()) {
    ge::AclRuntimeStub::Install(this);
  }

  ~FuncLookupObserver() override {
    ge::AclRuntimeStub::Install(previous_);
  }

  static void InstallOnWorker(void *observer) {
    ge::AclRuntimeStub::Install(static_cast<FuncLookupObserver *>(observer));
  }

  aclError aclrtBinaryGetFunctionByEntry(aclrtBinHandle bin, uint64_t key, aclrtFuncHandle *handle) override {
    calls.push_back({bin, key, {}, true, std::this_thread::get_id()});
    return SupplyHandle(handle);
  }

  aclError aclrtBinaryGetFunction(aclrtBinHandle bin, const char *name, aclrtFuncHandle *handle) override {
    calls.push_back({bin, 0U, name == nullptr ? "" : name, false, std::this_thread::get_id()});
    return SupplyHandle(handle);
  }

  uintptr_t HandleForCall(const size_t call) const {
    return reinterpret_cast<uintptr_t>(&handles_.at(call));
  }

  std::vector<Call> calls;
  LookupResult result = LookupResult::kHandle;

 private:
  aclError SupplyHandle(aclrtFuncHandle *handle) {
    *handle =
        result == LookupResult::kNull ? nullptr : reinterpret_cast<aclrtFuncHandle>(HandleForCall(calls.size() - 1U));
    return result == LookupResult::kFailure ? ACL_ERROR_RT_PARAM_INVALID : ACL_SUCCESS;
  }

  ge::AclRuntimeStub *const previous_;
  std::array<uint64_t, 32U> handles_{};
};

class ResolveInvocation {
 public:
  ResolveInvocation() {
    SetBinary(&binary_);
    SetName(kConstName);
    SetEntryFlag(1U);
  }

  void SetBinary(void *binary) {
    values_[0U] = reinterpret_cast<uintptr_t>(binary);
  }

  void SetKey(const uint64_t key) {
    values_[1U] = key;
  }

  void SetName(const char *name) {
    values_[2U] = reinterpret_cast<uintptr_t>(name);
  }

  void SetEntryFlag(const uint32_t flag) {
    values_[3U] = flag;
  }

  void SetWorkerObserver(FuncLookupObserver &observer) {
    values_[6U] = reinterpret_cast<uintptr_t>(&FuncLookupObserver::InstallOnWorker);
    values_[7U] = reinterpret_cast<uintptr_t>(&observer);
  }

  uintptr_t Output() const {
    return values_[4U];
  }

  uintptr_t PreviousOutput() const {
    return values_[5U];
  }

  template <typename Runner>
  aclError Load(Runner &runner, const ProgramInfo &program) {
    GertModelDynamicLoadConfig dynamic;
    dynamic.rt_session = values_.data();
    dynamic.exec_const_data = program.exec_const_blob.empty() ? nullptr : program.exec_const_blob.data();
    dynamic.exec_const_size = program.exec_const_blob.size();
    GertModelLoadConfig load;
    load.dynamic_config = &dynamic;
    return runner.Load(load);
  }

 private:
  uint64_t binary_ = 0U;
  std::array<uintptr_t, 8U> values_{};
};

// Both instances must use one dlopen handle so an accidentally static cache is observable.
class SharedResolveSo {
 public:
  ~SharedResolveSo() {
    if (library_ != nullptr) {
      (void)dlclose(library_);
    }
  }

  void Open(const GertModelDataFile &so) {
    char path[] = "/tmp/ge_om2_resolve_XXXXXX";
    const int fd = mkstemp(path);
    ASSERT_GE(fd, 0);
    auto *file = fdopen(fd, "wb");
    if (file == nullptr) {
      (void)close(fd);
      (void)unlink(path);
      FAIL() << "fdopen failed";
    }
    const auto written = std::fwrite(so.data.get(), 1U, so.data_size, file);
    const auto close_result = std::fclose(file);
    library_ = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    (void)unlink(path);
    ASSERT_EQ(written, so.data_size);
    ASSERT_EQ(close_result, 0);
    ASSERT_NE(library_, nullptr) << dlerror();
    load_ = reinterpret_cast<decltype(load_)>(dlsym(library_, "GertModelLoad"));
    run_ = reinterpret_cast<decltype(run_)>(dlsym(library_, "GertModelRun"));
    unload_ = reinterpret_cast<decltype(unload_)>(dlsym(library_, "GertModelUnload"));
    ASSERT_NE(load_, nullptr);
    ASSERT_NE(run_, nullptr);
    ASSERT_NE(unload_, nullptr);
  }

  class Instance {
   public:
    explicit Instance(const SharedResolveSo &shared) : shared_(shared) {}
    ~Instance() {
      if (model_ != nullptr) {
        (void)Unload();
      }
    }

    aclError Load(const GertModelLoadConfig &config) {
      GertModelLoadOutput output;
      return shared_.load_(&config, &model_, &output);
    }

    aclError Run(const GertModelRunConfig &config) {
      GertModelRunOutput output;
      return shared_.run_(model_, &config, &output);
    }

    aclError Unload() {
      GertModelUnloadConfig config;
      GertModelUnloadOutput output;
      const auto status = shared_.unload_(model_, &config, &output);
      model_ = nullptr;
      return status;
    }

   private:
    const SharedResolveSo &shared_;
    GertModelHandle model_ = nullptr;
  };

 private:
  void *library_ = nullptr;
  decltype(&GertModelLoad) load_ = nullptr;
  decltype(&GertModelRun) run_ = nullptr;
  decltype(&GertModelUnload) unload_ = nullptr;
};

class CacheableFuncHandleSoUT : public ge::om2_test::DynamicPackageTest {
 protected:
  void SetUp() override {
    DynamicPackageTest::SetUp();
    ge::GetThreadLocalContext().SetGraphOption(
        {{"ge.buildConfig",
          "make -s CXXFLAGS='-std=c++17 -fPIC -O0 -D_GLIBCXX_USE_CXX11_ABI=0' "
          "LDLIBS='-lgert -lregister -lopp_registry -lmetadef -lacl_rt -lc_sec'"}});
  }
};

TEST_F(CacheableFuncHandleSoUT, HitsSteadyEntryAndMissesOnKeyOrBinaryChanges) {
  // slow_test_limit = 5000
  // Compiles generated model SOs as part of this test.
  FuncLookupObserver lookup;
  ProgramInfo program;
  GertModelDataFile so;
  ASSERT_NO_FATAL_FAILURE(BuildResolveSo({}, program, so));
  ResolveInvocation invocation;
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_TRUE(runner.Open(so)) << runner.Error();
  ASSERT_EQ(invocation.Load(runner, program), ACL_SUCCESS);

  for (size_t i = 0U; i < 5U; ++i) {
    invocation.SetKey(10U);
    invocation.SetEntryFlag(i + 1U);
    ASSERT_EQ(runner.Run(GertModelRunConfig{}), ACL_SUCCESS);
    ASSERT_EQ(lookup.calls.size(), 1U);
    EXPECT_EQ(invocation.Output(), lookup.HandleForCall(0U));
  }
  const std::array<uint64_t, 5U> key_sequence{10U, 10U, 20U, 20U, 10U};
  const std::array<size_t, 5U> call_counts{1U, 1U, 2U, 2U, 3U};
  for (size_t i = 0U; i < key_sequence.size(); ++i) {
    invocation.SetKey(key_sequence[i]);
    ASSERT_EQ(runner.Run(GertModelRunConfig{}), ACL_SUCCESS);
    ASSERT_EQ(lookup.calls.size(), call_counts[i]);
    EXPECT_EQ(invocation.Output(), lookup.HandleForCall(call_counts[i] - 1U));
  }
  uint64_t new_binary = 0U;
  invocation.SetBinary(&new_binary);
  ASSERT_EQ(runner.Run(GertModelRunConfig{}), ACL_SUCCESS);
  ASSERT_EQ(lookup.calls.size(), 4U);
  EXPECT_EQ(invocation.Output(), lookup.HandleForCall(3U));
  EXPECT_EQ(lookup.calls[3U].bin, &new_binary);
  EXPECT_EQ(lookup.calls[3U].key, 10U);
  EXPECT_TRUE(lookup.calls[3U].by_entry);
  EXPECT_EQ(lookup.calls[0U].key, 10U);
  EXPECT_EQ(lookup.calls[1U].key, 20U);
  EXPECT_EQ(lookup.calls[2U].key, 10U);
  EXPECT_EQ(runner.Unload(), ACL_SUCCESS);
}

TEST_F(CacheableFuncHandleSoUT, CachesConstantNamesButLooksUpMutableNamesAtSameAddress) {
  // slow_test_limit = 9000
  // Compiles generated model SOs as part of this test.
  for (const bool const_name : {false, true}) {
    SCOPED_TRACE(const_name);
    FuncLookupObserver lookup;
    ProgramInfo program;
    GertModelDataFile so;
    ASSERT_NO_FATAL_FAILURE(BuildResolveSo({const_name}, program, so));
    char mutable_name[16U] = "first_name";
    ResolveInvocation invocation;
    invocation.SetEntryFlag(0U);
    invocation.SetName(mutable_name);
    ge::om2_test::GeneratedModelRunner runner;
    ASSERT_TRUE(runner.Open(so)) << runner.Error();
    ASSERT_EQ(invocation.Load(runner, program), ACL_SUCCESS);
    ASSERT_EQ(runner.Run(GertModelRunConfig{}), ACL_SUCCESS);
    ASSERT_EQ(lookup.calls.size(), 1U);
    EXPECT_EQ(invocation.Output(), lookup.HandleForCall(0U));
    EXPECT_EQ(lookup.calls[0U].name, const_name ? kConstName : "first_name");
    EXPECT_FALSE(lookup.calls[0U].by_entry);

    ASSERT_EQ(memcpy_s(mutable_name, sizeof(mutable_name), "second_name", sizeof("second_name")), EOK);
    ASSERT_EQ(runner.Run(GertModelRunConfig{}), ACL_SUCCESS);
    ASSERT_EQ(lookup.calls.size(), const_name ? 1U : 2U);
    EXPECT_EQ(invocation.Output(), lookup.HandleForCall(const_name ? 0U : 1U));
    if (!const_name) {
      EXPECT_EQ(lookup.calls[1U].name, "second_name");
      EXPECT_FALSE(lookup.calls[1U].by_entry);
    }

    invocation.SetEntryFlag(1U);
    invocation.SetKey(81U);
    ASSERT_EQ(runner.Run(GertModelRunConfig{}), ACL_SUCCESS);
    EXPECT_TRUE(lookup.calls.back().by_entry);
    EXPECT_EQ(lookup.calls.back().key, 81U);
    const auto count_after_entry = lookup.calls.size();
    invocation.SetEntryFlag(0U);
    ASSERT_EQ(runner.Run(GertModelRunConfig{}), ACL_SUCCESS);
    ASSERT_EQ(lookup.calls.size(), count_after_entry + 1U);
    EXPECT_FALSE(lookup.calls.back().by_entry);
    EXPECT_EQ(invocation.Output(), lookup.HandleForCall(count_after_entry));
    invocation.SetEntryFlag(1U);
    ASSERT_EQ(runner.Run(GertModelRunConfig{}), ACL_SUCCESS);
    if (const_name) {
      ASSERT_EQ(lookup.calls.size(), count_after_entry + 2U);
      EXPECT_TRUE(lookup.calls.back().by_entry);
      EXPECT_EQ(invocation.Output(), lookup.HandleForCall(count_after_entry + 1U));
    } else {
      ASSERT_EQ(lookup.calls.size(), count_after_entry + 1U);
      EXPECT_EQ(invocation.Output(), lookup.HandleForCall(count_after_entry - 1U));
    }
    EXPECT_EQ(runner.Unload(), ACL_SUCCESS);
  }
}

void CheckResolveFailures(bool by_name, FuncLookupObserver &lookup, ResolveInvocation &invocation,
                          ge::om2_test::GeneratedModelRunner &runner, uint64_t &initial_binary, uint64_t &other_binary,
                          uintptr_t first) {
  for (const auto failure : {LookupResult::kFailure, LookupResult::kNull}) {
    SCOPED_TRACE(static_cast<int>(failure));
    const auto calls_before = lookup.calls.size();
    if (by_name) {
      invocation.SetBinary(&other_binary);
    } else {
      invocation.SetKey(2U);
    }
    lookup.result = failure;
    EXPECT_NE(runner.Run(GertModelRunConfig{}), ACL_SUCCESS);
    ASSERT_EQ(lookup.calls.size(), calls_before + 1U);
    EXPECT_EQ(lookup.calls.back().by_entry, !by_name);
    EXPECT_EQ(invocation.Output(), first);
    EXPECT_EQ(invocation.PreviousOutput(), first);
    invocation.SetBinary(&initial_binary);
    invocation.SetKey(1U);
    lookup.result = LookupResult::kHandle;
    ASSERT_EQ(runner.Run(GertModelRunConfig{}), ACL_SUCCESS);
    EXPECT_EQ(lookup.calls.size(), calls_before + 1U);
    EXPECT_EQ(invocation.Output(), first);
    EXPECT_EQ(invocation.PreviousOutput(), first);
  }
}

TEST_F(CacheableFuncHandleSoUT, LookupErrorsAndNullResultsPreservePreviousHandleAndOutput) {
  // slow_test_limit = 9000
  // Compiles generated model SOs as part of this test.
  for (const bool by_name : {false, true}) {
    SCOPED_TRACE(by_name);
    FuncLookupObserver lookup;
    ProgramInfo program;
    GertModelDataFile so;
    ASSERT_NO_FATAL_FAILURE(BuildResolveSo({by_name, true}, program, so));
    uint64_t initial_binary = 0U;
    uint64_t other_binary = 0U;
    ResolveInvocation invocation;
    invocation.SetBinary(&initial_binary);
    invocation.SetEntryFlag(by_name ? 0U : 1U);
    invocation.SetKey(1U);
    ge::om2_test::GeneratedModelRunner runner;
    ASSERT_TRUE(runner.Open(so)) << runner.Error();
    ASSERT_EQ(invocation.Load(runner, program), ACL_SUCCESS);
    ASSERT_EQ(runner.Run(GertModelRunConfig{}), ACL_SUCCESS);
    ASSERT_EQ(lookup.calls.size(), 1U);
    const auto first = invocation.Output();
    ASSERT_EQ(first, lookup.HandleForCall(0U));
    EXPECT_EQ(lookup.calls[0U].by_entry, !by_name);

    ASSERT_NO_FATAL_FAILURE(
        CheckResolveFailures(by_name, lookup, invocation, runner, initial_binary, other_binary, first));

    if (!by_name) {
      invocation.SetName(nullptr);
      EXPECT_NE(runner.Run(GertModelRunConfig{}), ACL_SUCCESS);
      invocation.SetName(kConstName);
    }
    invocation.SetBinary(nullptr);
    EXPECT_NE(runner.Run(GertModelRunConfig{}), ACL_SUCCESS);
    EXPECT_EQ(lookup.calls.size(), 3U);
    EXPECT_EQ(invocation.Output(), first);
    EXPECT_EQ(invocation.PreviousOutput(), first);
    EXPECT_EQ(runner.Unload(), ACL_SUCCESS);
  }
}

TEST_F(CacheableFuncHandleSoUT, UnloadReloadAndOtherInstancesHaveIndependentSlots) {
  // slow_test_limit = 5000
  // Compiles generated model SOs as part of this test.
  FuncLookupObserver lookup;
  ProgramInfo program;
  GertModelDataFile so;
  ASSERT_NO_FATAL_FAILURE(BuildResolveSo({}, program, so));
  uint64_t shared_binary = 0U;
  ResolveInvocation first;
  ResolveInvocation second;
  first.SetBinary(&shared_binary);
  second.SetBinary(&shared_binary);
  first.SetKey(19U);
  second.SetKey(19U);
  SharedResolveSo shared_so;
  ASSERT_NO_FATAL_FAILURE(shared_so.Open(so));
  SharedResolveSo::Instance first_runner(shared_so);
  SharedResolveSo::Instance second_runner(shared_so);
  ASSERT_EQ(first.Load(first_runner, program), ACL_SUCCESS);
  ASSERT_EQ(second.Load(second_runner, program), ACL_SUCCESS);
  ASSERT_EQ(first_runner.Run(GertModelRunConfig{}), ACL_SUCCESS);
  ASSERT_EQ(second_runner.Run(GertModelRunConfig{}), ACL_SUCCESS);
  ASSERT_EQ(lookup.calls.size(), 2U);
  EXPECT_EQ(first.Output(), lookup.HandleForCall(0U));
  EXPECT_EQ(second.Output(), lookup.HandleForCall(1U));

  ASSERT_EQ(first_runner.Run(GertModelRunConfig{}), ACL_SUCCESS);
  ASSERT_EQ(second_runner.Run(GertModelRunConfig{}), ACL_SUCCESS);
  ASSERT_EQ(lookup.calls.size(), 2U);
  EXPECT_EQ(first.Output(), lookup.HandleForCall(0U));
  EXPECT_EQ(second.Output(), lookup.HandleForCall(1U));

  ASSERT_EQ(first_runner.Unload(), ACL_SUCCESS);
  ASSERT_EQ(first.Load(first_runner, program), ACL_SUCCESS);
  ASSERT_EQ(first_runner.Run(GertModelRunConfig{}), ACL_SUCCESS);
  ASSERT_EQ(second_runner.Run(GertModelRunConfig{}), ACL_SUCCESS);
  ASSERT_EQ(lookup.calls.size(), 3U);
  EXPECT_EQ(first.Output(), lookup.HandleForCall(2U));
  EXPECT_EQ(second.Output(), lookup.HandleForCall(1U));
  EXPECT_EQ(first_runner.Unload(), ACL_SUCCESS);
  EXPECT_EQ(second_runner.Unload(), ACL_SUCCESS);
}

TEST_F(CacheableFuncHandleSoUT, FusedThreeWorkersResolveOnNormalLaneAndCacheHits) {
  // slow_test_limit = 5000
  // Compiles generated model SOs as part of this test.
  GertRuntimeStub runtime(std::make_unique<RuntimeStubImpl>(), true, nullptr);
  FuncLookupObserver lookup;
  ProgramInfo program;
  GertModelDataFile so;
  ASSERT_NO_FATAL_FAILURE(BuildResolveSo({false, false, 3U}, program, so));
  ResolveInvocation invocation;
  // ACL stub installation is thread-local. Bind it before lookup on the generated NORMAL lane.
  invocation.SetWorkerObserver(lookup);
  invocation.SetKey(22U);
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_TRUE(runner.Open(so)) << runner.Error();
  ASSERT_EQ(invocation.Load(runner, program), ACL_SUCCESS);
  ASSERT_EQ(runner.Run(GertModelRunConfig{}), ACL_SUCCESS);
  ASSERT_EQ(runner.Run(GertModelRunConfig{}), ACL_SUCCESS);
  ASSERT_EQ(lookup.calls.size(), 1U);
  EXPECT_NE(lookup.calls[0U].thread, std::this_thread::get_id());
  EXPECT_EQ(invocation.Output(), lookup.HandleForCall(0U));
  EXPECT_EQ(runner.Unload(), ACL_SUCCESS);
}

TEST(CacheableFuncHandlePassUT, PreservesCustomResolveAndItsOutputsCreator) {
  auto program = NewProgram();
  auto custom = ResolveKernel();
  custom.is_custom_kernel = true;
  custom.output_policy = OutputCreatePolicy::kOutputsCreator;
  const auto index = AddKernel(program.main, std::move(custom));

  ASSERT_NO_FATAL_FAILURE(ExpectPassRun(program, false));
  const auto &kernel = program.main.kernels[index];
  EXPECT_EQ(kernel.kernel_type, kResolve);
  EXPECT_EQ(kernel.impl_type, KernelImplType::kRunFuncImpl);
  EXPECT_EQ(kernel.output_policy, OutputCreatePolicy::kOutputsCreator);
  EXPECT_EQ(kernel.code_builder, nullptr);
  EXPECT_EQ(program.func_handle_cache_slot_count, 0U);
}
}  // namespace
}  // namespace om2
}  // namespace gert
