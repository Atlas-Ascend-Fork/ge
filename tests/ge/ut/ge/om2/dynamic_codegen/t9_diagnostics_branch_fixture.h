/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef GE_OM2_TEST_T9_DIAGNOSTICS_BRANCH_FIXTURE_H_
#define GE_OM2_TEST_T9_DIAGNOSTICS_BRANCH_FIXTURE_H_

using T9AsmRoot = uintptr_t (*)(uint32_t, uint32_t, uint32_t, uint32_t);

const char *T9AsmProbeSource() {
  return R"ASM(
extern "C" OM2_EXPORT uintptr_t Om2T9AsmRoot(uint32_t mt, uint32_t debug, uint32_t kind, uint32_t i) {
  const auto *p = mt ? om2::kModelPlans.multithread : om2::kModelPlans.serial;
  if (p == nullptr) { return 0U; }
  if (kind == 0U) { return reinterpret_cast<uintptr_t>(debug ? p->debug_exec->main : p->exec.main); }
  if (kind == 1U) {
    const auto a = debug ? p->bindings->debug_direct_impls : p->bindings->direct_impls;
    return i < a.size ? reinterpret_cast<uintptr_t>(a[i].fn) : 0U;
  }
  const auto records = p->bindings->phase_impls[1U];
  const auto functions = debug ? p->bindings->debug_functions : p->bindings->normal_functions;
  return i < records.size && records[i].function < functions.size
             ? reinterpret_cast<uintptr_t>(functions[records[i].function]) : 0U;
}
)ASM";
}

void T9AddAsmProbe(ProgramVariantsCodegenResult &generated, const ProgramBodyCodegenOption &option) {
  for (auto &artifact : generated.artifacts) {
    std::string source(reinterpret_cast<const char *>(artifact.data.get()), artifact.data_size);
    if (std::string(GertGetStr(artifact.file_name)) == option.source_file_name) {
      ASSERT_NO_FATAL_FAILURE(T9Replace(source, " ::om2::t9_probe::Business(member);", ""));
    }
    if (std::string(GertGetStr(artifact.file_name)) == "runtime/om2_dyn_runtime.cc") {
      source += T9AsmProbeSource();
    }
    artifact.data = GertMakeFileData(source.data(), source.size());
    artifact.data_size = source.size();
  }
}

void T9CollectAsmTable(T9AsmRoot root, uint32_t debug, uint32_t mt, uint32_t kind, const Dl_info &info,
                       std::ostream &roots) {
  size_t count = 0U;
  for (uint32_t i = 0U; i < 100U; ++i) {
    const auto address = root(mt, debug, kind, i);
    if (address == 0U) {
      break;
    }
    Dl_info target{};
    ASSERT_NE(dladdr(reinterpret_cast<void *>(address), &target), 0);
    EXPECT_EQ(target.dli_fbase, info.dli_fbase);
    roots << (debug ? "debug" : "normal") << '\t' << (mt ? "mt" : "serial") << '\t' << kind << '\t' << i << '\t'
          << (address - reinterpret_cast<uintptr_t>(info.dli_fbase)) << '\n';
    ++count;
    if (kind == 0U) {
      break;
    }
  }
  EXPECT_EQ(count, kind == 0U ? 1U : (mt ? 3U : 1U));
}

void T9CollectAsmRoots(T9AsmRoot root, const Dl_info &info, std::ostream &roots) {
  roots << "mode\tview\tkind\tindex\toffset\n";
  for (uint32_t debug : {0U, 1U}) {
    for (uint32_t mt : {0U, 1U}) {
      for (uint32_t kind : {0U, mt ? 2U : 1U}) {
        ASSERT_NO_FATAL_FAILURE(T9CollectAsmTable(root, debug, mt, kind, info, roots));
      }
    }
  }
}

void T9WriteAsmRoots(const ProgramBodyCodegenOption &option, const std::string &roots) {
  const auto *dump = std::getenv("GE_OM2_DEBUG_DUMP_ROOT");
  if (dump != nullptr && *dump != '\0') {
    std::ofstream manifest(std::filesystem::path(dump) / option.model_name / "asm-roots.tsv");
    ASSERT_TRUE(manifest.is_open());
    manifest << roots;
    ASSERT_TRUE(manifest.good());
  }
}

TEST_F(ProgramBodyCodegenUT, T9OptimizedActualSoExposesSelectedNormalAndDebugAssemblyRoots) {
  GertRuntimeStub runtime;
  runtime.GetSlogStub().SetLevel(DLOG_ERROR);
  auto variants = T9FusedVariants();
  const auto option = DualOption("t9_clean_o2");
  ProgramVariantsCodegenResult generated;
  ASSERT_EQ(ProgramBodyCodegen().Generate(variants, option, generated), ge::SUCCESS);
  ASSERT_NO_FATAL_FAILURE(AddT9FusedHelper(generated, option));
  ASSERT_NO_FATAL_FAILURE(T9AddAsmProbe(generated, option));
  GertModelDataFile so;
  ASSERT_NO_FATAL_FAILURE(CompileDualFixture(generated, option, so, "", true));
  ASSERT_NO_FATAL_FAILURE(SaveT9CompiledInputs(generated, option, so));
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_TRUE(runner.Open(so)) << runner.Error();
  auto root = runner.GetSymbol<T9AsmRoot>("Om2T9AsmRoot");
  ASSERT_NE(root, nullptr);
  Dl_info info{};
  ASSERT_NE(dladdr(reinterpret_cast<void *>(root), &info), 0);
  std::ostringstream roots;
  ASSERT_NO_FATAL_FAILURE(T9CollectAsmRoots(root, info, roots));
  ASSERT_NO_FATAL_FAILURE(T9WriteAsmRoots(option, roots.str()));
  for (const auto n : {"1", "3"}) {
    const ge::om2_test::ScopedEnvVar workers("MAX_RUNTIME_CORE_NUMBER", n);
    T9FusedHost host;
    GertModelDynamicLoadConfig dynamic;
    dynamic.rt_session = &host;
    GertModelLoadConfig load;
    load.dynamic_config = &dynamic;
    ASSERT_EQ(runner.Load(load), ACL_SUCCESS);
    EXPECT_EQ(runner.Run(GertModelRunConfig{}), ACL_SUCCESS);
    EXPECT_EQ((std::array<uint64_t, 3U>{host.calls[0], host.calls[1], host.calls[2]}),
              (std::array<uint64_t, 3U>{1U, 1U, 1U}));
    EXPECT_EQ(runner.Unload(), ACL_SUCCESS);
  }
}

struct T9BranchHost {
  uint32_t value{1U};
  bool fail{false};
  uint32_t conditions{0U}, launches{0U}, after{0U};
  GertTensorData data;
};
uint32_t T9Condition(KernelContext *context) {
  auto &h = *context->GetInputValue<T9BranchHost *>(0U);
  ++h.conditions;
  if (h.fail) {
    return 654321U;
  }
  context->GetOutput(0U)->Set(reinterpret_cast<void *>(static_cast<uintptr_t>(h.value)), nullptr);
  context->GetOutput(1U)->Set(&h.data, nullptr);
  return ge::GRAPH_SUCCESS;
}
uint32_t T9Launch(KernelContext *context) {
  ++context->GetInputValue<T9BranchHost *>(0U)->launches;
  return ge::GRAPH_SUCCESS;
}
uint32_t T9After(KernelContext *context) {
  ++context->GetInputValue<T9BranchHost *>(0U)->after;
  return ge::GRAPH_SUCCESS;
}
REGISTER_KERNEL(Om2T9Condition).RunFunc(T9Condition);
REGISTER_KERNEL(Om2T9Launch).RunFunc(T9Launch).ConcurrentCriticalSectionKey(kKernelLaunch);
REGISTER_KERNEL(Om2T9After).RunFunc(T9After);
ProgramVariants T9BranchVariants(bool island) {
  auto p = program_body_fixture::RegistryBindingProgram(false);
  p.chains.push_back({2U, ChainSourceKind::kKernelOutput});
  p.chains.push_back({3U, ChainSourceKind::kKernelOutput});
  p.main.kernels.clear();
  const auto add = [&](const char *type, std::vector<KernelPortInfo> inputs, std::vector<KernelPortInfo> outputs) {
    KernelProgramInfo k;
    k.execution_node_name = std::string("t9_") + type;
    program_body_fixture::UseRegisteredKernel(k, type, std::move(inputs), std::move(outputs));
    k.output_policy = OutputCreatePolicy::kTemporary;
    p.main.kernels.push_back(std::move(k));
  };
  add("Om2T9Condition", {{0U, Om2ValueType::kVoidPtr}}, {{2U, Om2ValueType::kUInt32T}, {3U, Om2ValueType::kVoidPtr}});
  add("Om2T9Launch", {{0U, Om2ValueType::kVoidPtr}}, {});
  add("FreeMemory", {{3U, Om2ValueType::kVoidPtr}}, {});
  add("Om2T9After", {{0U, Om2ValueType::kVoidPtr}}, {});
  p.main.plan_type = ProgramPlanType::kStructuredTopological;
  p.main.regions.clear();
  p.main.regions.resize(4U);
  ProgramStep condition;
  condition.kernel_index = 0U;
  p.main.regions[1U].steps = {condition};
  ProgramStep launch;
  launch.kernel_index = 1U;
  ProgramStep free;
  free.kernel_index = 2U;
  p.main.regions[3U].steps = {launch, free};
  ProgramStep branch;
  branch.kind = ProgramStepKind::kIf;
  branch.condition_region_index = 1U;
  branch.if_info.condition_region_index = 1U;
  branch.if_info.selector_chain_index = 2U;
  branch.if_info.selector_value_type = Om2ValueType::kUInt32T;
  branch.if_info.branches = {{0U, 2U}, {1U, 3U}};
  branch.if_info.has_inner_data_control_edges = island;
  ProgramStep after;
  after.kernel_index = 3U;
  p.main.regions[0U].steps = {branch, after};
  p.main.kernel_dependencies = {{0U, 2U}, {1U, 2U}};
  p.main.restored_launch_free_edges = {{1U, 2U}};
  ProgramVariants result;
  result.serial = p;
  result.multithread = std::make_unique<ProgramInfo>(p);
  // Match the MT-only restoration pass: the shared serial view keeps ordinary Free.
  result.multithread->main.kernels[2U].kernel_type = "FreeMemoryHoldAddr";
  return result;
}
using T9ContextType = const char *(*)(GertModelHandle, uint32_t);

void T9CheckEmptyBranch(const std::vector<T9Symbols::Event> &events, bool island) {
  if (!island) {
    EXPECT_TRUE(std::any_of(events.begin(), events.end(), [](const auto &event) {
      return event.text.find("BranchDispatch [dispatch=0]") != std::string::npos;
    }));
    EXPECT_FALSE(std::any_of(events.begin(), events.end(), [](const auto &event) {
      return event.text.find("branch(dispatch=0, value=0)") != std::string::npos;
    }));
  }
}

void T9CheckBranchEvents(const std::vector<T9Symbols::Event> &events, const std::map<uint32_t, uint32_t> &owners,
                         std::map<uint32_t, uint64_t> &lane_tids, uint32_t round, uint32_t value, bool success) {
  size_t branches = 0U;
  for (const auto &event : events) {
    if (event.text.find("[BranchTrace]") != std::string::npos) {
      ++branches;
      EXPECT_NE(event.text.find("round=" + std::to_string(round)), std::string::npos);
      EXPECT_NE(event.text.find("branch_region=" + std::to_string(value == 0U ? 2U : 3U)), std::string::npos);
    }
    if (event.level == DLOG_DEBUG) {
      EXPECT_NE(event.tid, static_cast<uint64_t>(::syscall(SYS_gettid)));
      std::smatch index;
      if (std::regex_search(event.text, index, std::regex("\\[index=([0-9]+)\\]"))) {
        const auto owner = owners.find(std::stoul(index[1U]));
        if (owner != owners.end()) {
          lane_tids.emplace(owner->second, event.tid);
          EXPECT_EQ(event.tid, lane_tids.at(owner->second));
        }
      }
    }
  }
  EXPECT_EQ(branches, success ? 1U : 0U);
  std::set<uint64_t> tids;
  for (const auto &lane : lane_tids) {
    EXPECT_TRUE(tids.insert(lane.second).second);
  }
}

void T9RunBranchRounds(LoadSymbols &api, T9Symbols &diagnostics, GertModelHandle handle, T9BranchHost &host,
                       const std::map<uint32_t, uint32_t> &owners) {
  std::map<uint32_t, uint64_t> lane_tids;
  uint32_t round = 0U;
  for (const auto value : {0U, 1U, 7U, 1U}) {
    diagnostics.reset();
    host.value = value;
    host.fail = round == 3U;
    const auto previous_conditions = host.conditions;
    const auto previous_launches = host.launches;
    const auto previous_after = host.after;
    GertModelRunConfig run;
    const auto status = api.run(handle, &run, nullptr);
    ++round;
    EXPECT_EQ(host.conditions, previous_conditions + 1U);
    const bool success = value < 2U && !host.fail;
    EXPECT_EQ(status == ACL_SUCCESS, success);
    EXPECT_EQ(host.launches, previous_launches + (success && value == 1U ? 1U : 0U));
    EXPECT_EQ(host.after, previous_after + (success ? 1U : 0U));
    ASSERT_NO_FATAL_FAILURE(T9CheckBranchEvents(diagnostics.Events(), owners, lane_tids, round, value, success));
    EXPECT_EQ(diagnostics.count(kT9InfoQuery), 0U);
    EXPECT_EQ(diagnostics.count(kT9DebugQuery), 0U);
  }
}

void T9CheckBranchLoad(LoadSymbols &api, T9Symbols &diagnostics, GertRuntimeStub &runtime,
                       const ProgramVariants &variants, T9ContextType effective, T9ContextType original, size_t n,
                       bool island) {
  const ge::om2_test::ScopedEnvVar workers("MAX_RUNTIME_CORE_NUMBER", std::to_string(n).c_str());
  runtime.GetSlogStub().SetLevel(DLOG_DEBUG);
  diagnostics.reset();
  T9BranchHost host;
  GertModelDynamicLoadConfig dynamic;
  dynamic.rt_session = &host;
  GertModelLoadConfig load;
  load.dynamic_config = &dynamic;
  GertModelHandle handle = nullptr;
  ASSERT_EQ(api.Load(load, handle), ACL_SUCCESS);
  EXPECT_STREQ(original(handle, 2U), "FreeMemoryHoldAddr");
  EXPECT_STREQ(effective(handle, 2U), "FreeMemoryHoldAddr");
  EXPECT_EQ(variants.serial.main.kernels[2U].kernel_type, "FreeMemory");
  const auto events = diagnostics.Events();
  const auto owners = T9CheckTaskAssignments(diagnostics, n);
  ASSERT_NO_FATAL_FAILURE(T9CheckTaskProgress(diagnostics, variants.multithread->main, n));
  std::set<uint32_t> keys;
  for (const auto &owner : owners) {
    keys.insert(owner.first);
  }
  EXPECT_EQ(keys, (island ? std::set<uint32_t>{3U} : std::set<uint32_t>{1U, 2U, 3U}));
  if (island) {
    EXPECT_TRUE(std::any_of(events.begin(), events.end(), [](const auto &event) {
      return event.text.find("Island [root_step=0]") != std::string::npos;
    }));
  }
  ASSERT_NO_FATAL_FAILURE(T9CheckEmptyBranch(events, island));
  ASSERT_NO_FATAL_FAILURE(T9RunBranchRounds(api, diagnostics, handle, host, owners));
  EXPECT_EQ(api.Unload(handle), ACL_SUCCESS);
}

TEST_F(ProgramBodyCodegenUT, T9BranchAndIslandTraceActualLanesEffectiveTypesAndSingleSelector) {
  GertRuntimeStub runtime;
  for (const bool island : {false, true}) {
    auto variants = T9BranchVariants(island);
    const auto option = DualOption(island ? "t9_island" : "t9_branch");
    ProgramVariantsCodegenResult generated;
    GertModelDataFile so;
    ASSERT_NO_FATAL_FAILURE(CompileT9Observed(variants, option, generated, so));
    ge::om2_test::GeneratedModelRunner runner;
    ASSERT_TRUE(runner.Open(so)) << runner.Error();
    LoadSymbols api(runner);
    T9Symbols diagnostics(runner);
    ASSERT_TRUE(diagnostics.Valid());
    const auto effective = runner.GetSymbol<T9ContextType>("Om2TestContextType");
    const auto original = runner.GetSymbol<T9ContextType>("Om2TestDefinitionType");
    ASSERT_NE(effective, nullptr);
    ASSERT_NE(original, nullptr);
    for (const auto n : {2U, 3U}) {
      ASSERT_NO_FATAL_FAILURE(T9CheckBranchLoad(api, diagnostics, runtime, variants, effective, original, n, island));
    }
  }
}

#endif
