/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef AIR_CXX_BASE_COMMON_OM2_DYNAMIC_CODEGEN_INFO_COLLECT_PROGRAM_INFO_H_
#define AIR_CXX_BASE_COMMON_OM2_DYNAMIC_CODEGEN_INFO_COLLECT_PROGRAM_INFO_H_

#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "common/om2/dynamic_codegen/om2_value.h"

namespace gert {
namespace om2 {
constexpr uint32_t kInvalidProgramIndex = std::numeric_limits<uint32_t>::max();

enum class OutputCreatePolicy : uint8_t { kGraphBound, kOutputsCreator, kRuntimeAllocated, kTemporary, kCodegenImpl };

enum class KernelImplType : uint8_t { kEmptyImpl, kRunFuncImpl, kCodegenImpl };

class KernelCodeBuilder;

enum class ChainSourceKind : uint8_t {
  kUninitialized,
  kConstant,
  kModelInput,
  kModelOutput,
  kRuntimeBinding,
  kKernelOutput,
  kSessionId,
  kUnresolvedFeed,
  kInputBindingRequest,
  kKernelPrivate
};

// A chain can be initialized either from an embedded constant, from the model invocation, or
// from the model lifecycle.  This is deliberately independent of the C++ value type.
enum class ChainBindingPhase : uint8_t { kNone, kLoad, kRun };

// The lifecycle source is still distinct from the C++ ABI type supplied by a kernel
// collector.  This category describes which ProgramBody binding slot owns the value.
// Keeping it on the normalized chain prevents codegen from inferring ownership from
// collector semantic names.
enum class ChainBindingKind : uint8_t {
  kNone,
  kStream,
  kExternalAllocator,
  kRuntimeEvents,
  kNotifies,
  kRtSession,
  kOuterWeightMem,
  kModelDesc,
  kSpaceRegistry,
  kCustomOpRegistry,
  kBinary,
  kGeKernelBinary
};

constexpr int64_t kInvalidChainSourceIndex = std::numeric_limits<int64_t>::min();

struct KernelPortInfo {
  uint32_t chain_index = kInvalidProgramIndex;
  Om2ValueType value_type = Om2ValueType::kUnknown;
};

struct ChainUpdate {
  uint32_t chain_index = kInvalidProgramIndex;
  ChainSourceKind source_kind = ChainSourceKind::kUninitialized;
  ChainBindingPhase binding_phase = ChainBindingPhase::kNone;
  ChainBindingKind binding_kind = ChainBindingKind::kNone;
  union {
    int64_t source_index = kInvalidChainSourceIndex;
    // Active for kInputBindingRequest, which is resolved during collection.
    int64_t input_port;
  };
};

struct CustomConstRestoreDescriptor {
  uint32_t chain_index = kInvalidProgramIndex;
  std::string producer_name;
  // Name of the generated initializer.  The code generator maps this stable
  // identifier to a ProgramBody initializer function.
  std::string initializer;
  bool payload_is_string = true;
  // Serialized, process-independent payload consumed by the initializer.
  std::vector<uint8_t> payload;
};

enum class ConstObjectKind : uint8_t {
  kNone,
  kTensor,
  kTensorData,
  kShape,
  kStorageShape,
  kLaunchIo,
  kProcessPointer,
  kTensorDataVector  // Serialized TypedContinuousVector<GertTensorData *> object.
};

struct KernelProgramInfo {
  std::string execution_node_name;
  std::string kernel_type;
  std::vector<KernelPortInfo> inputs;
  std::vector<KernelPortInfo> outputs;
  // Const inputs restored for a codegen collector are consumed during collection only. They
  // must not be emitted as runtime Const chains in the generated ProgramBody.
  std::vector<uint32_t> compile_time_const_chain_indices;
  uint32_t compute_node_index = kInvalidProgramIndex;
  OutputCreatePolicy output_policy = OutputCreatePolicy::kGraphBound;
  bool require_compute_node_info = false;
  KernelImplType impl_type = KernelImplType::kRunFuncImpl;
  std::vector<ChainUpdate> chain_updates;
  std::shared_ptr<KernelCodeBuilder> code_builder;
  std::unordered_map<uint32_t, std::string> binary_resource_keys;
  // Built-in Const port classifications, independent of extension builder port metadata.
  std::vector<ConstObjectKind> const_object_inputs;
  bool is_custom_kernel = false;
};

struct ChainInfo {
  uint32_t index = kInvalidProgramIndex;
  ChainSourceKind source_kind = ChainSourceKind::kUninitialized;
  ChainBindingPhase binding_phase = ChainBindingPhase::kNone;
  ChainBindingKind binding_kind = ChainBindingKind::kNone;
  int64_t source_index = kInvalidChainSourceIndex;
};

// Private chains form a persistent suffix; graph ports never address this suffix.
inline bool GetKernelPrivateChainBase(const std::vector<ChainInfo> &chains, size_t &base) {
  base = chains.size();
  if (base >= UINT32_MAX) {
    return false;
  }
  for (size_t i = 0U; i < chains.size(); ++i) {
    const auto &chain = chains[i];
    if (chain.source_kind == ChainSourceKind::kKernelPrivate) {
      if (base == chains.size()) {
        base = i;
      }
      if (chain.index != i || chain.binding_phase != ChainBindingPhase::kNone ||
          chain.binding_kind != ChainBindingKind::kNone || chain.source_index != kInvalidChainSourceIndex) {
        return false;
      }
    } else if (base != chains.size()) {
      return false;
    }
  }
  return true;
}

enum class ProgramStepKind : uint8_t { kKernel, kIf, kWhile };

enum class ProgramPlanType : uint8_t { kSequential, kStructuredTopological, kStructuredTopologicalPriority };

struct IfProgramInfo {
  uint32_t condition_region_index = kInvalidProgramIndex;
  uint32_t selector_chain_index = kInvalidProgramIndex;
  // The canonical If control contract reads its selector as uint32_t.  Keep this
  // separate from the chain source/lifecycle metadata: the selector may come
  // from a kernel output, a model input, or a constant.
  Om2ValueType selector_value_type = Om2ValueType::kUnknown;
  struct Branch {
    uint32_t selector_value = kInvalidProgramIndex;
    uint32_t region_index = kInvalidProgramIndex;
  };
  std::vector<Branch> branches;
  bool has_inner_data_control_edges = false;
};

struct WhileProgramInfo {
  uint32_t condition_region_index = kInvalidProgramIndex;
  uint32_t body_region_index = kInvalidProgramIndex;
  uint32_t condition_chain_index = kInvalidProgramIndex;
};

struct ProgramStep {
  ProgramStepKind kind = ProgramStepKind::kKernel;
  uint32_t kernel_index = kInvalidProgramIndex;
  uint32_t condition_region_index = kInvalidProgramIndex;
  IfProgramInfo if_info;
  WhileProgramInfo while_info;
};

struct RegionStepDependency {
  uint32_t predecessor_step = kInvalidProgramIndex;
  uint32_t successor_step = kInvalidProgramIndex;
};

struct ProgramRegion {
  std::vector<ProgramStep> steps;
  std::vector<RegionStepDependency> step_control_dependencies = {};
};

struct KernelDependency {
  uint32_t predecessor = kInvalidProgramIndex;
  uint32_t successor = kInvalidProgramIndex;
};

struct ProgramBlock {
  ProgramPlanType plan_type = ProgramPlanType::kSequential;
  std::vector<KernelProgramInfo> kernels;
  std::vector<ProgramRegion> regions;
  std::vector<KernelDependency> kernel_dependencies;
  // Reinserted Launch -> Free control edges, used for ordering and serial execution.
  std::vector<KernelDependency> restored_launch_free_edges;
  uint32_t root_region_index = kInvalidProgramIndex;
};

struct ModelResourceInfo {
  std::vector<uint8_t> buffer;
  std::vector<uint8_t> compute_node_infos;
  std::vector<uint8_t> kernel_extend_infos;
  std::vector<uint8_t> model_desc;
};

struct ExecConstEntry {
  uint32_t chain_index = kInvalidProgramIndex;
  uint64_t blob_offset = 0U;   // 16-byte aligned offset into the exec const payload.
  uint64_t arena_offset = 0U;  // 16-byte aligned offset into the arena, unused for inline values.
  uint64_t size = 0U;
  bool is_string = false;
  bool is_inline = false;
};

struct SerialFusedGroupPlan {
  uint32_t region_index = kInvalidProgramIndex;
  size_t step_begin = 0U;  // Inclusive, always a kCodegenImpl step.
  size_t step_end = 0U;    // Exclusive, the preceding step is always kCodegenImpl.
  std::vector<uint32_t> localized_chains;

  bool operator==(const SerialFusedGroupPlan &other) const {
    return (region_index == other.region_index) && (step_begin == other.step_begin) && (step_end == other.step_end) &&
           (localized_chains == other.localized_chains);
  }
};

struct ProgramInfo {
  std::vector<SerialFusedGroupPlan> serial_fused_groups;
  bool has_serial_fused_groups = false;
  ProgramBlock init;
  ProgramBlock main;
  ProgramBlock deinit;
  std::vector<ChainInfo> chains;
  std::vector<CustomConstRestoreDescriptor> custom_const_chains;
  std::unordered_map<uint32_t, std::string> binary_resource_keys;
  ModelResourceInfo resources;
  std::vector<ExecConstEntry> exec_const_entries;
  std::vector<uint8_t> exec_const_blob;
  uint64_t exec_const_hash = 0U;
  uint64_t exec_const_arena_size = 0U;
};
}  // namespace om2
}  // namespace gert

#endif  // AIR_CXX_BASE_COMMON_OM2_DYNAMIC_CODEGEN_INFO_COLLECT_PROGRAM_INFO_H_
