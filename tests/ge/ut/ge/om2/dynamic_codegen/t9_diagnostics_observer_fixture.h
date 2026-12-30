/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef GE_OM2_TEST_T9_DIAGNOSTICS_OBSERVER_FIXTURE_H_
#define GE_OM2_TEST_T9_DIAGNOSTICS_OBSERVER_FIXTURE_H_

// Included inside program_body_codegen_unittest.cc's test namespace.
enum T9Counter : uint32_t {
  kT9InfoQuery = 0U,
  kT9DebugQuery = 1U,
  kT9Describe = 2U,
  kT9Format = 3U,
  kT9Tid = 5U,
  kT9InfoRecord = 6U,
  kT9DebugRecord = 7U,
  kT9InstanceId = 9U,
  kT9PoolRun = 10U,
  kT9PoolStream = 11U
};

void T9Replace(std::string &source, const std::string &from, const std::string &to) {
  const auto where = source.find(from);
  ASSERT_NE(where, std::string::npos) << from;
  source.replace(where, from.size(), to);
}

const char *T9ProbeDeclarations() {
  return R"T9(
#ifndef OM2_T9_OBSERVER_DECLARED
#define OM2_T9_OBSERVER_DECLARED
#include <cstddef>
#include <cstdint>
namespace om2 { namespace t9_probe {
__attribute__((visibility("hidden"))) void Hit(size_t);
__attribute__((visibility("hidden"))) void ObserveStream(void *);
__attribute__((visibility("hidden"))) void Record(int32_t, int32_t, const char *, ...);
__attribute__((visibility("hidden"))) void Business(uint32_t);
} }
#endif
)T9";
}

const char *T9RuntimeObserverSource() {
  return R"T9(
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <string>
#include <vector>
namespace om2 { namespace t9_probe {
struct Event { std::string text; uint64_t tid; int32_t level; };
__attribute__((visibility("hidden"))) std::atomic<uint64_t> counts[16]{};
__attribute__((visibility("hidden"))) std::mutex event_mutex;
__attribute__((visibility("hidden"))) std::vector<Event> events;
void Hit(size_t slot) { if (slot < 16U) { counts[slot].fetch_add(1U, std::memory_order_relaxed); } }
void ObserveStream(void *stream) {
  Hit(10U); counts[11U].store(reinterpret_cast<uintptr_t>(stream), std::memory_order_relaxed);
}
void Record(int32_t module, int32_t level, const char *format, ...) {
  char text[4096]; va_list args; va_start(args, format);
  const auto size = std::vsnprintf(text, sizeof(text), format, args); va_end(args);
  if (size < 0) { return; }
  Hit(level == DLOG_DEBUG ? 7U : 6U);
  std::lock_guard<std::mutex> lock(event_mutex);
  events.push_back({text, static_cast<uint64_t>(::syscall(SYS_gettid)), level});
  DlogRecord(module, level, "%s", text);
}
void Business(uint32_t member) {
  std::lock_guard<std::mutex> lock(event_mutex);
  events.push_back({"BUSINESS " + std::to_string(member), static_cast<uint64_t>(::syscall(SYS_gettid)), -1});
}
} }
)T9";
}

const char *T9RuntimeEventsSource() {
  return R"T9(extern "C" OM2_EXPORT void Om2T9Reset() {
  for (auto &count : om2::t9_probe::counts) { count.store(0U, std::memory_order_relaxed); }
  std::lock_guard<std::mutex> lock(om2::t9_probe::event_mutex); om2::t9_probe::events.clear();
}
extern "C" OM2_EXPORT uint64_t Om2T9Count(uint32_t index) {
  return index < 16U ? om2::t9_probe::counts[index].load(std::memory_order_relaxed) : 0U;
}
extern "C" OM2_EXPORT size_t Om2T9EventCount() {
  std::lock_guard<std::mutex> lock(om2::t9_probe::event_mutex); return om2::t9_probe::events.size();
}
extern "C" OM2_EXPORT int32_t Om2T9Event(size_t index, char *text, size_t capacity, uint64_t *tid, int32_t *level) {
  std::lock_guard<std::mutex> lock(om2::t9_probe::event_mutex);
  if (index >= om2::t9_probe::events.size() || capacity == 0U) { return -1; }
  const auto &event = om2::t9_probe::events[index];
  std::snprintf(text, capacity, "%s", event.text.c_str()); *tid = event.tid; *level = event.level; return 0;
}
)T9";
}

const char *T9RuntimeMetadataSource() {
  return R"T9(extern "C" OM2_EXPORT uint64_t Om2T9Meta(GertModelHandle handle, uint32_t field) {
  const auto &r = om2::AsRuntime(*static_cast<om2::Runtime *>(handle));
  switch (field) {
    case 0U: return r.exec_ops_ == r.plan_.debug_exec;
    case 1U: return reinterpret_cast<uintptr_t>(&r.plan_);
    case 2U: return r.log_instance_id;
    case 3U: return static_cast<uint32_t>(r.load_selection_.reason);
    case 4U: return r.load_selection_.worker_count;
    case 5U: return reinterpret_cast<uintptr_t>(r.stream_notify_resources_.LoadStream());
    case 6U: return r.log_model_id;
    default: return 0U;
  }
}
extern "C" OM2_EXPORT uintptr_t Om2T9PlanSlot(uint32_t slot) {
  const auto &p = om2::kModelPlan;
  switch (slot) {
    case 0U: return reinterpret_cast<uintptr_t>(p.model);
    case 1U: return reinterpret_cast<uintptr_t>(p.exec.main);
    case 2U: return reinterpret_cast<uintptr_t>(p.debug_exec);
    case 3U: return reinterpret_cast<uintptr_t>(p.bindings);
    default: return 0U;
  }
}
)T9";
}

std::string T9RuntimeProbeImplementation() {
  return std::string(T9RuntimeObserverSource()) + T9RuntimeEventsSource() + T9RuntimeMetadataSource();
}

void T9InstrumentCommon(std::string &source) {
  ASSERT_NO_FATAL_FAILURE(T9Replace(source, "static inline uint64_t Om2GetTid() {",
                                    "static inline uint64_t Om2GetTid() {\n  ::om2::t9_probe::Hit(5U);"));
  ASSERT_NO_FATAL_FAILURE(T9Replace(source, "static inline bool Om2IsLogEnable(int32_t level) {",
                                    "static inline bool Om2IsLogEnable(int32_t level) {\n"
                                    "  if (level == DLOG_INFO) { ::om2::t9_probe::Hit(0U); }\n"
                                    "  if (level == DLOG_DEBUG) { ::om2::t9_probe::Hit(1U); }"));
  size_t position = 0U;
  while ((position = source.find("DlogRecord(OM2_MODULE_NAME", position)) != std::string::npos) {
    source.replace(position, std::strlen("DlogRecord"), "::om2::t9_probe::Record");
    position += std::strlen("::om2::t9_probe::Record");
  }
}

void T9InstrumentDiag(std::string &source) {
  const std::string point = "  std::string TaskName(const multithread::ScheduleRow &row) const {";
  ASSERT_NO_FATAL_FAILURE(T9Replace(source, point, point + "\n    ::om2::t9_probe::Hit(3U);"));
}

void T9InstrumentPool(std::string &source) {
  const std::string point = "    if (handle_ == nullptr) {\n      return UINT32_MAX;\n    }";
  ASSERT_NO_FATAL_FAILURE(T9Replace(source, point, point + "\n    ::om2::t9_probe::ObserveStream(stream);"));
}

void T9InstrumentSource(const std::string &name, std::string &source, bool &changed) {
  changed = true;
  if (name == "runtime/om2_dyn_common.h") {
    ASSERT_NO_FATAL_FAILURE(T9InstrumentCommon(source));
  } else if (name == "runtime/om2_dyn_program_body_base.h") {
    ASSERT_NO_FATAL_FAILURE(T9Replace(source, "  void DescribeLoad(const LoadSelection &choice) const {",
                                      "  void DescribeLoad(const LoadSelection &choice) const {\n"
                                      "    ::om2::t9_probe::Hit(2U);"));
  } else if (name == "runtime/multithread/om2_dyn_program_body_mt.h") {
    ASSERT_NO_FATAL_FAILURE(T9Replace(source, "  void DescribeLoad(const LoadSelection &choice) {",
                                      "  void DescribeLoad(const LoadSelection &choice) {\n"
                                      "    ::om2::t9_probe::Hit(2U);"));
  } else if (name == "runtime/multithread/om2_dyn_load.cc") {
    ASSERT_NO_FATAL_FAILURE(T9InstrumentDiag(source));
  } else if (name == "runtime/multithread/om2_dyn_worker_pool.h") {
    ASSERT_NO_FATAL_FAILURE(T9InstrumentPool(source));
  } else if (name == "runtime/om2_dyn_runtime.cc") {
    ASSERT_NO_FATAL_FAILURE(T9Replace(source, "    log_instance_id = next_instance.fetch_add(",
                                      "    ::om2::t9_probe::Hit(9U);\n    log_instance_id = next_instance.fetch_add("));
    source += T9RuntimeProbeImplementation();
  } else {
    changed = false;
  }
}

void T9StoreInstrumentedSource(GertModelDataFile &artifact, const ProgramBodyCodegenOption &option,
                               const std::string &name, const std::string &body) {
  const std::string source = std::string(T9ProbeDeclarations()) + body;
  artifact.data = GertMakeFileData(source.data(), source.size());
  artifact.data_size = source.size();
  const auto *root = std::getenv("GE_OM2_DEBUG_DUMP_ROOT");
  if (root != nullptr && *root != '\0') {
    const auto path = std::filesystem::path(root) / option.model_name / ("probe-" + name);
    std::filesystem::create_directories(path.parent_path());
    std::ofstream output(path);
    ASSERT_TRUE(output.is_open());
    output << source;
  }
}

void InstrumentT9Diagnostics(ProgramVariantsCodegenResult &generated, const ProgramBodyCodegenOption &option) {
  for (auto &artifact : generated.artifacts) {
    const std::string name = GertGetStr(artifact.file_name);
    std::string source(reinterpret_cast<const char *>(artifact.data.get()), artifact.data_size);
    bool changed = false;
    ASSERT_NO_FATAL_FAILURE(T9InstrumentSource(name, source, changed));
    if (changed) {
      ASSERT_NO_FATAL_FAILURE(T9StoreInstrumentedSource(artifact, option, name, source));
    }
  }
}

struct T9Symbols {
  explicit T9Symbols(ge::om2_test::GeneratedModelRunner &runner)
      : reset(runner.GetSymbol<void (*)()>("Om2T9Reset")),
        count(runner.GetSymbol<uint64_t (*)(uint32_t)>("Om2T9Count")),
        meta(runner.GetSymbol<uint64_t (*)(GertModelHandle, uint32_t)>("Om2T9Meta")),
        plan(runner.GetSymbol<uintptr_t (*)(uint32_t)>("Om2T9PlanSlot")),
        size(runner.GetSymbol<size_t (*)()>("Om2T9EventCount")),
        event(runner.GetSymbol<int32_t (*)(size_t, char *, size_t, uint64_t *, int32_t *)>("Om2T9Event")) {}
  bool Valid() const {
    return reset && count && meta && plan && size && event;
  }
  struct Event {
    std::string text;
    uint64_t tid;
    int32_t level;
  };
  std::vector<Event> Events() const {
    std::vector<Event> records;
    for (size_t i = 0U; i < size(); ++i) {
      std::array<char, 4096U> text{};
      uint64_t tid = 0U;
      int32_t level = -1;
      if (event(i, text.data(), text.size(), &tid, &level) != 0) {
        ADD_FAILURE();
        break;
      }
      records.push_back({text.data(), tid, level});
    }
    return records;
  }
  std::array<uintptr_t, 4U> Plan() const {
    return {plan(0U), plan(1U), plan(2U), plan(3U)};
  }
  void (*reset)();
  uint64_t (*count)(uint32_t);
  uint64_t (*meta)(GertModelHandle, uint32_t);
  uintptr_t (*plan)(uint32_t);
  size_t (*size)();
  int32_t (*event)(size_t, char *, size_t, uint64_t *, int32_t *);
};

class T9MemberBuilder final : public KernelCodeBuilder {
 public:
  explicit T9MemberBuilder(uint32_t member) : member_(member) {}
  ge::graphStatus Collect(const KernelCollectContext &, KernelProgramInfo &) override {
    return ge::GRAPH_PARAM_INVALID;
  }
  ge::graphStatus DescribeKernel(CodegenKernelDesc &description) const override {
    description.helper = "Om2T9Member";
    description.chains = {0U};
    description.const_args = {member_};
    description.return_policy = KernelReturnPolicy::kNormalize;
    description.fusable = true;
    return ge::GRAPH_SUCCESS;
  }

 private:
  uint32_t member_;
};
struct T9FusedHost {
  uint64_t calls[3]{};
  uint64_t fail{UINT64_MAX};
};
ProgramVariants T9FusedVariants() {
  ProgramVariants variants;
  variants.serial = program_body_fixture::RegistryBindingProgram(false);
  variants.serial.main.kernels.clear();
  variants.serial.main.regions[0U].steps.clear();
  for (uint32_t i = 0U; i < 3U; ++i) {
    KernelProgramInfo kernel;
    kernel.kernel_type = "T9Member";
    kernel.execution_node_name = "t9_member_" + std::to_string(i);
    kernel.impl_type = KernelImplType::kCodegenImpl;
    kernel.output_policy = OutputCreatePolicy::kTemporary;
    kernel.inputs = {{0U, Om2ValueType::kVoidPtr}};
    kernel.code_builder = std::make_shared<T9MemberBuilder>(i);
    variants.serial.main.kernels.push_back(std::move(kernel));
    ProgramStep step;
    step.kernel_index = i;
    variants.serial.main.regions[0U].steps.push_back(step);
    if (i != 0U) {
      variants.serial.main.kernel_dependencies.push_back({i - 1U, i});
    }
  }
  EXPECT_EQ(ProgramOptimizer(ProgramOptimizeOption{ProgramOptimizeMode::kSerial}).Run(variants.serial), ge::SUCCESS);
  EXPECT_EQ(variants.serial.serial_fused_groups.size(), 1U);
  variants.multithread = std::make_unique<ProgramInfo>(variants.serial);
  variants.multithread->has_serial_fused_groups = false;
  variants.multithread->serial_fused_groups.clear();
  return variants;
}
void AddT9FusedHelper(ProgramVariantsCodegenResult &generated, const ProgramBodyCodegenOption &option) {
  for (auto &artifact : generated.artifacts) {
    if (std::string(GertGetStr(artifact.file_name)) != option.source_file_name) {
      continue;
    }
    std::string source(reinterpret_cast<const char *>(artifact.data.get()), artifact.data_size);
    ASSERT_NE(source.find("Exec_Fused3_"), std::string::npos);
    ASSERT_NE(source.find("std::array<DirectImplDef, 1U> kMainDirectImpls"), std::string::npos);
    const auto where = source.find("namespace om2 {");
    ASSERT_NE(where, std::string::npos);
    source.insert(where + std::strlen("namespace om2 {"), R"T9(
struct T9FusedHost { uint64_t calls[3]; uint64_t fail; };
static ge::graphStatus Om2T9Member(gert::Chain &chain, uint32_t member) {
  auto *host = chain.GetValue<T9FusedHost *>();
  ++host->calls[member]; ::om2::t9_probe::Business(member);
  return host->fail == member ? static_cast<ge::graphStatus>(543210U) : ge::GRAPH_SUCCESS;
}
)T9");
    source = std::string(T9ProbeDeclarations()) + source;
    artifact.data = GertMakeFileData(source.data(), source.size());
    artifact.data_size = source.size();
  }
}

void SaveT9CompiledInputs(const ProgramVariantsCodegenResult &, const ProgramBodyCodegenOption &,
                          const GertModelDataFile &);

void T9RunInterleavedInstances(LoadSymbols &api, T9Symbols &diagnostics, GertRuntimeStub &runtime, GertModelHandle ha,
                               GertModelHandle hb, const std::array<uintptr_t, 4U> &original_plan) {
  for (size_t repeat = 0U; repeat < 2U; ++repeat) {
    diagnostics.reset();
    runtime.GetSlogStub().SetLevel(DLOG_ERROR);
    GertModelRunConfig run;
    EXPECT_EQ(api.run(ha, &run, nullptr), ACL_SUCCESS);
    EXPECT_EQ(diagnostics.count(kT9DebugRecord), 6U);
    EXPECT_EQ(diagnostics.count(kT9InfoQuery), 0U);
    EXPECT_EQ(diagnostics.count(kT9DebugQuery), 0U);
    diagnostics.reset();
    runtime.GetSlogStub().SetLevel(DLOG_DEBUG);
    EXPECT_EQ(api.run(hb, &run, nullptr), ACL_SUCCESS);
    EXPECT_EQ(diagnostics.count(kT9DebugRecord), 0U);
    EXPECT_EQ(diagnostics.count(kT9Tid), 0U);
    EXPECT_EQ(diagnostics.count(kT9InfoQuery), 0U);
    EXPECT_EQ(diagnostics.count(kT9DebugQuery), 0U);
    EXPECT_EQ(diagnostics.Plan(), original_plan);
  }
}

void CompileT9Observed(ProgramVariants &variants, const ProgramBodyCodegenOption &option,
                       ProgramVariantsCodegenResult &generated, GertModelDataFile &so, bool fused);

void T9LoadInterleavedInstances(LoadSymbols &api, T9Symbols &diagnostics, GertRuntimeStub &runtime,
                                GertModelLoadConfig &la, GertModelLoadConfig &lb, GertModelHandle &ha,
                                GertModelHandle &hb) {
  ASSERT_EQ(api.Load(la, ha), ACL_SUCCESS);
  EXPECT_EQ(diagnostics.meta(ha, 0U), 1U);
  EXPECT_NE(diagnostics.meta(ha, 2U), 0U);
  EXPECT_EQ(diagnostics.meta(ha, 6U), 901U);
  diagnostics.reset();
  runtime.GetSlogStub().SetLevel(DLOG_ERROR);
  ASSERT_EQ(api.Load(lb, hb), ACL_SUCCESS);
  EXPECT_EQ(diagnostics.meta(hb, 0U), 0U);
  EXPECT_EQ(diagnostics.meta(hb, 2U), 0U);
  EXPECT_EQ(diagnostics.count(kT9InfoQuery), 1U);
  EXPECT_EQ(diagnostics.count(kT9DebugQuery), 1U);
  for (auto counter : {kT9Describe, kT9Format, kT9Tid, kT9InfoRecord, kT9DebugRecord, kT9InstanceId}) {
    EXPECT_EQ(diagnostics.count(counter), 0U) << counter;
  }
}

TEST_F(ProgramBodyCodegenUT, T9LoadSamplesFlagsAndFreezesOpsForInterleavedInstances) {
  GertRuntimeStub runtime;
  const ge::om2_test::ScopedEnvVar threads("MAX_RUNTIME_CORE_NUMBER", "1");
  auto variants = T9FusedVariants();
  const auto option = DualOption("t9_two_instances");
  ProgramVariantsCodegenResult generated;
  GertModelDataFile so;
  ASSERT_NO_FATAL_FAILURE(CompileT9Observed(variants, option, generated, so, true));
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_TRUE(runner.Open(so)) << runner.Error();
  LoadSymbols api(runner);
  T9Symbols diagnostics(runner);
  ASSERT_TRUE(diagnostics.Valid());
  const auto original_plan = diagnostics.Plan();
  T9FusedHost a, b;
  GertModelDynamicLoadConfig da, db;
  GertModelLoadConfig la, lb;
  da.rt_session = &a;
  db.rt_session = &b;
  la.dynamic_config = &da;
  lb.dynamic_config = &db;
  la.model_id = 901U;
  lb.model_id = 902U;
  runtime.GetSlogStub().SetLevel(DLOG_DEBUG);
  GertModelHandle ha = nullptr, hb = nullptr;
  ASSERT_NO_FATAL_FAILURE(T9LoadInterleavedInstances(api, diagnostics, runtime, la, lb, ha, hb));
  ASSERT_NO_FATAL_FAILURE(T9RunInterleavedInstances(api, diagnostics, runtime, ha, hb, original_plan));
  for (uint32_t i = 0U; i < 3U; ++i) {
    EXPECT_EQ(a.calls[i], 2U);
    EXPECT_EQ(b.calls[i], 2U);
  }
  diagnostics.reset();
  EXPECT_EQ(api.Unload(hb), ACL_SUCCESS);
  EXPECT_EQ(api.Unload(ha), ACL_SUCCESS);
  EXPECT_EQ(diagnostics.count(kT9InfoQuery), 0U);
  EXPECT_EQ(diagnostics.count(kT9DebugQuery), 0U);
  EXPECT_EQ(diagnostics.Plan(), original_plan);
}

#endif
