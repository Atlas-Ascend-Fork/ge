/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef GE_TESTS_OM2_PROGRAM_BODY_LOAD_TESTS_H_
#define GE_TESTS_OM2_PROGRAM_BODY_LOAD_TESTS_H_

TEST_F(ProgramBodyCodegenUT, LoadPlanSetLocksActualWorkerCountAndInitializesOnlySelectedView) {
  auto variants = LoadSelectionVariants();
  const auto option = DualOption("load_plan_instances");
  ProgramVariantsCodegenResult generated;
  ASSERT_EQ(ProgramBodyCodegen().Generate(variants, option, generated), ge::SUCCESS);
  ASSERT_NO_FATAL_FAILURE(InstrumentLoadRuntime(generated, option));
  GertModelDataFile so;
  ASSERT_NO_FATAL_FAILURE(CompileDualFixture(generated, option, so));
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_TRUE(runner.Open(so)) << runner.Error();
  std::array<LoadHost, 4U> host;
  LoadSymbols api(runner);
  ASSERT_NE(api.workers, nullptr);
  ASSERT_NE(api.builds, nullptr);
  std::array<GertModelHandle, 4U> handles{};
  const size_t counts[] = {1U, 2U, 3U, 10U};
  for (size_t i = 0U; i < 4U; ++i) {
    const auto value = std::to_string(counts[i]);
    const ge::om2_test::ScopedEnvVar threads("MAX_RUNTIME_CORE_NUMBER", value.c_str());
    GertModelDynamicLoadConfig dynamic;
    GertModelLoadConfig load;
    BindLoadHost(host[i], generated, dynamic, load);
    ASSERT_EQ(api.Load(load, handles[i]), ACL_SUCCESS);
    EXPECT_EQ(api.workers(handles[i]), i == 0U ? 0U : counts[i]);
    EXPECT_EQ(host[i].events[10U], i == 0U ? 1U : 0U);
    EXPECT_EQ(host[i].events[11U], i == 0U ? 0U : 1U);
  }
  EXPECT_EQ(api.builds(), 3U);
  const auto caller = std::hash<std::thread::id>{}(std::this_thread::get_id());
  const ge::om2_test::ScopedEnvVar changed("MAX_RUNTIME_CORE_NUMBER", "not-an-integer");
  for (size_t round = 0U; round < 2U; ++round) {
    for (size_t i = 0U; i < 4U; ++i) {
      GertModelRunConfig run;
      EXPECT_EQ(api.run(handles[i], &run, nullptr), ACL_SUCCESS);
      EXPECT_EQ(api.workers(handles[i]), i == 0U ? 0U : counts[i]);
    }
  }
  EXPECT_EQ(api.builds(), 3U);
  EXPECT_EQ(host[0U].events[12U], caller);
  for (size_t i = 1U; i < 4U; ++i) {
    EXPECT_NE(host[i].events[13U], caller);
  }
  for (size_t i : {2U, 0U, 3U, 1U}) {
    EXPECT_EQ(api.Unload(handles[i]), ACL_SUCCESS);
    EXPECT_EQ(host[i].events[0U], 1U);
    EXPECT_EQ(host[i].events[1U], 2U);
    EXPECT_EQ(host[i].events[2U], 1U);
    EXPECT_EQ(host[i].events[14U], i == 0U ? 1U : 0U);
    EXPECT_EQ(host[i].events[15U], i == 0U ? 0U : 1U);
  }
}

TEST_F(ProgramBodyCodegenUT, LoadPlanSetValidatesWorkersBeforeSerialOnlyFallback) {
  auto variants = LoadSelectionVariants(false);
  const auto option = DualOption("load_plan_serial_validation");
  ProgramVariantsCodegenResult generated;
  ASSERT_EQ(ProgramBodyCodegen().Generate(variants, option, generated), ge::SUCCESS);
  ASSERT_NO_FATAL_FAILURE(InstrumentLoadRuntime(generated, option));
  GertModelDataFile so;
  ASSERT_NO_FATAL_FAILURE(CompileDualFixture(generated, option, so));
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_TRUE(runner.Open(so)) << runner.Error();
  LoadHost host;
  LoadSymbols api(runner);
  const auto parse = runner.GetSymbol<int32_t (*)(size_t *)>("Om2TestParse");
  ASSERT_NE(parse, nullptr);
  GertModelDynamicLoadConfig dynamic;
  GertModelLoadConfig load;
  BindLoadHost(host, generated, dynamic, load);
  for (const char *value : {"", "abc", "3x", "3 ", "2147483648", "-2147483649", "257", "9999999999999999999999"}) {
    SCOPED_TRACE(value);
    const ge::om2_test::ScopedEnvVar threads("MAX_RUNTIME_CORE_NUMBER", value);
    GertModelHandle handle;
    EXPECT_EQ(api.Load(load, handle), ACL_ERROR_INVALID_PARAM);
    EXPECT_EQ(handle, nullptr);
    EXPECT_EQ(host.events[0U], 0U);
  }
  for (const char *value : {"-2147483648", "0", "1", "3", "256"}) {
    SCOPED_TRACE(value);
    const ge::om2_test::ScopedEnvVar threads("MAX_RUNTIME_CORE_NUMBER", value);
    size_t count = 0U;
    EXPECT_EQ(parse(&count), ACL_SUCCESS);
    EXPECT_EQ(count, std::strtol(value, nullptr, 10) < 2 ? 1U : static_cast<size_t>(std::strtol(value, nullptr, 10)));
    GertModelHandle handle;
    ASSERT_EQ(api.Load(load, handle), ACL_SUCCESS);
    EXPECT_EQ(api.workers(handle), 0U);
    EXPECT_EQ(api.Unload(handle), ACL_SUCCESS);
  }
  EXPECT_EQ(api.builds(), 0U);
}

TEST_F(ProgramBodyCodegenUT, LoadPlanSetPoolCreationFailureDeinitializesWithoutRetryingSerial) {
  auto variants = LoadSelectionVariants();
  const auto option = DualOption("load_plan_start_failure");
  ProgramVariantsCodegenResult generated;
  ASSERT_EQ(ProgramBodyCodegen().Generate(variants, option, generated), ge::SUCCESS);
  ASSERT_NO_FATAL_FAILURE(InstrumentLoadRuntime(generated, option));
  ReplacePoolImport(generated, "GeOm2CreateStaticWorkerPool", true);
  GertModelDataFile so;
  ASSERT_NO_FATAL_FAILURE(CompileDualFixture(generated, option, so));
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_TRUE(runner.Open(so)) << runner.Error();
  LoadHost host;
  LoadSymbols api(runner);
  GertModelDynamicLoadConfig dynamic;
  GertModelLoadConfig load;
  BindLoadHost(host, generated, dynamic, load);
  const ge::om2_test::ScopedEnvVar threads("MAX_RUNTIME_CORE_NUMBER", "3");
  GertModelHandle handle;
  EXPECT_NE(api.Load(load, handle), ACL_SUCCESS);
  EXPECT_EQ(handle, nullptr);
  EXPECT_EQ(api.builds(), 1U);
  EXPECT_EQ(host.events[0U], 1U);
  EXPECT_EQ(host.events[2U], 1U);
  EXPECT_EQ(host.events[10U], 0U);
  EXPECT_EQ(host.events[11U], 1U);
  EXPECT_EQ(host.events[14U], 0U);
  EXPECT_EQ(host.events[15U], 1U);
}

TEST_F(ProgramBodyCodegenUT, LoadPlanSetMissingPoolCapabilitiesFallBackBeforeInit) {
  const char *symbols[] = {"GeOm2CreateStaticWorkerPool", "GeOm2DestroyStaticWorkerPool", "GeOm2RunStaticWorkerPool",
                           "GeOm2RunStaticWorkerPoolWithSubmissionWait"};
  for (size_t missing = 0U; missing < 4U; ++missing) {
    auto variants = LoadSelectionVariants();
    const auto name = "load_plan_capability_" + std::to_string(missing);
    const auto option = DualOption(name.c_str());
    ProgramVariantsCodegenResult generated;
    ASSERT_EQ(ProgramBodyCodegen().Generate(variants, option, generated), ge::SUCCESS);
    ASSERT_NO_FATAL_FAILURE(InstrumentLoadRuntime(generated, option));
    ReplacePoolImport(generated, symbols[missing], false);
    GertModelDataFile so;
    ASSERT_NO_FATAL_FAILURE(CompileDualFixture(generated, option, so));
    ge::om2_test::GeneratedModelRunner runner;
    ASSERT_TRUE(runner.Open(so)) << runner.Error();
    LoadHost host;
    LoadSymbols api(runner);
    GertModelDynamicLoadConfig dynamic;
    GertModelLoadConfig load;
    BindLoadHost(host, generated, dynamic, load);
    const ge::om2_test::ScopedEnvVar threads("MAX_RUNTIME_CORE_NUMBER", "3");
    GertModelHandle handle;
    ASSERT_EQ(api.Load(load, handle), ACL_SUCCESS);
    EXPECT_EQ(api.workers(handle), missing == 3U ? 3U : 0U);
    EXPECT_EQ(api.builds(), missing < 2U ? 0U : 1U);
    EXPECT_EQ(host.events[10U], missing == 3U ? 0U : 1U);
    EXPECT_EQ(host.events[11U], missing == 3U ? 1U : 0U);
    EXPECT_EQ(api.Unload(handle), ACL_SUCCESS);
  }
}

void SetLoadMemoryMain(ProgramVariants &variants, bool restored) {
  auto &main = variants.multithread->main;
  main = {};
  main.root_region_index = 0U;
  main.regions.resize(1U);
  for (const char *type : {"ExecuteOpLaunch", restored ? "FreeMemoryHoldAddr" : "FreeMemory"}) {
    KernelProgramInfo kernel;
    kernel.kernel_type = type;
    kernel.execution_node_name = "mt_probe_" + std::to_string(main.kernels.size());
    kernel.impl_type = KernelImplType::kRunFuncImpl;
    kernel.output_policy = OutputCreatePolicy::kTemporary;
    main.kernels.push_back(kernel);
    ProgramStep step;
    step.kernel_index = main.kernels.size() - 1U;
    main.regions[0U].steps.push_back(step);
  }
  main.kernel_dependencies.push_back({0U, 1U});
  if (restored) {
    main.restored_launch_free_edges.push_back({0U, 1U});
  }
  ASSERT_EQ(ClassifyKernelTask("ExecuteOpLaunch", 3U), ExecTaskType::LAUNCH);
  ASSERT_EQ(ClassifyKernelTask(main.kernels[1U].kernel_type.c_str(), 3U), ExecTaskType::MEMORY);
}

TEST_F(ProgramBodyCodegenUT, LoadPlanSetRequiresOnlySubmissionEntryForDeferredPlan) {
  for (bool missing_plain : {true, false}) {
    auto variants = LoadSelectionVariants();
    ASSERT_NO_FATAL_FAILURE(SetLoadMemoryMain(variants, true));
    const auto option = DualOption(missing_plain ? "load_plan_wait_only" : "load_plan_missing_wait");
    ProgramVariantsCodegenResult generated;
    ASSERT_EQ(ProgramBodyCodegen().Generate(variants, option, generated), ge::SUCCESS);
    ASSERT_NO_FATAL_FAILURE(InstrumentLoadRuntime(generated, option));
    ReplacePoolImport(generated,
                      missing_plain ? "GeOm2RunStaticWorkerPool" : "GeOm2RunStaticWorkerPoolWithSubmissionWait", false);
    GertModelDataFile so;
    ASSERT_NO_FATAL_FAILURE(CompileDualFixture(generated, option, so));
    ge::om2_test::GeneratedModelRunner runner;
    ASSERT_TRUE(runner.Open(so)) << runner.Error();
    LoadHost host;
    LoadSymbols api(runner);
    GertModelDynamicLoadConfig dynamic;
    GertModelLoadConfig load;
    BindLoadHost(host, generated, dynamic, load);
    const ge::om2_test::ScopedEnvVar threads("MAX_RUNTIME_CORE_NUMBER", "3");
    GertModelHandle handle;
    ASSERT_EQ(api.Load(load, handle), ACL_SUCCESS);
    EXPECT_EQ(api.builds(), 1U);
    EXPECT_EQ(api.workers(handle), missing_plain ? 3U : 0U);
    EXPECT_EQ(host.events[10U], missing_plain ? 0U : 1U);
    EXPECT_EQ(host.events[11U], missing_plain ? 1U : 0U);
    EXPECT_EQ(api.Unload(handle), ACL_SUCCESS);
  }
}

void SetLoadHoldOverrideProgram(ProgramVariants &variants) {
  ASSERT_NO_FATAL_FAILURE(SetLoadMemoryMain(variants, false));
  auto &serial = variants.serial.main.kernels[0U];
  serial.kernel_type = "FreeMemoryHoldAddr";
  serial.inputs.clear();
  serial.outputs.clear();
  serial.output_policy = OutputCreatePolicy::kTemporary;
  auto &program = *variants.multithread;
  auto &main = program.main;
  main.plan_type = ProgramPlanType::kStructuredTopological;
  main.regions.resize(3U);
  for (uint32_t id = 2U; id < 5U; ++id) {
    KernelProgramInfo kernel;
    kernel.kernel_type = id == 4U ? "FreeMemoryHoldAddr" : "AllocMemHbm";
    kernel.execution_node_name = "hold_probe_" + std::to_string(id);
    kernel.output_policy = OutputCreatePolicy::kTemporary;
    main.kernels.push_back(kernel);
  }
  const auto global = static_cast<uint32_t>(program.chains.size());
  program.chains.push_back({global, ChainSourceKind::kKernelOutput});
  program.chains.push_back({global + 1U, ChainSourceKind::kKernelOutput});
  main.kernels[2U].outputs = {{global, Om2ValueType::kVoidPtr}};
  main.kernels[1U].inputs = main.kernels[2U].outputs;
  main.kernels[3U].outputs = {{global + 1U, Om2ValueType::kVoidPtr}};
  main.kernels[4U].inputs = main.kernels[3U].outputs;
  ProgramStep branch;
  branch.kind = ProgramStepKind::kIf;
  branch.if_info.selector_chain_index = 3U;
  branch.if_info.selector_value_type = Om2ValueType::kUInt32T;
  branch.if_info.branches = {{99U, 1U}, {0U, 2U}};
  const auto kernel_step = [](uint32_t id) {
    ProgramStep step;
    step.kernel_index = id;
    return step;
  };
  main.regions[0U].steps = {kernel_step(2U), branch, kernel_step(1U)};
  main.regions[1U].steps = {kernel_step(3U), kernel_step(0U), kernel_step(4U)};
  main.regions[0U].step_control_dependencies = {{1U, 2U}};
  main.kernel_dependencies = {{2U, 1U}, {3U, 0U}, {3U, 4U}, {0U, 4U}};
  main.restored_launch_free_edges = {{0U, 4U}};
}

TEST_F(ProgramBodyCodegenUT, LoadPlanSetChecksEffectiveHoldTypeAndKeepsOriginalDefinitionsReadOnly) {
  const char *missing[] = {"FreeMemory", "FreeMemoryHoldAddr", nullptr};
  for (const char *absent : missing) {
    auto variants = LoadSelectionVariants();
    ASSERT_NO_FATAL_FAILURE(SetLoadHoldOverrideProgram(variants));
    const bool missing_free = absent != nullptr && std::strcmp(absent, "FreeMemory") == 0;
    const auto option =
        DualOption(absent == nullptr ? "load_plan_hold_complete"
                                     : (missing_free ? "load_plan_hold_override" : "load_plan_hold_missing"));
    ProgramVariantsCodegenResult generated;
    ASSERT_EQ(ProgramBodyCodegen().Generate(variants, option, generated), ge::SUCCESS);
    // This real dispatch-to-Free control dependency is classified by the host, without editing generated tables.
    ASSERT_NO_FATAL_FAILURE(InstrumentLoadRuntime(generated, option, absent));
    GertModelDataFile so;
    ASSERT_NO_FATAL_FAILURE(CompileDualFixture(generated, option, so));
    ge::om2_test::GeneratedModelRunner runner;
    ASSERT_TRUE(runner.Open(so)) << runner.Error();
    LoadHost host;
    LoadSymbols api(runner);
    const auto owned = runner.GetSymbol<uint64_t (*)(GertModelHandle)>("Om2TestOwnedDefinitions");
    const auto definition = runner.GetSymbol<const char *(*)(GertModelHandle, uint32_t)>("Om2TestDefinitionType");
    const auto context = runner.GetSymbol<const char *(*)(GertModelHandle, uint32_t)>("Om2TestContextType");
    const auto lookups = runner.GetSymbol<uint64_t (*)(uint32_t)>("Om2TestFreeLookups");
    ASSERT_NE(owned, nullptr);
    ASSERT_NE(definition, nullptr);
    ASSERT_NE(context, nullptr);
    ASSERT_NE(lookups, nullptr);
    for (const char *n : {"2", "3", "2"}) {
      const bool upgraded = std::strcmp(n, "3") == 0;
      const bool mt = absent == nullptr || upgraded == missing_free;
      const ge::om2_test::ScopedEnvVar threads("MAX_RUNTIME_CORE_NUMBER", n);
      GertModelDynamicLoadConfig dynamic;
      GertModelLoadConfig load;
      BindLoadHost(host, generated, dynamic, load);
      GertModelHandle handle;
      ASSERT_EQ(api.Load(load, handle), ACL_SUCCESS);
      EXPECT_EQ(api.workers(handle), mt ? static_cast<size_t>(std::atoi(n)) : 0U);
      if (mt) {
        const char *type = upgraded ? "FreeMemoryHoldAddr" : "FreeMemory";
        EXPECT_STREQ(definition(handle, 1U), type);
        EXPECT_STREQ(context(handle, 1U), type);
        EXPECT_EQ(owned(handle), upgraded ? 1U : 0U);
      }
      EXPECT_EQ(api.Unload(handle), ACL_SUCCESS);
    }
    EXPECT_EQ(api.builds(), 3U);
    EXPECT_EQ(lookups(0U), 2U);  // Non-upgraded instances only ask for the original Free.
    // The existing Hold is shared with serial; only the new N=3 override requires this capability probe.
    EXPECT_EQ(lookups(1U), 1U);
  }
}

TEST_F(ProgramBodyCodegenUT, RejectsWhileMtProgramBeforeEmittingLoadInput) {
  auto variants = LoadSelectionVariants();
  variants.multithread->main.regions[0U].steps[0U].kind = ProgramStepKind::kWhile;
  const auto option = DualOption("load_plan_invalid_host_program");
  ProgramVariantsCodegenResult generated;
  EXPECT_NE(ProgramBodyCodegen().Generate(variants, option, generated), ge::SUCCESS);
  EXPECT_TRUE(generated.artifacts.empty());
}

TEST_F(ProgramBodyCodegenUT, LoadPlanSetDoesNotPrejudgeUnrestoredCustomKernelsAsMissingCapability) {
  auto variants = LoadSelectionVariants();
  auto &kernel = variants.multithread->main.kernels[0U];
  kernel.kernel_type = "Om2TestUnrestoredCustom";
  kernel.is_custom_kernel = true;
  const auto option = DualOption("load_plan_custom_binding_failure");
  ProgramVariantsCodegenResult generated;
  ASSERT_EQ(ProgramBodyCodegen().Generate(variants, option, generated), ge::SUCCESS);
  ASSERT_NO_FATAL_FAILURE(InstrumentLoadRuntime(generated, option));
  GertModelDataFile so;
  ASSERT_NO_FATAL_FAILURE(CompileDualFixture(generated, option, so));
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_TRUE(runner.Open(so)) << runner.Error();
  LoadHost host;
  LoadSymbols api(runner);
  GertModelDynamicLoadConfig dynamic;
  GertModelLoadConfig load;
  BindLoadHost(host, generated, dynamic, load);
  const ge::om2_test::ScopedEnvVar threads("MAX_RUNTIME_CORE_NUMBER", "3");
  GertModelHandle handle;
  EXPECT_NE(api.Load(load, handle), ACL_SUCCESS);
  EXPECT_EQ(handle, nullptr);
  EXPECT_EQ(api.builds(), 1U);
  EXPECT_EQ(host.events[10U], 0U);
  EXPECT_EQ(host.events[11U], 0U);
}

TEST_F(ProgramBodyCodegenUT, LoadPlanSetMultistreamEnvironmentSelectsSerialBeforeAnyBuild) {
  auto variants = LoadSelectionVariants();
  const auto option = DualOption("load_plan_multistream_env");
  ProgramVariantsCodegenResult generated;
  ASSERT_EQ(ProgramBodyCodegen().Generate(variants, option, generated), ge::SUCCESS);
  ASSERT_NO_FATAL_FAILURE(InstrumentLoadRuntime(generated, option));
  GertModelDataFile so;
  ASSERT_NO_FATAL_FAILURE(CompileDualFixture(generated, option, so));
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_TRUE(runner.Open(so)) << runner.Error();
  std::array<LoadHost, 4U> host;
  LoadSymbols api(runner);
  std::array<GertModelHandle, 4U> handles{};
  const char *values[] = {"1", "0", "01", "true"};
  const ge::om2_test::ScopedEnvVar threads("MAX_RUNTIME_CORE_NUMBER", "3");
  for (size_t i = 0U; i < 4U; ++i) {
    const ge::om2_test::ScopedEnvVar streams("ENABLE_DYNAMIC_SHAPE_MULTI_STREAM", values[i]);
    GertModelDynamicLoadConfig dynamic;
    GertModelLoadConfig load;
    BindLoadHost(host[i], generated, dynamic, load);
    ASSERT_EQ(api.Load(load, handles[i]), ACL_SUCCESS);
    EXPECT_EQ(api.workers(handles[i]), i == 0U ? 0U : 3U);
    EXPECT_EQ(api.builds(), i);
  }
  const ge::om2_test::ScopedEnvVar changed("ENABLE_DYNAMIC_SHAPE_MULTI_STREAM", "1");
  for (size_t i = 0U; i < 4U; ++i) {
    GertModelRunConfig run;
    EXPECT_EQ(api.run(handles[i], &run, nullptr), ACL_SUCCESS);
    EXPECT_EQ(api.workers(handles[i]), i == 0U ? 0U : 3U);
    EXPECT_EQ(api.Unload(handles[i]), ACL_SUCCESS);
  }
  for (const char *invalid : {"abc", "257"}) {
    const ge::om2_test::ScopedEnvVar bad("MAX_RUNTIME_CORE_NUMBER", invalid);
    GertModelDynamicLoadConfig dynamic;
    GertModelLoadConfig load;
    BindLoadHost(host[0U], generated, dynamic, load);
    GertModelHandle handle;
    EXPECT_EQ(api.Load(load, handle), ACL_ERROR_INVALID_PARAM);
    EXPECT_EQ(handle, nullptr);
    EXPECT_EQ(api.builds(), 3U);
  }
}

TEST_F(ProgramBodyCodegenUT, LegacyGenerateKeepsLoadIndependentOfNewWorkerEnvironment) {
  const auto program = LifecycleProgram();
  auto option = DualOption("load_legacy_environment");
  option.reserved_thread_num = 1U;
  ProgramBodyCodegenResult generated;
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, option, generated), ge::SUCCESS);
  for (const size_t reserved : {size_t{0U}, size_t{3U}, size_t{256U}, size_t{257U}, SIZE_MAX}) {
    option.reserved_thread_num = reserved;
    ProgramBodyCodegenResult ignored;
    ASSERT_EQ(ProgramBodyCodegen().Generate(program, option, ignored), ge::SUCCESS);
    ASSERT_EQ(ignored.artifacts.size(), generated.artifacts.size());
    for (size_t i = 0U; i < ignored.artifacts.size(); ++i) {
      EXPECT_EQ(std::string(GertGetStr(ignored.artifacts[i].file_name)), GertGetStr(generated.artifacts[i].file_name));
      ASSERT_EQ(ignored.artifacts[i].data_size, generated.artifacts[i].data_size);
      EXPECT_EQ(std::memcmp(ignored.artifacts[i].data.get(), generated.artifacts[i].data.get(),
                            ignored.artifacts[i].data_size),
                0);
    }
  }
  EXPECT_EQ(OutputArtifactText(generated, "runtime/om2_dyn_runtime_internal.h").find("#define OM2_RUNTIME_PLAN_SET"),
            std::string::npos);
  GertModelDataFile so;
  ASSERT_NO_FATAL_FAILURE(CompileDualFixture(generated, option, so));
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_TRUE(runner.Open(so)) << runner.Error();
  std::array<uintptr_t, 10U> events{};
  GertModelDynamicLoadConfig dynamic;
  dynamic.rt_session = events.data();
  GertModelLoadConfig load;
  load.dynamic_config = &dynamic;
  const ge::om2_test::ScopedEnvVar invalid("MAX_RUNTIME_CORE_NUMBER", "not-an-integer");
  const ge::om2_test::ScopedEnvVar multistream("ENABLE_DYNAMIC_SHAPE_MULTI_STREAM", "1");
  ASSERT_EQ(runner.Load(load), ACL_SUCCESS);
  EXPECT_EQ(runner.Run(GertModelRunConfig{}), ACL_SUCCESS);
  EXPECT_EQ(runner.Unload(), ACL_SUCCESS);
  EXPECT_EQ(events[0U], 1U);
  EXPECT_EQ(events[1U], 1U);
  EXPECT_EQ(events[2U], 1U);
}

TEST_F(ProgramBodyCodegenUT, LoadCustomNamesDoNotMaskOrRequireBuiltinCapabilities) {
  for (const bool missing_required_builtin : {false, true}) {
    SCOPED_TRACE(missing_required_builtin);
    auto variants = LoadSelectionVariants();
    auto &kernel = missing_required_builtin ? variants.serial.main.kernels[0U] : variants.multithread->main.kernels[0U];
    kernel.is_custom_kernel = true;
    kernel.execution_node_name = missing_required_builtin ? "Om2LoadSerialMain" : "Om2LoadMtMain";
    kernel.kernel_type = missing_required_builtin ? "Om2LoadMtMain" : "FreeMemory";
    const auto option = DualOption(missing_required_builtin ? "custom_serial_builtin_guard" : "custom_builtin_type");
    ProgramVariantsCodegenResult generated;
    ASSERT_EQ(ProgramBodyCodegen().Generate(variants, option, generated), ge::SUCCESS);
    ASSERT_NO_FATAL_FAILURE(InstrumentLoadRuntime(generated, option, kernel.kernel_type.c_str()));
    GertModelDataFile so;
    ASSERT_NO_FATAL_FAILURE(CompileDualFixture(generated, option, so));
    ge::om2_test::GeneratedModelRunner runner;
    ASSERT_TRUE(runner.Open(so)) << runner.Error();
    LoadHost host;
    LoadSymbols api(runner);
    GertModelDynamicLoadConfig dynamic;
    GertModelLoadConfig load;
    BindLoadHost(host, generated, dynamic, load);
    const ge::om2_test::ScopedEnvVar threads("MAX_RUNTIME_CORE_NUMBER", "3");
    GertModelHandle handle;
    ASSERT_EQ(api.Load(load, handle), ACL_SUCCESS);
    EXPECT_EQ(api.workers(handle), missing_required_builtin ? 0U : 3U);
    EXPECT_EQ(host.events[missing_required_builtin ? 10U : 11U], 1U);
    const auto effective = runner.GetSymbol<bool (*)(GertModelHandle)>("Om2TestEffectiveFree");
    ASSERT_NE(effective, nullptr);
    EXPECT_FALSE(effective(handle));
    GertModelRunConfig run;
    EXPECT_EQ(api.run(handle, &run, nullptr), ACL_SUCCESS);
    EXPECT_EQ(host.events[1U], 1U);
    const auto lookups = runner.GetSymbol<uint64_t (*)(uint32_t)>("Om2TestFreeLookups");
    ASSERT_NE(lookups, nullptr);
    EXPECT_EQ(lookups(0U), 0U);
    EXPECT_EQ(api.Unload(handle), ACL_SUCCESS);
  }
}

#endif  // GE_TESTS_OM2_PROGRAM_BODY_LOAD_TESTS_H_
