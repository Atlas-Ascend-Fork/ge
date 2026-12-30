/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef OM2_DYN_RUNTIME_API_H_
#define OM2_DYN_RUNTIME_API_H_

#include <cstddef>
#include <cstdint>

#if defined(__GNUC__) || defined(__clang__)
#define OM2_PRIVATE __attribute__((visibility("hidden")))
#else
#define OM2_PRIVATE
#endif

namespace gert {
class Chain;
class KernelContext;
}  // namespace gert

namespace om2 {
constexpr uint32_t kEmptyImpl = 0U;
constexpr uint32_t kRunFuncImpl = 1U;
constexpr uint32_t kCodegenImpl = 2U;
constexpr uint32_t kNoComputeNode = UINT32_MAX;  // No associated compute-node metadata.
constexpr uint32_t kGraphBound = 0U;             // No separate output initialization at Load.
constexpr uint32_t kOutputsCreator = 1U;         // For registered kernels, call outputs_creator at Load if present.
constexpr uint32_t kRuntimeAllocated = 2U;       // Runtime-managed output storage.
constexpr uint32_t kTemporary = 3U;              // Temporary output storage.
constexpr uint32_t kCodegenOutput = 4U;          // Builder-described output initializer.
template <typename T>
struct OM2_PRIVATE GeneratedArrayRef {
  const T *data;  // Borrowed read-only elements; nullptr for an empty table.
  size_t size;    // Number of elements, not bytes.

  const T *begin() const {
    return data;
  }

  const T *end() const {
    return size == 0U ? data : data + size;
  }

  const T &operator[](const size_t index) const {
    return data[index];
  }
};

struct OM2_PRIVATE PortRange {
  size_t offset;  // First entry in ProgramDef::chain_ids.
  size_t size;    // Number of consecutive port entries; aliases retain their order.
};

struct OM2_PRIVATE KernelDef {
  const char *execution_node_name;  // Original node name, also the registry key for custom kernels.
  const char *kernel_type;          // Original kernel type, also the registry key for built-in kernels.
  PortRange inputs;                 // Input ports in original order.
  PortRange outputs;                // Output ports in original order.
  uint32_t compute_node_index;      // Metadata index; kNoComputeNode means no compute node.
  uint32_t impl_type;               // Execution mode: kEmptyImpl, kRunFuncImpl or kCodegenImpl.
  // Load-time output initialization policy, independent of impl_type.
  uint32_t output_policy;
  bool is_custom_kernel{false};

  const char *RegistryKey() const {
    return is_custom_kernel ? execution_node_name : kernel_type;
  }
};

using KernelArrayRef = GeneratedArrayRef<KernelDef>;

struct OM2_PRIVATE ProgramDef {
  GeneratedArrayRef<uint32_t> chain_ids;  // Global chain IDs; Init/Main/DeInit kernels contribute inputs then outputs.
  KernelArrayRef init{};                  // Init kernel definitions in original index order.
  KernelArrayRef main{};                  // Main kernel definitions by index; scheduling is stored separately.
  KernelArrayRef deinit{};                // DeInit kernel definitions in original index order.
  GeneratedArrayRef<uint32_t> init_chain_ids{nullptr, 0U};  // Optional shared prefix; chain_ids is then the suffix.

  GeneratedArrayRef<uint32_t> Ports(PortRange range) const {
    if (range.size == 0U) {
      return {nullptr, 0U};
    }
    const auto &part = range.offset < init_chain_ids.size ? init_chain_ids : chain_ids;
    const size_t offset = range.offset < init_chain_ids.size ? range.offset : range.offset - init_chain_ids.size;
    return {part.data + offset, range.size};
  }
};

struct OM2_PRIVATE RuntimeBindingDef {
  GeneratedArrayRef<uint32_t> streams;               // Chain IDs bound to the stream vector at Load and each Run.
  GeneratedArrayRef<uint32_t> external_allocators;   // Chains borrowing external allocators at Load and each Run.
  GeneratedArrayRef<uint32_t> model_descs;           // Chains referencing the restored model description.
  GeneratedArrayRef<uint32_t> space_registries;      // Chains referencing the runtime space registry.
  GeneratedArrayRef<uint32_t> custom_op_registries;  // Chains referencing the custom-op registry.
  struct BinaryBinding {
    uint32_t chain_index;   // Destination global chain.
    const char *key;        // Binary lookup key.
    bool is_ge_kernel_bin;  // true binds shared_ptr<OpKernelBin>*; false binds GeneratedBinData*.
  };
  GeneratedArrayRef<BinaryBinding> binaries;      // Binary bindings in collection order.
  GeneratedArrayRef<uint32_t> outer_weight_mems;  // Chains referencing outer-weight memory.
  struct HostTensorBinding {
    uint32_t chain_index;   // Destination global chain.
    uint32_t weight_index;  // Load-config weight entry.
    uint64_t data_offset;   // Byte offset within that weight.
    uint64_t data_size;     // Number of borrowed payload bytes.
  };
  GeneratedArrayRef<HostTensorBinding> host_tensors;  // Host-weight tensor slices.
  GeneratedArrayRef<uint32_t> session_ids;            // Chains referencing the persistent session ID.
  GeneratedArrayRef<uint32_t> notifies;               // Chain IDs bound to the notify vector at Load and each Run.
  GeneratedArrayRef<uint32_t> events;                 // Chain IDs bound to the event vector at Load and each Run.
  GeneratedArrayRef<uint32_t> rt_sessions;            // Chains borrowing the supplied runtime session.
};

struct OM2_PRIVATE CustomConstChainDef {
  uint32_t chain_index;                                               // Destination global chain.
  const char *producer_name;                                          // Producer node name used in failure diagnostics.
  int32_t (*initialize)(gert::Chain &chain, const void *definition);  // Typed initializer adapter.
  const void *definition;                                             // Read-only definition expected by initialize.
};

struct OM2_PRIVATE GeneratedAnchorDef {
  size_t instance_start;  // First concrete port for this IR anchor.
  size_t instance_num;    // Number of concrete port instances.
};

struct OM2_PRIVATE GeneratedTensorDescDef {
  int32_t data_type;          // ge::DataType value.
  int32_t origin_format;      // ge::Format of the logical tensor.
  int32_t storage_format;     // ge::Format of the stored tensor.
  size_t expand_dims_size;    // Serialized reshape expansion size.
  uint64_t expand_dims_mask;  // Reshape expansion bit mask.
  bool exists;                // false preserves an absent optional descriptor.
};

struct OM2_PRIVATE GeneratedComputeNodeInfoDef {
  const char *name;                                        // Original compute-node name.
  const char *type;                                        // Original compute-node type.
  GeneratedArrayRef<uint8_t> attrs;                        // Serialized runtime attributes.
  GeneratedArrayRef<GeneratedAnchorDef> input_instances;   // IR-to-concrete input mapping.
  GeneratedArrayRef<GeneratedAnchorDef> output_instances;  // IR-to-concrete output mapping.
  GeneratedArrayRef<GeneratedTensorDescDef> input_descs;   // Concrete input descriptors.
  GeneratedArrayRef<GeneratedTensorDescDef> output_descs;  // Concrete output descriptors.
};

struct OM2_PRIVATE GeneratedShapeDef {
  const int64_t *dims;    // Stored dimensions; nullptr when none are stored.
  size_t stored_dim_num;  // Number of readable values in dims, independent of rank.
  size_t dim_num;         // Logical rank; static_cast<size_t>(-1) means unknown rank.
};

struct OM2_PRIVATE GeneratedShapeRangeDef {
  GeneratedShapeDef min;  // Lower shape bound.
  GeneratedShapeDef max;  // Upper shape bound.
};

struct OM2_PRIVATE GeneratedModelIoDescDef {
  const char *name;                      // Public model I/O name.
  int32_t data_type;                     // ge::DataType value.
  int32_t storage_format;                // ge::Format of storage.
  int32_t origin_format;                 // ge::Format of the logical tensor.
  GeneratedShapeDef storage_shape;       // Storage dimensions.
  GeneratedShapeDef origin_shape;        // Logical dimensions.
  GeneratedShapeRangeDef storage_range;  // Storage shape bounds.
  GeneratedShapeRangeDef origin_range;   // Logical shape bounds.
  GeneratedShapeDef aipp_shape;          // AIPP dimensions, including an empty shape when absent.
};

struct OM2_PRIVATE GeneratedModelIoDef {
  GeneratedModelIoDescDef desc;  // Restored I/O metadata.
  uint32_t chain_index;          // Global chain holding this model input or output.
};

struct OM2_PRIVATE GeneratedModelDescDef {
  size_t reusable_stream_num;                      // Number of reusable streams.
  size_t reusable_event_num;                       // Number of reusable events.
  size_t reusable_notify_num;                      // Number of reusable notifies.
  size_t attached_stream_num;                      // Number of attached streams.
  GeneratedArrayRef<GeneratedModelIoDef> inputs;   // Model inputs in external index order.
  GeneratedArrayRef<GeneratedModelIoDef> outputs;  // Model outputs in external index order.
};

struct OM2_PRIVATE GeneratedModelMetadataDef {
  GeneratedArrayRef<GeneratedComputeNodeInfoDef>
      compute_nodes;                 // Definitions restored into independent writable node metadata.
  GeneratedModelDescDef model_desc;  // Model-wide resource counts and I/O descriptions.
};
struct OM2_PRIVATE TensorDataObjectConstDef {
  uint64_t address;   // Encoded source data address.
  uint64_t size;      // Payload size in bytes.
  int32_t placement;  // gert::TensorPlacement value.
};

struct OM2_PRIVATE TensorConstDef {
  uint64_t address;           // Encoded source data address.
  uint64_t size;              // Payload size in bytes.
  int32_t placement;          // gert::TensorPlacement value.
  int32_t data_type;          // ge::DataType value.
  int32_t origin_format;      // ge::Format of the logical tensor.
  int32_t storage_format;     // ge::Format of storage.
  uint64_t expand_dims_size;  // Serialized reshape expansion size.
  uint64_t expand_dims_mask;  // Reshape expansion bit mask.
  uint32_t origin_dim_num;    // Number of valid origin_dims entries.
  uint32_t storage_dim_num;   // Number of valid storage_dims entries.
  int64_t origin_dims[25U];   // Only the first origin_dim_num dimensions are read.
  int64_t storage_dims[25U];  // Only the first storage_dim_num dimensions are read.
};

struct OM2_PRIVATE ExecConstEntryDef {
  uint32_t chain_index;   // Destination global chain.
  uint64_t blob_offset;   // Payload byte offset in the packed execution-constant blob.
  uint64_t arena_offset;  // Aligned destination offset for non-inline payload.
  uint64_t size;          // Payload size in bytes.
  bool is_string;         // Strings use NUL-terminated arena storage, even when small.
  bool is_inline;         // Non-string payload fits in the chain inline value.
};
struct OM2_PRIVATE DirectRunDef {
  const uint8_t *ops;  // Parallel op codes: 0=registered RunFunc, 1=built-in Exec_*; Empty steps are omitted.
  GeneratedArrayRef<uint32_t> sequence;  // Per-op index: registered kernel entry for 0, direct implementation for 1.
};

struct OM2_PRIVATE ChainTableDef {
  size_t count;  // Total global chains, including the trailing private chains.
  GeneratedArrayRef<CustomConstChainDef> custom_constants;  // Custom constants initialized at Load.
  RuntimeBindingDef runtime_bindings;                       // Load/Run resource binding destinations.
};

struct OM2_PRIVATE Om2ModelDef {
  GeneratedModelMetadataDef metadata;  // Serialized node and model metadata.
  ChainTableDef chains;                // Global chain allocation and resource bindings.
  ProgramDef program;                  // Port table and phase kernel definitions.
};

struct OM2_PRIVATE ExecConstPlan {
  GeneratedArrayRef<ExecConstEntryDef> entries;  // Packed payload-to-chain mappings.
  uint64_t size;                                 // Expected packed blob size in bytes.
  uint64_t hash;                                 // Expected hash of that blob.
  uint64_t arena_size;                           // Span of aligned payload slots; allocation adds head-alignment slack.
};

using RunKernelFunc = uint32_t (*)(gert::KernelContext *);
struct OM2_PRIVATE RunEntry {
  RunKernelFunc fn;              // Resolved registered RunFunc.
  gert::KernelContext *context;  // Context owned by the runtime.
};

static_assert(sizeof(RunEntry) == sizeof(void *) * 2U, "Unexpected kernel entry layout");
static_assert(sizeof(PortRange) == sizeof(size_t) * 2U, "Unexpected port range layout");

struct OM2_PRIVATE LightweightChainPair {
  const gert::Chain *first;  // Borrowed source chain.
  gert::Chain *second;       // Destination chain. Point borrows the value; IdentityShape copies the shape.
};

OM2_PRIVATE int32_t AllocLightweightBatchHbm(const gert::Chain &allocator_chain, const gert::Chain &sizes_chain,
                                             gert::Chain &addrs_chain);
OM2_PRIVATE int32_t FreeLightweightBatchHbm(gert::Chain &chain);
OM2_PRIVATE int32_t FreeLightweightMemory(gert::Chain &chain);
OM2_PRIVATE int32_t FreeLightweightTensorMemory(gert::Chain &chain);
OM2_PRIVATE int32_t BuildLightweightRefTensor(const gert::Chain &shape_chain, const gert::Chain &data_chain,
                                              const gert::Chain &attr_chain, gert::Chain &output);
OM2_PRIVATE int32_t CopyLightweightIdentityPairs(const LightweightChainPair *pairs, size_t count);

struct Plan;
namespace multithread {
struct MultiThreadScheduleDesc;
struct MultiThreadSchedule;
}  // namespace multithread

struct OM2_PRIVATE ExecView {
  gert::Chain *chains;  // Runtime-owned global chain storage.
  // Init/Main/DeInit entries by original KernelDef index; non-registered entries are empty.
  const RunEntry *phase_entries[3];
  size_t phase_counts[3];     // Full KernelDef table sizes in Init/Main/DeInit order.
  uint64_t tensor_padding;    // Calibrated extra bytes for aligned Calc operations.
  const Plan *plan{nullptr};  // Stable selected plan; the stack ExecView itself is never retained.
  const multithread::MultiThreadSchedule *schedule{nullptr};  // Frozen instance-owned table, absent for serial.
};

struct OM2_PRIVATE Runtime {
  uint64_t log_model_id{0U};
  uint64_t log_instance_id{0U};
};
OM2_PRIVATE void TraceKernelDetails(Runtime *runtime, const char *node_name, const char *kernel_type,
                                    const gert::KernelContext *context);
OM2_PRIVATE int32_t LoadAicpuBinFile(Runtime &runtime, gert::Chain &output, const char *json_path);
OM2_PRIVATE int32_t LoadAicpuBinFile(Runtime &runtime, gert::Chain &output, gert::Chain &lease, const char *json_path);
OM2_PRIVATE int32_t LoadCustAicpuBin(Runtime &runtime, gert::Chain &output, gert::Chain &lease, const char *key);
OM2_PRIVATE int32_t ReleaseCustAicpuBin(gert::Chain &lease);
class OM2_PRIVATE Om2DynamicProgramBody;
using Exec = Om2DynamicProgramBody;

struct OM2_PRIVATE OutputInitAction {
  uint32_t slot;    // 1-based index into the model-local runtime initializer table.
  bool per_output;  // Apply the initializer to each output port instead of one chain.
  size_t chain;     // Destination chain only when slot != 0 and per_output is false.
  size_t argument;  // Initializer-specific extra parameter (for example, a fixed vector size).
};

struct OM2_PRIVATE LoadSelection;
struct OM2_PRIVATE ExecOps {
  int32_t (*create)(Runtime &, const ExecView &, Exec *&);  // Create and bind the model body; publish only on success.
  int32_t (*init)(Exec &);                                  // Run Init kernels.
  int32_t (*main)(Exec &, void *);                          // Run Main kernels with the selected stream.
  int32_t (*deinit)(Exec &);                                // Run DeInit kernels.
  int32_t (*start)(Exec &);                                 // Start optional Main workers.
  void (*stop)(Exec &);                                     // Stop optional Main workers.
  void (*destroy)(Exec *);                                  // Destroy the model body after runtime chain cleanup.
  void (*describe)(Exec &, const LoadSelection &);          // INFO-only, after Init sync and worker start.
};

enum class LoadFallbackReason : uint8_t {
  kRequestedSerial,
  kLoadMultistream,
  kModelMultistream,
  kMissingView,
  kMissingLifecycle,
  kUnsupported,
  kMissingRun,
  kMissingSubmissionRun,
  kMissingBuiltin,
  kNone,
  kLegacyModel
};
struct OM2_PRIVATE LoadSelection {
  int32_t requested_threads{1};
  size_t worker_count{0U};
  LoadFallbackReason reason{LoadFallbackReason::kLegacyModel};
};

struct OM2_PRIVATE ExecCallDef {
  size_t chain_offset;
  size_t chain_count;
  const char *node_name;
  uint32_t phase{0U};
  uint32_t kernel_index{0U};
  GeneratedArrayRef<uint32_t> members{nullptr, 0U};
};
struct OM2_PRIVATE BoundImplDef {
  uint32_t index;    // Original kernel index; direct runs use the table's compact index instead.
  uint32_t call_id;  // Index in this view's ExecBindings::calls.
  RunKernelFunc fn;
};
struct OM2_PRIVATE SparseImplDef {
  uint32_t index;     // Original kernel ID in this phase, never a compact dispatch ID.
  uint32_t call_id;   // Index in this view's calls, independent of the other view.
  uint32_t function;  // Typed function dictionary index shared by normal/debug records.
};
struct OM2_PRIVATE ExecBindings {
  GeneratedArrayRef<uint32_t> chain_ids;
  GeneratedArrayRef<ExecCallDef> calls;
  size_t arg_count;
  GeneratedArrayRef<SparseImplDef> phase_impls[3];  // Sparse records; Load binds a selected dense table.
  GeneratedArrayRef<BoundImplDef> direct_impls;     // Compact serial Main implementations, including fused groups.
  size_t private_chain_base;
  GeneratedArrayRef<BoundImplDef> debug_direct_impls{nullptr, 0U};
  GeneratedArrayRef<RunKernelFunc> normal_functions{nullptr, 0U};
  GeneratedArrayRef<RunKernelFunc> debug_functions{nullptr, 0U};
};

struct OM2_PRIVATE Plan {
  const Om2ModelDef *model;                            // Read-only model tables.
  GeneratedArrayRef<DirectRunDef> direct_runs;         // Serial Main schedule slices.
  ExecConstPlan exec_const;                            // Execution-constant validation and placement plan.
  GeneratedArrayRef<OutputInitAction> output_actions;  // Load-time initialization actions in Init then Main order.
  ExecOps exec;                                        // Model-specific execution callbacks.
  bool calibrate_tensor_padding;                       // Calibrate padding before initializing an aligned Calc body.
  const ExecBindings *bindings{nullptr};  // Optional view-specific binding tables; absent in legacy generated models.
  GeneratedArrayRef<const char *> required_builtins[3]{};  // Effective MT-only RunFunc types for N=2, 3, 4+.
  const ExecOps *debug_exec{nullptr};  // Load selects instance callbacks without mutating this Plan.
  uint32_t root_region{UINT32_MAX};
};

struct OM2_PRIVATE PlanSet {
  const Plan *serial;
  const Plan *multithread;
  const multithread::MultiThreadScheduleDesc *input;
};
extern OM2_PRIVATE const Plan kModelPlan;
extern OM2_PRIVATE const PlanSet kModelPlans;

OM2_PRIVATE int32_t InitModelBufferDataConst(gert::Chain &chain, const void *definition);
OM2_PRIVATE int32_t InitProcessLocalPointerConst(gert::Chain &chain, const void *definition);
OM2_PRIVATE int32_t InitNullPointerConst(gert::Chain &chain, const void *definition);
OM2_PRIVATE int32_t InitAicpuHostProcFuncConst(gert::Chain &chain, const void *definition);
OM2_PRIVATE int32_t InitTensorDataOffsetConst(gert::Chain &chain, const void *definition);
OM2_PRIVATE int32_t InitGertTensorDataConst(gert::Chain &chain, const void *definition);
OM2_PRIVATE int32_t InitTensorDataObjectConst(gert::Chain &chain, const void *definition);
OM2_PRIVATE int32_t InitGertTensorConst(gert::Chain &chain, const void *definition);

}  // namespace om2
#endif  // OM2_DYN_RUNTIME_API_H_
