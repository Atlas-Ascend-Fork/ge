/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef OM2_DYN_RUNTIME_DETAIL_H_
#define OM2_DYN_RUNTIME_DETAIL_H_

#include "runtime/om2_dyn_runtime_internal.h"
#include <map>
#include <array>
#include <type_traits>
#include "base/registry/op_impl_space_registry_v2.h"
#include "exe_graph/runtime/compute_node_info.h"
#include "exe_graph/runtime/context_extend.h"
#include "exe_graph/runtime/continuous_vector.h"
#include "base/runtime/runtime_attrs_def.h"
#include "register/kernel_registry.h"

namespace ge {
class CustomOpRegistry;
}  // namespace ge

namespace gert {
class ModelDesc {
 public:
  void SetSpaceRegistries(OpImplSpaceRegistryV2Array *space_registries) {
    space_registries_ = space_registries;
  }
  void SetFileConstantWeightDir(const ge::char_t *file_constant_weight_dir) {
    file_constant_weight_dir_ = file_constant_weight_dir;
  }

 private:
  OpImplSpaceRegistryV2Array *space_registries_;
  const ge::char_t *file_constant_weight_dir_;
};

}  // namespace gert

namespace om2 {
class OM2_PRIVATE StreamNotifyResources {
 public:
  ~StreamNotifyResources();

  aclError Initialize(const size_t stream_num, const size_t notify_num, const size_t event_num);

  aclError BindRunStream(aclrtStream stream);

  gert::TypedContinuousVector<aclrtStream> *Streams() const;

  gert::TypedContinuousVector<aclrtNotify> *Notifies() const;

  gert::TypedContinuousVector<aclrtEvent> *Events() const;

  aclError Synchronize() const;

  aclrtStream LoadStream() const {
    return load_stream_;
  }

  // Caller synchronizes before releasing chains that can retain asynchronous task data.
  // Null-initialized slots also make partial creation failures safe to clean up.
  void Release();

 private:
  template <typename T>
  static std::unique_ptr<uint8_t[]> CreateVector(const size_t count);

  aclrtStream load_stream_{nullptr};
  std::unique_ptr<uint8_t[]> streams_;
  std::unique_ptr<uint8_t[]> notifies_;
  std::unique_ptr<uint8_t[]> events_;
};

struct OM2_PRIVATE RuntimeImpl : Runtime {
#if defined(OM2_RUNTIME_HAS_MT)
  // Declared before every borrower, so it is constructed first and released last.
  std::unique_ptr<SelectedPlan> selected_plan_;
  explicit RuntimeImpl(std::unique_ptr<SelectedPlan> selected);
#endif
  explicit RuntimeImpl(const Plan &plan);

  ~RuntimeImpl();

  OM2_COLD_NOINLINE aclError Load(const GertModelLoadConfig &config);

  OM2_COLD_NOINLINE aclError InitializeSelectedExec(bool log_assignment);

  inline aclError PrepareRunStream(aclrtStream stream);

  aclError RunAsync(aclrtStream stream, const GertModelRunConfig &config, const bool is_async = true);

  aclError Run(const GertModelRunConfig &config);

  OM2_COLD_NOINLINE aclError Destroy();

  void StopExec();

  ExecView ExecutionView();

  enum class State { kCreated, kLoaded, kFailed, kDestroyed };
  static_assert(std::is_same<RunKernelFunc, gert::KernelRegistry::KernelFunc>::value,
                "Kernel registry entry signature changed");
  static_assert(sizeof(TensorConstDef::origin_dims) / sizeof(int64_t) == gert::Shape::kMaxDimNum &&
                    sizeof(TensorConstDef::storage_dims) / sizeof(int64_t) == gert::Shape::kMaxDimNum,
                "Tensor constant shape capacity differs from the SDK");
  static_assert(std::is_standard_layout<Plan>::value && std::is_trivially_copyable<Plan>::value,
                "Plan must remain plain data");
  static_assert(std::is_standard_layout<ExecView>::value && std::is_trivially_copyable<ExecView>::value,
                "Exec view must remain plain data");

  struct KernelEntry {
    const gert::KernelRegistry::KernelFuncs *funcs{nullptr};
    gert::KernelContext *context{nullptr};
  };

#if defined(OM2_RUNTIME_AICPU)
  struct CustAicpuBinResource {
    aclrtBinHandle handle{nullptr};
    aclrtContext owner_context{nullptr};
    gert::Chain *output_chain{nullptr};
    aclError Release();
  };

#endif

  inline aclError ValidateRunConfig(const GertModelRunConfig &config, aclrtStream stream);

  OM2_COLD_NOINLINE aclError InitSerializedResources();

  // om2动态当前限制：当前 pbody 直接依赖内部 base/registry/op_impl_space_registry_v2.h，
  // 构造 OpImplSpaceRegistryV2 并加载算子实现 SO；后续需重新设计 registry 的获取边界。
  // SpaceRegistry 加载后续移至 executor，复用 RT2 进程级 SO 内容去重及统一生命周期管理；
  // pbody 使用 executor 准备好的 registry，避免各模型和 pbody 实例重复处理 SO 加载。
  OM2_COLD_NOINLINE aclError BuildSpaceRegistries(const SharedLibraryView *so_data, const size_t so_count);

  static OM2_COLD_NOINLINE aclError RestoreCustomOpBinaries(const KernelBinaryView *binaries,
                                                            const size_t binary_count);

  aclError ResolveKernelFuncs(const KernelArrayRef &defs);

  aclError BindLoadValues(const ParsedLoadConfig &config);

  void BindRunValues(const ParsedRunConfig &config);

  void ClearRunValues();

  GeneratedArrayRef<uint32_t> Ports(const PortRange &range) const;

  struct ContextSlot {
    size_t offset;
    size_t extend_offset;
  };

  static bool AlignContextSize(size_t size, size_t alignment, size_t &aligned);

  aclError InitTensorPaddingSize();

  uint64_t tensor_padding_size_ = 0U;

  OM2_COLD_NOINLINE aclError InitContexts(const KernelArrayRef &defs, uint32_t phase);

  OM2_COLD_NOINLINE void ReleaseValues();

  State state_{State::kCreated};
  bool init_completed_{false};
  std::unique_ptr<uint8_t[]> model_desc_holder_;
  std::vector<std::unique_ptr<uint8_t[]>> compute_node_info_holders_;
  StreamNotifyResources stream_notify_resources_;
  std::array<std::unique_ptr<uint8_t[]>, 3U> context_arenas_;
  std::vector<const gert::ComputeNodeInfo *> compute_node_infos_;
  gert::ModelDesc *model_desc_{nullptr};
  void *run_stream_{nullptr};
  aclrtStream sync_run_stream_{nullptr};
  void *instance_handle_{nullptr};
  uint64_t model_id_{0U};
  uint64_t session_id_{0U};
  gert::OuterWeightMem outer_weight_mem_{nullptr, 0U};
  gert::OpImplSpaceRegistryV2Array registries_{};
  std::shared_ptr<ge::CustomOpRegistry> custom_op_registry_;
  std::map<std::string, const gert::KernelRegistry::KernelFuncs *> kernel_funcs_;
  std::map<std::string, KernelEntry> kernels_;
#if defined(OM2_RUNTIME_AICPU)
  std::map<std::string, aclrtBinHandle> aicpu_bin_handles_;
  std::map<gert::Chain *, CustAicpuBinResource> cust_aicpu_bin_resources_;
#endif

  BinaryBindings binaries_;
  ExecConstants exec_constants_;
  std::vector<gert::Chain> chains_;
  const Plan &plan_;
  const ExecOps *exec_ops_;
  LoadSelection load_selection_;
  const Om2ModelDef &kOm2Model;
  Exec *exec_{nullptr};
  std::array<std::vector<RunEntry>, 3U> run_entries_;
  aclError CreateContextOutput(const KernelDef &def);

  OM2_COLD_NOINLINE aclError InitGeneratedOutputs();

  OM2_COLD_NOINLINE aclError InitGeneratedPhaseOutputs(bool is_main, size_t &cursor);

  aclError InitOutputAction(const OutputInitAction &action, const KernelDef &kernel);

 private:
  aclError BindLoadStreams();
  aclError BindLoadExternalResources(void *external_allocators);
  aclError BindLoadRegistries();

  aclError BindLoadSession(void *rt_session);
  bool AssignContextSlot(const KernelArrayRef &defs, size_t index, std::vector<ContextSlot> &slots,
                         size_t &arena_size) const;
  aclError PlanContextSlots(const KernelArrayRef &defs, uint32_t phase, std::vector<ContextSlot> &slots,
                            size_t &arena_size) const;
  aclError ConstructKernelContext(const KernelDef &def, const ContextSlot &slot, uint8_t *storage, RunEntry &run_entry);
};

OM2_PRIVATE inline RuntimeImpl &AsRuntime(Runtime &runtime) {
  return static_cast<RuntimeImpl &>(runtime);
}
}  // namespace om2
#endif
