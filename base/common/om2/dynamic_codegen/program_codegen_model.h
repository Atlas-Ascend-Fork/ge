/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef BASE_COMMON_OM2_DYNAMIC_CODEGEN_PROGRAM_CODEGEN_MODEL_H_
#define BASE_COMMON_OM2_DYNAMIC_CODEGEN_PROGRAM_CODEGEN_MODEL_H_

#include <set>
#include <string>
#include <utility>
#include <unordered_map>
#include <vector>
#include "common/om2/dynamic_codegen/program_body_codegen.h"
#include "common/om2/dynamic_codegen/info_collect/kernel_code_builder.h"
#include "common/om2/dynamic_codegen/multithread_program_plan.h"

namespace gert {
namespace om2 {
namespace codegen_detail {
struct DynamicChainCodegenInfo {
  uint32_t index;
  ChainSourceKind source_kind;
  ChainBindingPhase binding_phase;
  ChainBindingKind binding_kind;
  int64_t source_index;
  std::string resource_key;
};

struct BinaryBindingCodegenInfo {
  uint32_t chain_index;
  std::string key;
  bool is_ge_kernel_bin;
};

struct DynamicKernelCodegenInfo {
  std::string execution_node_name;
  std::string kernel_type;
  std::vector<uint32_t> inputs;
  std::vector<uint32_t> outputs;
  uint32_t compute_node_index;
  OutputCreatePolicy output_policy;
  KernelImplType impl_type;
  OutputInitSpec output_init;
  bool is_custom_kernel = false;
  uint32_t exec_call_index = kInvalidProgramIndex;
  CodegenKernelDesc description{};
};

struct TensorDescCodegenInfo {
  int32_t data_type;
  int32_t origin_format;
  int32_t storage_format;
  uint64_t expand_dims_size;
  uint64_t expand_dims_mask;
  bool exists;
};

struct AnchorCodegenInfo {
  size_t instance_start;
  size_t instance_num;
};

struct ComputeNodeCodegenInfo {
  std::string node_name;
  std::string node_type;
  std::vector<uint8_t> attrs;
  std::vector<AnchorCodegenInfo> input_instances;
  std::vector<AnchorCodegenInfo> output_instances;
  std::vector<TensorDescCodegenInfo> input_descs;
  std::vector<TensorDescCodegenInfo> output_descs;
};

struct ShapeCodegenInfo {
  size_t dim_num;
  std::vector<int64_t> dims;
};

struct ShapeRangeCodegenInfo {
  ShapeCodegenInfo min;
  ShapeCodegenInfo max;
};

struct ModelIoCodegenInfo {
  std::string name;
  int32_t data_type;
  int32_t storage_format;
  int32_t origin_format;
  ShapeCodegenInfo storage_shape;
  ShapeCodegenInfo origin_shape;
  ShapeRangeCodegenInfo storage_shape_range;
  ShapeRangeCodegenInfo origin_shape_range;
  ShapeCodegenInfo aipp_shape;
};

struct ModelDescCodegenInfo {
  size_t reusable_stream_num = 0U;
  size_t reusable_event_num = 0U;
  size_t reusable_notify_num = 0U;
  size_t attached_stream_num = 0U;
  std::vector<ModelIoCodegenInfo> inputs;
  std::vector<ModelIoCodegenInfo> outputs;
};

struct StructuredResourceCodegenInfo {
  std::vector<ComputeNodeCodegenInfo> compute_node_infos;
  ModelDescCodegenInfo model_desc;
};

// A fused group merges a consecutive run of own (kCodegenImpl) kernels in one region into a
// single generated function.  Chains with a single producer and a single consumer inside the
// group are re-bound to stack-local Chain objects, removing the global chains_[] access for
// those transfers.  Dispatch uses kFusedDispatchBase | group ordinal so the shared
// RunKernelImplDispatch switch can address fused units without occupying kernel indexes.
constexpr uint32_t kFusedDispatchBase = 0x40000000U;

struct FusedGroupInfo {
  // Serial/structured anchor: consecutive steps inside one region (also covers If islands).
  uint32_t region_index = kInvalidProgramIndex;
  size_t step_begin = 0U;  // inclusive, index into region steps
  size_t step_end = 0U;    // exclusive
  // MultiThread anchor: consecutive kernel units inside one worker lane.
  bool from_multithread = false;
  size_t worker_index = 0U;
  size_t unit_begin = 0U;  // inclusive, index into worker units
  size_t unit_end = 0U;    // exclusive
  uint32_t fused_dispatch_index = kInvalidProgramIndex;
  std::set<uint32_t> localized_chains;
  std::string group_name;
  std::vector<uint32_t> kernel_indexes;
  uint32_t exec_call_index = kInvalidProgramIndex;
};

struct SharedExecBody {
  std::vector<CodegenKernelDesc> ops;
  std::string symbol;
  std::set<uint32_t> local_chains;
};

struct ExecCall {
  uint32_t body;                    // Index into shared_bodies.
  uint32_t arg_offset;              // Index of this call's first BoundArg in bound_args_.
  std::vector<uint32_t> chain_ids;  // Original chain IDs deduplicated in first-seen order, including local chains.
  std::vector<std::string> member_names;  // Fused members only, in execution order.
  std::string node_name;                  // Original node name or generated fused-group diagnostic name.
  bool trace;                             // true for a single node; false for fused groups.
};

struct DynamicProgramModel {
  // Serial Main dispatch ID (original kernel index or fused-group ID) to kMainDirectImpls row index.
  std::unordered_map<uint32_t, uint32_t> direct_impl_indices;
  std::vector<SharedExecBody> shared_bodies;
  std::vector<ExecCall> exec_calls;
  size_t graph_chain_count = 0U;
  std::vector<DynamicChainCodegenInfo> chains;
  std::vector<CustomConstRestoreDescriptor> custom_const_chains;
  std::vector<ExecConstEntry> exec_const_entries;
  uint64_t exec_const_total_size = 0U;
  uint64_t exec_const_hash = 0U;
  uint64_t exec_const_arena_size = 0U;
  std::vector<DynamicKernelCodegenInfo> init;
  std::vector<DynamicKernelCodegenInfo> main;
  std::vector<DynamicKernelCodegenInfo> deinit;
  ProgramPlanType main_plan_type = ProgramPlanType::kSequential;
  std::vector<ProgramRegion> main_regions;
  uint32_t main_root_region_index = kInvalidProgramIndex;
  MultiThreadProgramPlan main_multithread_plan;
  bool main_multithread_enabled = false;
  std::set<std::pair<size_t, uint32_t>> observed_progress;
  std::vector<FusedGroupInfo> main_fused_groups;
  std::vector<SerialFusedGroupPlan> serial_fused_groups;
  std::set<uint32_t> main_fused_member_kernels;
  StructuredResourceCodegenInfo structured_resources;
  bool structured_resources_valid = false;
  bool codegen_valid = true;
};

// Compatibility metadata for the original dynamic GE compact-weight route.
struct HostTensorBindingCodegenInfo {
  uint32_t chain_index;
  uint32_t weight_index;
  uint64_t data_offset;
  uint64_t data_size;
};

}  // namespace codegen_detail
}  // namespace om2
}  // namespace gert
#endif
