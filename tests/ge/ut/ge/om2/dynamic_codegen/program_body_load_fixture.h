/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef GE_TESTS_OM2_PROGRAM_BODY_LOAD_FIXTURE_H_
#define GE_TESTS_OM2_PROGRAM_BODY_LOAD_FIXTURE_H_

uint32_t LoadSerialInit(KernelContext *context) {
  ++context->GetInputValue<uintptr_t *>(0U)[10U];
  return program_body_fixture::LifecycleInit(context);
}
uint32_t LoadMtInit(KernelContext *context) {
  ++context->GetInputValue<uintptr_t *>(0U)[11U];
  return program_body_fixture::LifecycleInit(context);
}
uint32_t LoadViewMain(KernelContext *context, uint64_t value, size_t thread_slot) {
  if (context->GetInputValue<uint64_t>(3U) != value) {
    return ge::GRAPH_FAILED;
  }
  context->GetInputValue<uintptr_t *>(0U)[thread_slot] = std::hash<std::thread::id>{}(std::this_thread::get_id());
  return program_body_fixture::LifecycleMain(context);
}
uint32_t LoadSerialMain(KernelContext *context) {
  return LoadViewMain(context, 17U, 12U);
}
uint32_t LoadMtMain(KernelContext *context) {
  return LoadViewMain(context, 99U, 13U);
}
uint32_t LoadSerialDeinit(KernelContext *context) {
  ++context->GetInputValue<uintptr_t *>(0U)[14U];
  return program_body_fixture::LifecycleDeinit(context);
}
uint32_t LoadMtDeinit(KernelContext *context) {
  ++context->GetInputValue<uintptr_t *>(0U)[15U];
  return program_body_fixture::LifecycleDeinit(context);
}
REGISTER_KERNEL(Om2LoadSerialInit).RunFunc(LoadSerialInit);
REGISTER_KERNEL(Om2LoadMtInit).RunFunc(LoadMtInit);
REGISTER_KERNEL(Om2LoadSerialMain).RunFunc(LoadSerialMain);
REGISTER_KERNEL(Om2LoadMtMain).RunFunc(LoadMtMain);
REGISTER_KERNEL(Om2LoadSerialDeinit).RunFunc(LoadSerialDeinit);
REGISTER_KERNEL(Om2LoadMtDeinit).RunFunc(LoadMtDeinit);

ProgramVariants LoadSelectionVariants(bool with_mt = true) {
  ProgramVariants variants;
  variants.serial = LifecycleProgram();
  variants.serial.chains.push_back({3U, ChainSourceKind::kConstant});
  if (with_mt) {
    variants.multithread = std::make_unique<ProgramInfo>(variants.serial);
  }
  for (auto *program : {&variants.serial, variants.multithread.get()}) {
    if (program == nullptr) {
      continue;
    }
    const bool mt = program != &variants.serial;
    program_body_fixture::UseRegisteredKernel(program->init.kernels[0U], mt ? "Om2LoadMtInit" : "Om2LoadSerialInit",
                                              {{0U, Om2ValueType::kVoidPtr}, {1U, Om2ValueType::kVoidPtr}},
                                              {{2U, Om2ValueType::kVoidPtr}});
    program_body_fixture::UseRegisteredKernel(program->main.kernels[0U], mt ? "Om2LoadMtMain" : "Om2LoadSerialMain",
                                              {{0U, Om2ValueType::kVoidPtr},
                                               {1U, Om2ValueType::kVoidPtr},
                                               {2U, Om2ValueType::kVoidPtr},
                                               {3U, Om2ValueType::kUInt64T}});
    program_body_fixture::UseRegisteredKernel(
        program->deinit.kernels[0U], mt ? "Om2LoadMtDeinit" : "Om2LoadSerialDeinit",
        {{0U, Om2ValueType::kVoidPtr}, {1U, Om2ValueType::kVoidPtr}}, {{2U, Om2ValueType::kVoidPtr}});
    ExecConstPacker packer;
    const uint64_t value = mt ? 99U : 17U;
    EXPECT_EQ(packer.Add(3U, &value, sizeof(value), false), ge::GRAPH_SUCCESS);
    EXPECT_EQ(packer.Finalize(*program), ge::GRAPH_SUCCESS);
  }
  return variants;
}

constexpr char kLoadRuntimeExports[] = R"(
#if defined(OM2_RUNTIME_HAS_MT)
#endif
extern "C" OM2_EXPORT bool Om2TestEffectiveFree(GertModelHandle handle) {
#if defined(OM2_RUNTIME_HAS_MT)
  const auto &r = om2::AsRuntime(*static_cast<om2::Runtime *>(handle));
  for (const auto phase : {r.plan_.model->program.init, r.plan_.model->program.main, r.plan_.model->program.deinit}) {
    for (const auto &kernel : phase) {
      if (!kernel.is_custom_kernel && kernel.impl_type == om2::kRunFuncImpl && std::strcmp(kernel.kernel_type, "FreeMemory") == 0) { return true; }
    }
  }
  return false;
#else
  (void)handle; return false;
#endif
}
extern "C" OM2_EXPORT uint64_t Om2TestBuilds() { return om2::g_test_builds; }
extern "C" OM2_EXPORT uint64_t Om2TestWorkers(GertModelHandle handle) {
#if defined(OM2_RUNTIME_HAS_MT)
  const auto &runtime = om2::AsRuntime(*static_cast<om2::Runtime *>(handle));
  return runtime.selected_plan_ == nullptr ? 0U : runtime.selected_plan_->schedule.worker_types.size();
#else
  (void)handle; return 0U;
#endif
}
extern "C" OM2_EXPORT int32_t Om2TestParse(size_t *workers) { om2::LoadSelection choice; return om2::ParseRequestedWorkers(*workers, choice); }
extern "C" OM2_EXPORT uint64_t Om2TestOwnedDefinitions(GertModelHandle handle) {
#if defined(OM2_RUNTIME_HAS_MT)
  const auto &r = om2::AsRuntime(*static_cast<om2::Runtime *>(handle));
  return r.selected_plan_ != nullptr && !r.selected_plan_->main.empty();
#else
  (void)handle; return 0U;
#endif
}
extern "C" OM2_EXPORT const char *Om2TestDefinitionType(GertModelHandle handle, uint32_t index) {
  const auto &r = om2::AsRuntime(*static_cast<om2::Runtime *>(handle));
  return index < r.plan_.model->program.main.size ? r.plan_.model->program.main[index].kernel_type : nullptr;
}
extern "C" OM2_EXPORT const char *Om2TestContextType(GertModelHandle handle, uint32_t index) {
  const auto &r = om2::AsRuntime(*static_cast<om2::Runtime *>(handle));
  if (index >= r.run_entries_[1U].size() || r.run_entries_[1U][index].context == nullptr) { return nullptr; }
  const auto *info = static_cast<const gert::KernelExtendInfo *>(r.run_entries_[1U][index].context->GetKernelExtend());
  return info == nullptr ? nullptr : info->GetKernelType();
}
extern "C" OM2_EXPORT uint64_t Om2TestFreeLookups(uint32_t kind) {
  return kind < 2U ? om2::g_test_free_lookups[kind] : 0U;
}
)";

void InstrumentLoadRuntime(ProgramVariantsCodegenResult &generated, const ProgramBodyCodegenOption &option,
                           const char *missing_builtin = nullptr) {
  for (auto &artifact : generated.artifacts) {
    const std::string name = GertGetStr(artifact.file_name);
    if (name == "runtime/multithread/om2_dyn_planner.cc") {
      std::string source = "#include <cstdint>\nnamespace om2 { extern uint64_t g_test_builds; }\n" +
                           std::string(reinterpret_cast<const char *>(artifact.data.get()), artifact.data_size);
      const std::string build = "  const auto status =";
      const auto call = source.find(build);
      ASSERT_NE(call, std::string::npos);
      source.insert(call, "  ++g_test_builds;\n");
      artifact.data = GertMakeFileData(source.data(), source.size());
      artifact.data_size = source.size();
      continue;
    }
    if (name != "runtime/om2_dyn_runtime.cc") {
      continue;
    }
    std::string source(reinterpret_cast<const char *>(artifact.data.get()), artifact.data_size);
    source =
        "#include <cstdint>\nnamespace om2 { __attribute__((visibility(\"hidden\"))) uint64_t g_test_builds = 0U; "
        "__attribute__((visibility(\"hidden\"))) uint64_t g_test_free_lookups[2U] = {}; }\n" +
        source;
    const std::string entry = "bool HasBuiltin(const char *type) {\n";
    const auto where = source.find(entry);
    ASSERT_NE(where, std::string::npos);
    std::string probe =
        "  if (std::strcmp(type, \"FreeMemory\") == 0) { ++g_test_free_lookups[0U]; }\n"
        "  if (std::strcmp(type, \"FreeMemoryHoldAddr\") == 0) { ++g_test_free_lookups[1U]; }\n";
    if (missing_builtin != nullptr) {
      probe += "  if (std::strcmp(type, \"" + std::string(missing_builtin) + "\") == 0) { return false; }\n";
    }
    source.insert(where + entry.size(), probe);
    source += kLoadRuntimeExports;
    artifact.data = GertMakeFileData(source.data(), source.size());
    artifact.data_size = source.size();
    const auto *root = std::getenv("GE_OM2_DEBUG_DUMP_ROOT");
    if (root != nullptr && *root != '\0') {
      std::ofstream output(std::string(root) + "/" + option.model_name + "/memfd_runtime.cc");
      ASSERT_TRUE(output.is_open());
      output << source;
    }
  }
}

void ReplacePoolImport(ProgramVariantsCodegenResult &generated, const char *symbol, bool fail_create) {
  for (auto &artifact : generated.artifacts) {
    if (std::string(GertGetStr(artifact.file_name)) != "runtime/multithread/om2_dyn_worker_pool.h") {
      continue;
    }
    std::string source = "#define " + std::string(symbol) + " Om2TestPoolImport\n" +
                         std::string(reinterpret_cast<const char *>(artifact.data.get()), artifact.data_size);
    if (fail_create) {
      source += "\nextern \"C\" void *Om2TestPoolImport(size_t, const uint32_t *) { return nullptr; }\n";
    }
    artifact.data = GertMakeFileData(source.data(), source.size());
    artifact.data_size = source.size();
  }
}

struct LoadHost {
  std::array<uintptr_t, 16U> events{};
};
struct LoadSymbols {
  explicit LoadSymbols(ge::om2_test::GeneratedModelRunner &runner)
      : load(runner.GetSymbol<decltype(&GertModelLoad)>("GertModelLoad")),
        run(runner.GetSymbol<decltype(&GertModelRun)>("GertModelRun")),
        unload(runner.GetSymbol<decltype(&GertModelUnload)>("GertModelUnload")),
        workers(runner.GetSymbol<uint64_t (*)(GertModelHandle)>("Om2TestWorkers")),
        builds(runner.GetSymbol<uint64_t (*)()>("Om2TestBuilds")) {}
  ~LoadSymbols() {
    for (auto handle : handles) {
      if (handle != nullptr) {
        GertModelUnloadConfig c;
        unload(handle, &c, nullptr);
      }
    }
  }
  int32_t Load(const GertModelLoadConfig &config, GertModelHandle &handle) {
    handle = reinterpret_cast<GertModelHandle>(1U);
    const auto ret = load(&config, &handle, nullptr);
    if (ret == ACL_SUCCESS) {
      handles.push_back(handle);
    }
    return ret;
  }
  int32_t Unload(GertModelHandle &handle) {
    GertModelUnloadConfig config;
    const auto ret = unload(handle, &config, nullptr);
    for (auto &saved : handles) {
      if (saved == handle) {
        saved = nullptr;
      }
    }
    handle = nullptr;
    return ret;
  }
  decltype(&GertModelLoad) load;
  decltype(&GertModelRun) run;
  decltype(&GertModelUnload) unload;
  uint64_t (*workers)(GertModelHandle);
  uint64_t (*builds)();
  std::vector<GertModelHandle> handles;
};

void BindLoadHost(LoadHost &host, const ProgramVariantsCodegenResult &generated, GertModelDynamicLoadConfig &dynamic,
                  GertModelLoadConfig &load) {
  dynamic.rt_session = &host;
  dynamic.exec_const_data = generated.exec_const_blob.data();
  dynamic.exec_const_size = generated.exec_const_blob.size();
  load.dynamic_config = &dynamic;
}

#endif  // GE_TESTS_OM2_PROGRAM_BODY_LOAD_FIXTURE_H_
