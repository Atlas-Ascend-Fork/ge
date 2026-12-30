/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "common/om2/dynamic_codegen/program_source_emitter.h"
#include "om2_dynamic_asset_metadata.h"
#include "common/om2/dynamic_codegen/plan_emitter.h"
#include "common/om2/dynamic_codegen/exec_emitter.h"
#include "common/om2/dynamic_codegen/info_collect/exec_const_packer.h"

#include <algorithm>
#include <array>
#include <set>
#include <sstream>
#include <unordered_map>
#include <utility>
#include "common/checker.h"

namespace ge {
std::string_view GetOm2ModelApiHeader();
std::string_view GetOm2ModelApiUtilsHeader();
std::string_view GetOm2KernelBinHeader();
std::string_view GetOm2HostResourceHeader();
}  // namespace ge

namespace gert {
namespace om2 {
namespace codegen_detail {
namespace {
struct ExecutableBindings {
  RuntimeBindingSources runtime;
  std::vector<uint32_t> model_input_chains;
  std::vector<uint32_t> model_output_chains;
  bool has_ge_kernel_bins = false;
};

struct ExecutableSourceParts {
  explicit ExecutableSourceParts(SharedPlanData &shared) : arrays(shared) {}
  PlanArrays &arrays;
  DirectMainRuns direct_runs;
  std::string custom_const_chain_ref;
  std::string main_kernel_calls;
  std::string output_view;
  std::string output_table;
  bool calibrate_tensor_padding = false;
};

using OrderedChains = std::vector<std::pair<int64_t, uint32_t>>;

struct BindingBucket {
  ChainBindingKind kind;
  ChainBindingPhase phase;
  std::vector<uint32_t> &destination;
  OrderedChains ordered;
};

void PublishBindingChains(OrderedChains &ordered, std::vector<uint32_t> &destination) {
  std::sort(ordered.begin(), ordered.end());
  destination.reserve(ordered.size());
  for (const auto &item : ordered) {
    destination.push_back(item.second);
  }
}

bool ValidateModelIoBindings(const DynamicProgramModel &program_model, const OrderedChains &inputs,
                             const OrderedChains &outputs) {
  if (outputs.size() != program_model.structured_resources.model_desc.outputs.size()) {
    std::ostringstream output_chain_debug;
    for (const auto &item : outputs) {
      output_chain_debug << " [" << item.first << ":" << item.second << "]";
    }
    GELOGE(ge::GRAPH_FAILED, "[OM2][ProgramBody] model output chains:%s", output_chain_debug.str().c_str());
  }
  if (inputs.size() != program_model.structured_resources.model_desc.inputs.size() ||
      outputs.size() != program_model.structured_resources.model_desc.outputs.size()) {
    GELOGE(ge::GRAPH_FAILED, "[OM2][ProgramBody] model I/O chain count mismatch: inputs %zu/%zu outputs %zu/%zu",
           inputs.size(), program_model.structured_resources.model_desc.inputs.size(), outputs.size(),
           program_model.structured_resources.model_desc.outputs.size());
    return false;
  }
  for (const auto *ordered : {&inputs, &outputs}) {
    for (size_t index = 0U; index < ordered->size(); ++index) {
      if ((*ordered)[index].first != static_cast<int64_t>(index)) {
        GELOGE(ge::GRAPH_FAILED, "[OM2][ProgramBody] model I/O chain source indices are not contiguous");
        return false;
      }
    }
  }
  return true;
}

bool CollectExecutableBindings(const DynamicProgramModel &program_model, ExecutableBindings &bindings) {
  auto &runtime = bindings.runtime;
  BindingBucket buckets[] = {
      {ChainBindingKind::kStream, ChainBindingPhase::kLoad, runtime.stream_chains, {}},
      {ChainBindingKind::kExternalAllocator, ChainBindingPhase::kLoad, runtime.external_allocator_chains, {}},
      {ChainBindingKind::kModelDesc, ChainBindingPhase::kLoad, runtime.model_desc_chains, {}},
      {ChainBindingKind::kSpaceRegistry, ChainBindingPhase::kLoad, runtime.space_registry_chains, {}},
      {ChainBindingKind::kCustomOpRegistry, ChainBindingPhase::kLoad, runtime.custom_op_registry_chains, {}},
      {ChainBindingKind::kOuterWeightMem, ChainBindingPhase::kLoad, runtime.outer_weight_mem_chains, {}},
      {ChainBindingKind::kRtSession, ChainBindingPhase::kLoad, runtime.rt_session_chains, {}},
      {ChainBindingKind::kNotifies, ChainBindingPhase::kRun, runtime.notify_chains, {}},
      {ChainBindingKind::kRuntimeEvents, ChainBindingPhase::kRun, runtime.event_chains, {}}};
  OrderedChains inputs;
  OrderedChains outputs;
  for (const auto &chain : program_model.chains) {
    if (chain.source_kind == ChainSourceKind::kModelInput) {
      inputs.emplace_back(chain.source_index, chain.index);
    } else if (chain.source_kind == ChainSourceKind::kModelOutput) {
      outputs.emplace_back(chain.source_index, chain.index);
    } else if (chain.source_kind == ChainSourceKind::kSessionId) {
      runtime.session_id_chains.push_back(chain.index);
    }
    if (chain.binding_phase == ChainBindingPhase::kNone) {
      continue;
    }
    for (auto &bucket : buckets) {
      if (chain.binding_kind == bucket.kind && chain.binding_phase == bucket.phase) {
        bucket.ordered.emplace_back(chain.source_index, chain.index);
        break;
      }
    }
    if (chain.binding_phase == ChainBindingPhase::kLoad &&
        (chain.binding_kind == ChainBindingKind::kBinary || chain.binding_kind == ChainBindingKind::kGeKernelBinary)) {
      const bool ge_kernel_bin = chain.binding_kind == ChainBindingKind::kGeKernelBinary;
      runtime.binary_bindings.push_back({chain.index, chain.resource_key, ge_kernel_bin});
      bindings.has_ge_kernel_bins = bindings.has_ge_kernel_bins || ge_kernel_bin;
    }
  }
  if (CollectHostTensorBindings(program_model, runtime.host_tensor_bindings) != ge::GRAPH_SUCCESS) {
    return false;
  }
  for (auto &bucket : buckets) {
    PublishBindingChains(bucket.ordered, bucket.destination);
  }
  PublishBindingChains(inputs, bindings.model_input_chains);
  PublishBindingChains(outputs, bindings.model_output_chains);
  return ValidateModelIoBindings(program_model, inputs, outputs);
}

bool PrepareSourceRequirements(const DynamicProgramModel &program_model, const ExecutableBindings &bindings,
                               RuntimeSourceRequirements &requirements, ExecutableSourceParts &parts) {
  if (bindings.has_ge_kernel_bins) {
    requirements.AddKernelBins();
  }
  for (const auto *kernels : {&program_model.init, &program_model.main, &program_model.deinit}) {
    for (const auto &kernel : *kernels) {
      if (kernel.output_policy == OutputCreatePolicy::kCodegenImpl &&
          !requirements.Add(kernel.output_init.initializer->requirements)) {
        return false;
      }
      if (kernel.impl_type == KernelImplType::kCodegenImpl && !requirements.Add(kernel.description.requirements)) {
        return false;
      }
    }
  }
  parts.custom_const_chain_ref = EmitCustomConstChainRef(program_model, parts.arrays, requirements);
  if (!program_model.custom_const_chains.empty() && parts.custom_const_chain_ref.empty()) {
    GELOGE(ge::GRAPH_FAILED, "[OM2][ProgramBody] failed to emit %zu Const chain references",
           program_model.custom_const_chains.size());
    return false;
  }

  return true;
}

bool NeedsTensorPadding(const DynamicProgramModel &model) {
  for (const auto *phase : {&model.init, &model.main, &model.deinit}) {
    for (const auto &kernel : *phase) {
      if (kernel.impl_type == KernelImplType::kCodegenImpl && kernel.description.needs_padding) {
        return true;
      }
    }
  }
  return false;
}

std::string EmitRunSetup(const ProgramBodyCodegenOption &option) {
  std::ostringstream defines;
  if (option.set_deterministic_level) {
    defines << "#define OM2_RUNTIME_DETERMINISTIC_LEVEL " << option.deterministic_level << "LL\n";
  }
  if (option.stream_cube_cores > 0) {
    defines << "#define OM2_RUNTIME_CUBE_CORES " << option.stream_cube_cores << "U\n";
  }
  if (option.stream_vector_cores > 0) {
    defines << "#define OM2_RUNTIME_VECTOR_CORES " << option.stream_vector_cores << "U\n";
  }
  return defines.str();
}

void EmitModelPreamble(const GeneratedProgramSources &sources, std::ostringstream &source) {
  source << EmitModelIncludes(sources) << sources.Includes(SourceIncludeStage::kModelKernel)
         << sources.Includes(SourceIncludeStage::kModelBase) << "\nnamespace om2 {\nnamespace {\n";
}

bool EmitModelTables(const DynamicProgramModel &program_model, const ExecutableBindings &bindings,
                     ExecutableSourceParts &parts, std::ostringstream &ss, SharedPlanData &shared) {
  std::string metadata_initializer;
  EmitStructuredResources(program_model, bindings.model_input_chains, bindings.model_output_chains,
                          metadata_initializer, parts.arrays);
  const auto program_initializer = EmitProgramInitializer(program_model, shared);
  if (program_initializer.empty()) {
    GELOGE(ge::GRAPH_FAILED, "[OM2][ProgramBody] invalid kernel ports, chain, implementation, or output policy");
    return false;
  }
  const auto binding_initializer = EmitRuntimeBindingInitializer(bindings.runtime, parts.arrays);
  ss << parts.output_table << parts.direct_runs.tables.str() << "}  // namespace\n\nstruct OM2_PRIVATE ModelTables {\n"
     << EmitExecConstTable(program_model, shared) << "  inline static const Om2ModelDef kOm2Model = {\n    "
     << metadata_initializer << ",\n    {\n      " << program_model.chains.size() << "U,\n      "
     << parts.custom_const_chain_ref << ",\n      " << binding_initializer << "\n    },\n    " << program_initializer
     << "\n  };\n"
     << parts.direct_runs.EmitRoot()
     << "  static constexpr uint32_t kRootRegion = " << program_model.main_root_region_index << "U;\n};\n\n";
  return true;
}

bool EmitRuntimeHeaders(const RuntimeSourceRequirements &requirements, const std::string &run_setup,
                        const std::string &initializers, bool has_ge_kernel_bins, GeneratedProgramSources &sources) {
  return sources.SetBody(asset_paths::om2_dyn_runtime_internal,
                         EmitDynamicRuntimeInternalHeader(requirements, run_setup, sources)) &&
         sources.SetBody(asset_paths::om2_dyn_common, EmitDynamicCommonHeader(sources)) &&
         sources.SetBody(kRuntimeInitHeader, EmitDynamicRuntimeInitHeader(sources, initializers)) &&
         sources.Add("om2_model_api.h", GeneratedFileRole::kHeader, ge::GetOm2ModelApiHeader(),
                     SourceIncludeStage::kModelPreamble) &&
         sources.Add("om2_model_api_utils.h", GeneratedFileRole::kHeader, ge::GetOm2ModelApiUtilsHeader()) &&
         (!has_ge_kernel_bins ||
          (sources.Add("graph/op_kernel_bin.h", GeneratedFileRole::kHeader, ge::GetOm2KernelBinHeader()) &&
           sources.Add("graph/host_resource/host_resource.h", GeneratedFileRole::kHeader,
                       ge::GetOm2HostResourceHeader())));
}

struct DualSourceState {
  SharedPlanData shared;
  ExecutableBindings bindings[2];
  ExecutableSourceParts parts[2];
  RuntimeSourceRequirements requirements;
  OutputInitializerSlots slots;
  const DynamicProgramModel *models[2];
  const size_t count;
  DualSourceState(const DynamicProgramModel &serial, const DynamicProgramModel *mt)
      : parts{ExecutableSourceParts(shared), ExecutableSourceParts(shared)},
        models{&serial, mt},
        count(mt == nullptr ? 1U : 2U) {}
};
constexpr const char *kDualSpaces[] = {"serial_view", "mt_view"};

bool PrepareDualViews(DualSourceState &state) {
  for (size_t i = 0U; i < state.count; ++i) {
    if (!CollectExecutableBindings(*state.models[i], state.bindings[i]) ||
        !PrepareSourceRequirements(*state.models[i], state.bindings[i], state.requirements, state.parts[i])) {
      return false;
    }
    state.parts[i].output_table =
        EmitLoadOutputInit(*state.models[i], state.parts[i].output_view, state.slots, "kOutputInitActions");
    if (state.parts[i].output_view.empty()) {
      return false;
    }
    state.parts[i].calibrate_tensor_padding = NeedsTensorPadding(*state.models[i]);
  }
  return true;
}

bool FinalizeDualRuntime(const DynamicProgramModel &serial, const DynamicProgramModel *mt,
                         const ProgramBodyCodegenOption &option, DualSourceState &state,
                         GeneratedProgramSources &sources, bool plan_set) {
  if (!EmitMainProgramCalls(serial, state.parts[0].direct_runs, state.parts[0].main_kernel_calls) ||
      !state.requirements.Finalize(sources, option.source_file_name, mt != nullptr)) {
    return false;
  }
  return EmitRuntimeHeaders(state.requirements,
                            EmitRunSetup(option) + (plan_set ? "#define OM2_RUNTIME_PLAN_SET 1\n" : "") +
                                (mt == nullptr ? "" : "#define OM2_RUNTIME_HAS_MT 1\n"),
                            state.slots.Source(),
                            state.bindings[0].has_ge_kernel_bins || state.bindings[1].has_ge_kernel_bins, sources);
}

bool EmitDualModelViews(DualSourceState &state, std::ostringstream &source) {
  for (size_t i = 0U; i < state.count; ++i) {
    source << "namespace " << kDualSpaces[i] << " {\nnamespace {\n";
    if (!EmitModelTables(*state.models[i], state.bindings[i], state.parts[i], source, state.shared)) {
      return false;
    }
    source << "}  // namespace " << kDualSpaces[i] << "\n";
  }
  return true;
}

bool EmitDualBody(const DynamicProgramModel &serial, const DynamicProgramModel *mt, DualSourceState &state,
                  std::ostringstream &source) {
  const char *base = mt == nullptr ? "ProgramBodyBase" : "ProgramBodyLoadMtBase";
  source << "using ModelTables = serial_view::ModelTables;\n"
         << "class OM2_PRIVATE Om2DynamicProgramBody : public " << base << "<Om2DynamicProgramBody, ModelTables> {\n"
         << " public:\n  using " << base << "<Om2DynamicProgramBody, ModelTables>::" << base << ";\n";
  const auto serial_bindings = EmitViewExecBindings(serial, "", true, state.shared);
  if (serial_bindings.empty()) {
    return false;
  }
  source << serial_bindings;
  if (mt != nullptr) {
    std::string entries;
    if (!EmitUnboundMtEntries(*mt, entries)) {
      return false;
    }
    const auto mt_bindings = EmitViewExecBindings(*mt, "Mt", false, state.shared);
    if (mt_bindings.empty()) {
      return false;
    }
    source << mt_bindings << entries;
  }
  const bool caches =
      serial.chains.size() != serial.graph_chain_count || (mt != nullptr && mt->chains.size() != mt->graph_chain_count);
  source << "  template <bool Trace = false>\n  aclError RunInitProgram() {\n";
  if (caches) {
    source << "    const auto base = plan_->bindings->private_chain_base;\n"
              "    resolve_caches_.resize(model_.chains.count - base);\n"
              "    for (size_t i = 0U; i < resolve_caches_.size(); ++i) {\n"
              "      chains_[base + i].Set(&resolve_caches_[i], nullptr);\n    }\n";
  }
  source << "    return RunLifecycleKernels<Trace>(kInitKernelPhase, model_.program.init);\n  }\n"
            "  template <bool Trace = false>\n  aclError RunMainProgram() {\n"
         << state.parts[0].main_kernel_calls
         << "    return kOk;\n  }\n"
            "  template <bool Trace = false>\n  aclError RunDeInitProgram() {\n"
            "    return RunLifecycleKernels<Trace>(kDeInitKernelPhase, model_.program.deinit);\n  }\n";
  if (caches) {
    source << "  std::vector<ResolveCache> resolve_caches_;\n";
  }
  source << "};\n";
  return true;
}

using RequiredBuiltinModes = std::array<std::set<std::string>, 3U>;
constexpr const char *kRequiredNames[] = {"kMtRequiredBuiltins", "kMtRequiredBuiltinsAtThree",
                                          "kMtRequiredBuiltinsAfterThree"};

RequiredBuiltinModes CollectRequiredBuiltins(const ProgramVariants &programs,
                                             const MultiThreadScheduleDescStorage *input) {
  if (programs.multithread == nullptr) {
    return {};
  }
  std::set<std::string> serial_registered;
  for (const auto *phase : {&programs.serial.init, &programs.serial.main, &programs.serial.deinit}) {
    for (const auto &kernel : phase->kernels) {
      if (!kernel.is_custom_kernel && kernel.impl_type == KernelImplType::kRunFuncImpl) {
        serial_registered.insert(kernel.kernel_type);
      }
    }
  }
  RequiredBuiltinModes required;
  std::vector<uint8_t> overrides(programs.multithread->main.kernels.size(), 0U);
  const ::om2::multithread::Range ranges[] = {input->hold_at_three, input->hold_after_three};
  for (size_t mode = 0U; mode < 2U; ++mode) {
    for (uint32_t i = 0U; i < ranges[mode].count; ++i) {
      overrides[input->hold[ranges[mode].offset + i] & ::om2::multithread::kInputIndexMask] |= 1U << (mode + 1U);
    }
  }
  for (const auto *phase : {&programs.multithread->init, &programs.multithread->main, &programs.multithread->deinit}) {
    for (size_t id = 0U; id < phase->kernels.size(); ++id) {
      const auto &kernel = phase->kernels[id];
      if (kernel.is_custom_kernel || kernel.impl_type != KernelImplType::kRunFuncImpl) {
        continue;
      }
      for (size_t mode = 0U; mode < 3U; ++mode) {
        const bool hold = phase == &programs.multithread->main && (overrides[id] & (1U << mode)) != 0U;
        const auto type = hold ? kernel.kernel_type + "HoldAddr" : kernel.kernel_type;
        if (hold || serial_registered.count(type) == 0U) {
          required[mode].insert(type);
        }
      }
    }
  }
  return required;
}

const char *RequiredBuiltinName(const RequiredBuiltinModes &required, size_t mode) {
  for (size_t i = 0U; i < mode; ++i) {
    if (required[i] == required[mode]) {
      return kRequiredNames[i];
    }
  }
  return kRequiredNames[mode];
}

void EmitDualRequirements(const RequiredBuiltinModes &required, std::ostringstream &source) {
  for (size_t mode = 0U; mode < required.size(); ++mode) {
    if (required[mode].empty() || RequiredBuiltinName(required, mode) != kRequiredNames[mode]) {
      continue;
    }
    source << "namespace {\nconstexpr const char *" << kRequiredNames[mode] << "[] = {\n";
    for (const auto &type : required[mode]) {
      source << "  \"" << EscapeForStringLiteral(type) << "\",\n";
    }
    source << "};\n}  // namespace\n";
  }
}

void EmitDualPlan(size_t i, const ExecutableSourceParts &part, const char *space, const RequiredBuiltinModes &required,
                  std::ostringstream &source) {
  // Both plans use the one execution class. Each retains its own static roots and Load bindings.
  auto output_view = part.output_view;
  if (output_view != "{nullptr, 0U}") {
    output_view.insert(1U, std::string(space) + "::");
  }
  source << "const ExecOps kDebugOps_" << space << " = [] {\n"
         << "  auto plan = ProgramBodyBase<Om2DynamicProgramBody, " << space << "::ModelTables>::MakePlan<true>("
         << output_view << ", " << (part.calibrate_tensor_padding ? "true" : "false") << ");\n";
  if (i != 0U) {
    source
        << "  plan.exec.main = [](Exec &body, void *stream) -> int32_t { return body.RunMtWorkers<true>(stream); };\n"
           "  plan.exec.start = [](Exec &body) -> int32_t { return body.InitMainWorkerPool(); };\n"
           "  plan.exec.stop = [](Exec &body) { body.DestroyMainWorkerPool(); };\n";
  }
  source << "  return plan.exec;\n}();\n";
  source << "const Plan " << (i == 0U ? "kModelPlan" : "kMtPlan") << " = [] {\n"
         << "  auto plan = ProgramBodyBase<Om2DynamicProgramBody, " << space << "::ModelTables>::MakePlan<false>("
         << output_view << ", " << (part.calibrate_tensor_padding ? "true" : "false") << ");\n"
         << "  plan.debug_exec = &kDebugOps_" << space << ";\n"
         << "  plan.bindings = &Om2DynamicProgramBody::k" << (i == 0U ? "" : "Mt") << "Bindings;\n";
  if (i != 0U) {
    for (size_t mode = 0U; mode < required.size(); ++mode) {
      if (!required[mode].empty()) {
        source << "  plan.required_builtins[" << mode << "U] = {" << RequiredBuiltinName(required, mode) << ", "
               << required[mode].size() << "U};\n";
      }
    }
    source
        << "  plan.exec.main = [](Exec &body, void *stream) -> int32_t { return body.RunMtWorkers<false>(stream); };\n"
           "  plan.exec.start = [](Exec &body) -> int32_t { return body.InitMainWorkerPool(); };\n"
           "  plan.exec.stop = [](Exec &body) { body.DestroyMainWorkerPool(); };\n";
  }
  source << "  return plan;\n}();\n";
}

bool EmitSharedPlanData(const DualSourceState &state, GeneratedProgramSources &sources, std::ostringstream &source) {
  const std::string declarations =
      "namespace om2 {\nnamespace shared_data {\n" + state.shared.Declarations() + "}\n}\n";
  const auto *planner = sources.Find(asset_paths::om2_dyn_planner);
  if (planner == nullptr) {
    return false;
  }
  const std::string definitions = "\n#include <array>\n" + declarations + "namespace om2 {\n" +
                                  "namespace shared_data {\n" + state.shared.MovedSource() + "}\n}\n";
  if (!sources.SetBody(asset_paths::om2_dyn_planner, std::string(planner->View()) + definitions)) {
    return false;
  }
  source << "namespace shared_data {\n" << state.shared.Declarations() << state.shared.LocalSource() << "}\n";
  return true;
}

std::string EmitSharedMtInput(const MultiThreadScheduleDescStorage *input, SharedPlanData &shared) {
  if (input == nullptr) {
    return {};
  }
  const auto initializer = EmitMultiThreadScheduleDesc(*input, shared);
  return "namespace {\nconst multithread::MultiThreadScheduleDesc kMultiThreadScheduleDesc = " + initializer + ";\n}\n";
}
}  // namespace

bool MergeExecConstants(const ProgramVariants &programs, DynamicProgramModel &serial, DynamicProgramModel *mt,
                        std::vector<uint8_t> &blob) {
  std::unordered_map<std::string, uint64_t> offsets;
  const std::array<std::pair<const ProgramInfo *, DynamicProgramModel *>, 2U> views{
      std::make_pair(&programs.serial, &serial),
      std::make_pair(static_cast<const ProgramInfo *>(programs.multithread.get()), mt)};
  for (const auto &view : views) {
    if (view.first == nullptr) {
      continue;
    }
    const auto &input = view.first->exec_const_blob;
    uint64_t hash = kExecConstHashBasis;
    for (const auto byte : input) {
      hash = (hash ^ byte) * kExecConstHashPrime;
    }
    if ((!input.empty() || !view.first->exec_const_entries.empty()) && hash != view.first->exec_const_hash) {
      return false;
    }
    for (auto &entry : view.second->exec_const_entries) {
      if (entry.blob_offset > input.size() || entry.size > input.size() - entry.blob_offset) {
        return false;
      }
      if (entry.size == 0U) {
        entry.blob_offset = 0U;
        continue;
      }
      const std::string bytes(reinterpret_cast<const char *>(input.data() + entry.blob_offset), entry.size);
      const auto inserted = offsets.emplace(bytes, blob.size());
      entry.blob_offset = inserted.first->second;
      if (inserted.second) {
        if (entry.size > blob.max_size() - blob.size() ||
            kExecConstAlignment - 1U > blob.max_size() - blob.size() - entry.size) {
          return false;
        }
        blob.insert(blob.end(), bytes.begin(), bytes.end());
        blob.resize((blob.size() + kExecConstAlignment - 1U) & ~(kExecConstAlignment - 1U), 0U);
      }
    }
  }
  uint64_t hash = kExecConstHashBasis;
  for (const auto byte : blob) {
    hash = (hash ^ byte) * kExecConstHashPrime;
  }
  for (auto *model : {&serial, mt}) {
    if (model != nullptr) {
      model->exec_const_total_size = blob.size();
      model->exec_const_hash = hash;
    }
  }
  return true;
}

bool BuildExecutableSource(const ProgramVariants *programs, DynamicProgramModel &serial, DynamicProgramModel *mt,
                           const MultiThreadScheduleDescStorage *input, const ProgramBodyCodegenOption &option,
                           GeneratedProgramSources &sources) {
  DualSourceState state(serial, mt);
  if (!PrepareDualViews(state) || !FinalizeDualRuntime(serial, mt, option, state, sources, programs != nullptr)) {
    return false;
  }
  std::ostringstream source;
  if (mt != nullptr) {
    source << "#define OM2_MODEL_LOAD_MT 1\n";
  }
  EmitModelPreamble(sources, source);
  source << "}  // namespace\n";
  std::ostringstream views;
  if (!EmitDualModelViews(state, views)) {
    return false;
  }
  std::ostringstream body;
  if (!EmitDualBody(serial, mt, state, body)) {
    return false;
  }
  const auto input_source = EmitSharedMtInput(input, state.shared);
  if (!EmitSharedPlanData(state, sources, source)) {
    return false;
  }
  source << views.str() << body.str();
  const auto required = programs == nullptr ? RequiredBuiltinModes{} : CollectRequiredBuiltins(*programs, input);
  EmitDualRequirements(required, source);
  for (size_t i = 0U; i < state.count; ++i) {
    EmitDualPlan(i, state.parts[i], kDualSpaces[i], required, source);
  }
  source << input_source;
  if (programs != nullptr) {
    source << "const PlanSet kModelPlans = {&kModelPlan, "
           << (mt == nullptr ? "nullptr, nullptr" : "&kMtPlan, &kMultiThreadScheduleDesc") << "};\n";
  }
  source << "}  // namespace om2\n";
  return sources.SetBody(option.source_file_name,
                         "#include \"runtime/multithread/om2_dyn_multithread_schedule.h\"\n" + source.str());
}
}  // namespace codegen_detail
}  // namespace om2
}  // namespace gert
