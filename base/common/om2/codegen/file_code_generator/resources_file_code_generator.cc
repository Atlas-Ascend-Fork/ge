/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "common/om2/codegen/file_code_generator/resources_file_code_generator.h"

#include "common/om2/codegen/task_code_builder/task_code_builder.h"

namespace ge {

MethodDef *ResourcesFileCodeGenerator::BuildOm2ModelConstructor(const Om2CodegenModel &codegen_model) {
  auto bin_files = ast_.Var("const char **", "bin_files");
  auto bin_data = ast_.Var("const void **", "bin_data");
  auto bin_size = ast_.Var("uint64_t *", "bin_size");
  auto bin_num = ast_.Var("size_t", "bin_num");
  auto constants = ast_.Var("void **", "constants");
  auto var_context = ast_.Var("const GertModelVarContext *", "var_context");
  auto work_ptr = ast_.Var("void *", "work_ptr");
  auto session_id = ast_.Var("uint64_t *", "session_id");
  auto model_id = ast_.Var("uint32_t", "model_id");
  auto instance_handle = ast_.Var("void *", "instance_handle");
  auto callbacks = ast_.Var("const GertModelLoadCallbacks *", "callbacks");
  auto i = ast_.Var("size_t", "i");
  std::vector<BodyItem> body = {
      ast_.For(ast_.VarDecl(i, 0), i < bin_num, ast_.PreInc(i),
               {
                   ast_.Assign(bin_info_map_[ast_.ToStr(bin_files[i])], {bin_data[i], bin_size[i]}),
               }),
  };
  const auto &runtime = codegen_model.runtime;
  if (runtime.kernel_bin_num > 0U) {
    (void)body.emplace_back(bin_ids_.Resize(runtime.kernel_bin_num));
    (void)body.emplace_back(bin_handles_.Resize(runtime.kernel_bin_num));
    (void)body.emplace_back(func_handles_.Resize(runtime.kernel_bin_num));
  }
  if (runtime.stream_num > 0U) {
    (void)body.emplace_back(stream_list_.Resize(runtime.stream_num));
  }
  if (runtime.notify_num > 0U) {
    (void)body.emplace_back(notify_list_.Resize(runtime.notify_num));
  }
  if (runtime.event_num > 0U) {
    (void)body.emplace_back(event_list_.Resize(runtime.event_num));
  }
  if (runtime.label_num > 0U) {
    (void)body.emplace_back(label_list_.Resize(runtime.label_num));
  }
  (void)body.emplace_back(ast_.Call("OM2_LOGD", {ast_.Str("Om2Model created")}));
  return ast_.DefineMethod(
      "Om2Model", "Om2Model",
      {bin_files, bin_data, bin_size, bin_num, constants, var_context, work_ptr, session_id, model_id, instance_handle,
       callbacks},
      "",
      {ast_.MemberInit("constants_", constants), ast_.MemberInit("var_context_", var_context),
       ast_.MemberInit("model_handle_", nullptr), ast_.MemberInit("total_dev_mem_ptr_", work_ptr),
       ast_.MemberInit("owns_total_dev_mem_", false), ast_.MemberInit("session_id_", session_id),
       ast_.MemberInit("model_id_", model_id), ast_.MemberInit("instance_handle_", instance_handle),
       ast_.MemberInit("callbacks_", ast_.Deref(callbacks)), ast_.MemberInit("kernel_id_", 0),
       ast_.MemberInit("session_scope_mem_ptr_", nullptr), ast_.MemberInit("is_external_rt_model_", false),
       ast_.MemberInit("is_external_streams_", false), ast_.MemberInit("is_external_notifies_", false),
       ast_.MemberInit("is_external_events_", false), ast_.MemberInit("is_external_labels_", false),
       // 流绑定标记必须有初始值：InitResources 在绑定流之前失败时，ReleaseResources 会读取它
       ast_.MemberInit("is_stream_list_bind_", false)},
      body);
}

MethodDef *ResourcesFileCodeGenerator::BuildOm2ModelDestructor() const {
  return ast_.DefineMethod("Om2Model", "~Om2Model", {}, "",
                           {
                               ast_.Call("OM2_LOGD", {ast_.Str("~Om2Model")}),
                               ast_.IgnoreOutput(ast_.Call("ReleaseResources", {})),
                           });
}

MethodDef *ResourcesFileCodeGenerator::BuildInitResourcesMethod(
    const Om2CodegenModel &codegen_model, const std::vector<TaskCodeBuilderPtr> &task_code_builders) {
  const auto priority = ast_.Var("int32_t", "priority");
  const auto reuse_zero_copy = ast_.Var("uint64_t", "reuse_zero_copy");
  const auto input_fusion_size = ast_.Var("uint64_t", "input_fusion_size");
  auto external_resources = ast_.Var("const GertModelExternalResources &", "external_resources");

  const auto var_slot_num = ast_.Var("const uint32_t", "var_slot_num");
  std::vector<BodyItem> body = {
      ast_.Call("OM2_LOGI", {ast_.Str("InitResources begin")}),
      ast_.BlankLine(),
  };
  // 变量准备整体在 SO 内完成：解析地址、格式与数据类型转换、变量间拷贝、填出运行期地址表。
  // 与 <model>_var_mgr.cpp 的生成同判据：无变量时那个文件不生成、gert::var_mgr 的两个入口
  // 无定义，发射调用点即链接失败，故整段裁掉（文件头的入口声明由 GenerateResourcesSource
  // 以同一判据裁剪）。此时 var_addrs_ 保持默认构造的空 vector，DispatchOpContext 拿到的
  // data() 为 nullptr，与 resize(0) 的结果等价。
  if (HasVariables(codegen_model.var_fixup)) {
    const auto prepare_vars =
        ast_.Call("::gert::var_mgr::PrepareVars", {var_context_, var_addrs_.Data(), var_slot_num});
    (void)body.emplace_back(ast_.VarDecl(var_slot_num, ast_.Call("::gert::var_mgr::GetSlotNum", {})));
    (void)body.emplace_back(var_addrs_.Attr("resize")({var_slot_num, nullptr}));
    (void)body.emplace_back(
        ast_.If(prepare_vars != "ACL_SUCCESS",
                {ast_.Call("OM2_LOGE", {ast_.Str("model_id=%u, InitResources: PrepareVars failed"), model_id_}),
                 ast_.Return("ACL_ERROR_FAILURE")}));
    (void)body.emplace_back(ast_.BlankLine());
  }
  BuildInitWorkMemory(body, reuse_zero_copy);
  BuildInitStepIdMemory(body);
  const auto &runtime = codegen_model.runtime;
  BuildInitSessionScopeMemory(body, runtime);
  BuildInitTsMemory(body, runtime);
  BuildInitModelHandle(body, external_resources, codegen_model.model_name);
  BuildInitOverflowAddr(body);
  (void)body.emplace_back(ast_.BlankLine());
  (void)body.emplace_back(ast_.Comment("3. 创建其他资源"));
  BuildInitStreamResources(body, runtime, external_resources, priority);
  BuildInitHcclFollowStreamResources(body, runtime, priority);
  BuildInitNotifyResources(body, runtime, external_resources);
  BuildInitEventResources(body, runtime, external_resources);
  BuildInitLabelResources(body, runtime, external_resources);
  for (const auto &task_code_builder : task_code_builders) {
    GE_ASSERT_NOTNULL(task_code_builder);
    GE_ASSERT_SUCCESS(task_code_builder->RenderInitResource(body));
  }
  // 输入合并拷贝的加载期规划与 pinned 暂存预留：内部所有失败路径均为禁用合并并告警，不阻断加载。
  // 零拷贝内存复用模式先落成员，供运行期入口拒检使用。
  if (EmitHostInputCode(codegen_model)) {
    (void)body.emplace_back(ast_.Assign(ast_.Var("", "is_reuse_zero_copy_"), reuse_zero_copy != 0U));
    (void)body.emplace_back(ast_.IgnoreOutput(ast_.Call("InitInputMergeBuffers", {input_fusion_size})));
  }
  // Init() 申请 Host/Device 参数主块（含 reserved 段），失败必须阻断加载，否则后续会用未分配的
  // device args 继续下沉任务。生成 OM2_CHK_STATUS(args_table_.Init())，失败即返回错误码。
  (void)body.emplace_back(ChkStatus(args_table_.Attr("Init")()));
  (void)body.emplace_back(ChkStatus(args_table_.Attr("ResolveActiveBases")(total_dev_mem_ptr_)));
  if (codegen_model.args_table.has_reserved_args_table) {
    // X1：工作区就绪后记录当前 FM 基址，作为 TensorRefreshSource::FeatureMap 的运行期取址基准。
    // 后续 RefreshFeatureMap 成功时同步更新。
    (void)body.emplace_back(
        ast_.Assign(ast_.Var("", "fm_base_current_"), ast_.ReinterpretCast("uintptr_t", total_dev_mem_ptr_)));
  }
  (void)body.emplace_back(ast_.Call("OM2_LOGI", {ast_.Str("InitResources done")}));
  (void)body.emplace_back(ast_.Return("ACL_SUCCESS"));
  std::vector<VarRef> init_resources_params = {priority, reuse_zero_copy, external_resources};
  if (EmitHostInputCode(codegen_model)) {
    init_resources_params.push_back(input_fusion_size);
  }
  return ast_.DefineMethod("Om2Model", "InitResources", init_resources_params, "aclError", body);
}

MethodDef *ResourcesFileCodeGenerator::BuildGetStreamListMethod() const {
  auto streams = ast_.Var("aclrtStream **", "streams");
  auto stream_num = ast_.Var("uint64_t *", "stream_num");
  std::vector<BodyItem> body = {
      ast_.Assign(ast_.Deref(streams), stream_list_.Data()),
      ast_.Assign(ast_.Deref(stream_num), ast_.StaticCast("uint64_t", stream_list_.Size())),
  };
  return ast_.DefineMethod("Om2Model", "GetStreamList", {streams, stream_num}, "void", body);
}

void ResourcesFileCodeGenerator::BuildInitStreamResources(std::vector<BodyItem> &body,
                                                          const RuntimeResourceSemantic &runtime,
                                                          const VarRef &external_resources, const VarRef &priority) {
  if (runtime.stream_num == 0U) {
    return;
  }
  (void)body.emplace_back(ast_.Comment("创建下沉Stream并绑定模型"));
  auto ext_i = ast_.Var("size_t", "ext_i");
  auto ext_streams = external_resources.Attr("external_streams");
  auto ext_stream_num = external_resources.Attr("external_stream_num");
  std::vector<BodyItem> ext_items = {
      ast_.If(ext_stream_num != stream_list_.Size(),
              {ast_.Call("OM2_LOGE", {ast_.Str("external_stream_num mismatch, expected %zu, got %lu"),
                                      stream_list_.Size(), ext_stream_num}),
               ast_.Return("ACL_ERROR_FAILURE")}),
      ast_.For(ast_.VarDecl(ext_i, 0), ext_i < ext_stream_num, ast_.PreInc(ext_i),
               {ast_.Assign(stream_list_[ext_i], ext_streams[ext_i])}),
      ast_.Assign(is_external_streams_, true),
  };
  std::vector<BodyItem> create_items;
  for (uint32_t i = 0U; i < runtime.stream_num; ++i) {
    const auto stream_flag = ast_.Var("uint32_t", "stream" + std::to_string(i) + "_flag");
    (void)create_items.emplace_back(ast_.VarDecl(stream_flag, runtime.stream_flag_values[i]));
    (void)create_items.emplace_back(ChkRt(RtStreamCreateWithFlags(stream_list_[i].Addr(), priority, stream_flag)));
  }
  (void)body.emplace_back(ast_.If(ext_stream_num != ast_.UInt(0U), ext_items, create_items));
  for (uint32_t i = 0U; i < runtime.stream_num; ++i) {
    const auto bind_flag = ast_.Var("auto", "bind" + std::to_string(i) + "_flag");
    (void)body.emplace_back(ast_.VarDecl(bind_flag, runtime.bind_flag_values[i]));
    (void)body.emplace_back(ChkStatus(AclmdlRIBindStream(model_handle_, stream_list_[i], bind_flag)));
  }
  (void)body.emplace_back(ast_.Assign(is_stream_list_bind_, true));
}

void ResourcesFileCodeGenerator::BuildInitHcclFollowStreamResources(std::vector<BodyItem> &body,
                                                                    const RuntimeResourceSemantic &runtime,
                                                                    const VarRef &priority) {
  if (runtime.hccl_follow_stream_counts.empty()) {
    return;
  }
  auto main_stream_to_count = ast_.Var("const auto &", "main_stream_to_count");
  auto follows = ast_.Var("auto &", "follows");
  auto i = ast_.Var("uint32_t", "i");
  auto flag = ast_.Var("uint32_t", "flag");
  (void)body.emplace_back(ast_.RangeFor(
      main_stream_to_count, ast_.Var("", "main_stream_id_to_follow_stream_count"),
      {
          ast_.VarDecl(follows, main_follow_stream_mapping_[main_stream_to_count.Attr("first")]),
          follows.Resize(main_stream_to_count.Attr("second")),
          ast_.For(ast_.VarDecl(i, ast_.UInt(0U)), i < main_stream_to_count.Attr("second"), ast_.PostInc(i),
                   {
                       ast_.VarDecl(flag, ast_.Var("", "RT_STREAM_PERSISTENT") | ast_.Var("", "RT_STREAM_FORCE_COPY") |
                                              ast_.Var("", "RT_STREAM_OVERFLOW")),
                       ChkRt(RtStreamCreateWithFlags(follows[i].Addr(), priority, flag)),
                       ChkStatus(AclmdlRIBindStream(model_handle_, follows[i], "ACL_MODEL_STREAM_FLAG_DEFAULT")),
                   }),
          ast_.Call("OM2_LOGI",
                    {ast_.Str("model_id=%u, InitResources: created %u hccl follow streams for main stream %u"),
                     model_id_, main_stream_to_count.Attr("second"), main_stream_to_count.Attr("first")}),
      }));
}

void ResourcesFileCodeGenerator::BuildInitNotifyResources(std::vector<BodyItem> &body,
                                                          const RuntimeResourceSemantic &runtime,
                                                          const VarRef &external_resources) {
  if (runtime.notify_num == 0U) {
    return;
  }
  (void)body.emplace_back(ast_.Comment("创建Notify"));
  auto ext_i = ast_.Var("size_t", "ext_i");
  auto ext_notifies = external_resources.Attr("external_notifies");
  auto ext_notify_num = external_resources.Attr("external_notify_num");
  std::vector<BodyItem> ext_items = {
      ast_.If(ext_notify_num != notify_list_.Size(),
              {ast_.Call("OM2_LOGE", {ast_.Str("external_notify_num mismatch, expected %zu, got %lu"),
                                      notify_list_.Size(), ext_notify_num}),
               ast_.Return("ACL_ERROR_FAILURE")}),
      ast_.For(ast_.VarDecl(ext_i, 0), ext_i < ext_notify_num, ast_.PreInc(ext_i),
               {ast_.Assign(notify_list_[ext_i], ext_notifies[ext_i])}),
      ast_.Assign(is_external_notifies_, true),
  };
  auto i = ast_.Var("size_t", "i");
  std::vector<BodyItem> create_items = {
      ast_.For(ast_.VarDecl(i, 0), i < runtime.notify_num, ast_.PreInc(i),
               {ChkStatus(AclrtCreateNotify(notify_list_[i].Addr(), "ACL_NOTIFY_DEVICE_USE_ONLY"))}),
  };
  (void)body.emplace_back(ast_.If(ext_notify_num != ast_.UInt(0U), ext_items, create_items));
}

void ResourcesFileCodeGenerator::BuildInitEventResources(std::vector<BodyItem> &body,
                                                         const RuntimeResourceSemantic &runtime,
                                                         const VarRef &external_resources) {
  if (runtime.event_num == 0U) {
    return;
  }
  (void)body.emplace_back(ast_.Comment("创建Event"));
  auto ext_i = ast_.Var("size_t", "ext_i");
  auto ext_events = external_resources.Attr("external_events");
  auto ext_event_num = external_resources.Attr("external_event_num");
  std::vector<BodyItem> ext_items = {
      ast_.If(ext_event_num != event_list_.Size(),
              {ast_.Call("OM2_LOGE", {ast_.Str("external_event_num mismatch, expected %zu, got %lu"),
                                      event_list_.Size(), ext_event_num}),
               ast_.Return("ACL_ERROR_FAILURE")}),
      ast_.For(ast_.VarDecl(ext_i, 0), ext_i < ext_event_num, ast_.PreInc(ext_i),
               {ast_.Assign(event_list_[ext_i], ext_events[ext_i])}),
      ast_.Assign(is_external_events_, true),
  };
  auto i = ast_.Var("size_t", "i");
  std::vector<BodyItem> create_items = {
      ast_.For(
          ast_.VarDecl(i, 0), i < runtime.event_num, ast_.PreInc(i),
          {ChkStatus(AclrtCreateEventWithFlag(
              event_list_[i].Addr(), "ACL_EVENT_SYNC | ACL_EVENT_CAPTURE_STREAM_PROGRESS | ACL_EVENT_TIME_LINE"))}),
  };
  (void)body.emplace_back(ast_.If(ext_event_num != ast_.UInt(0U), ext_items, create_items));
}

void ResourcesFileCodeGenerator::BuildInitLabelResources(std::vector<BodyItem> &body,
                                                         const RuntimeResourceSemantic &runtime,
                                                         const VarRef &external_resources) {
  if (runtime.label_num == 0U) {
    return;
  }
  (void)body.emplace_back(ast_.Comment("创建Label"));
  auto ext_i = ast_.Var("size_t", "ext_i");
  auto ext_labels = external_resources.Attr("external_labels");
  auto ext_label_num = external_resources.Attr("external_label_num");
  std::vector<BodyItem> ext_items = {
      ast_.If(ext_label_num != label_list_.Size(),
              {ast_.Call("OM2_LOGE", {ast_.Str("external_label_num mismatch, expected %zu, got %lu"),
                                      label_list_.Size(), ext_label_num}),
               ast_.Return("ACL_ERROR_FAILURE")}),
      ast_.For(ast_.VarDecl(ext_i, 0), ext_i < ext_label_num, ast_.PreInc(ext_i),
               {ast_.Assign(label_list_[ext_i], ext_labels[ext_i])}),
      ast_.Assign(is_external_labels_, true),
  };
  auto i = ast_.Var("size_t", "i");
  std::vector<BodyItem> create_items = {
      ast_.For(ast_.VarDecl(i, 0), i < runtime.label_num, ast_.PreInc(i),
               {ChkStatus(AclrtCreateLabel(label_list_[i].Addr()))}),
  };
  (void)body.emplace_back(ast_.If(ext_label_num != ast_.UInt(0U), ext_items, create_items));
}

void ResourcesFileCodeGenerator::BuildInitWorkMemory(std::vector<BodyItem> &body, const VarRef &reuse_zero_copy) {
  const auto required_work_size = ast_.Var("size_t", "required_work_size");
  const auto model_work_size = ast_.Var("size_t", "kModelWorkSize");
  const auto model_zero_copy_size = ast_.Var("size_t", "kModelZeroCopySize");
  (void)body.emplace_back(
      ast_.Call("OM2_LOGI", {ast_.Str("model_id=%u, InitResources: work_ptr=%p, work_size=%zu, zero_copy_size=%zu"),
                             model_id_, total_dev_mem_ptr_, model_work_size, model_zero_copy_size}));
  (void)body.emplace_back(ast_.VarDecl(required_work_size, model_work_size));
  (void)body.emplace_back(
      ast_.If(reuse_zero_copy != 0U, {ast_.Assign(required_work_size, model_work_size - model_zero_copy_size)}));
  (void)body.emplace_back(ast_.If(
      total_dev_mem_ptr_ != nullptr,
      {ast_.Call("OM2_LOGI",
                 {ast_.Str("model_id=%u, InitResources: use external work_ptr=%p"), model_id_, total_dev_mem_ptr_})}));
  (void)body.emplace_back(
      ast_.If((total_dev_mem_ptr_ == nullptr) && (required_work_size != 0U),
              {ast_.Call("OM2_LOGI", {ast_.Str("model_id=%u, InitResources: prepare work_ptr allocation, "
                                               "work_size=%zu, zero_copy_size=%zu, malloc_size=%zu"),
                                      model_id_, model_work_size, model_zero_copy_size, required_work_size}),
               ChkStatus(AclrtMallocHelper(total_dev_mem_ptr_.Addr(), required_work_size, "RT_MEMORY_HBM", 0U)),
               ast_.Assign(owns_total_dev_mem_, true)}));
}

void ResourcesFileCodeGenerator::BuildInitStepIdMemory(std::vector<BodyItem> &body) {
  (void)body.emplace_back(ast_.BlankLine());
  (void)body.emplace_back(ast_.Comment("Allocate stepId memory"));
  (void)body.emplace_back(
      ChkStatus(AclrtMallocHelper(step_id_dev_addr_.Addr(), ast_.Sizeof("uint64_t"), "RT_MEMORY_HBM", 0U)));
  (void)body.emplace_back(
      ChkStatus(AclrtMemset(step_id_dev_addr_, ast_.Sizeof("uint64_t"), 0, ast_.Sizeof("uint64_t"))));
  (void)body.emplace_back(ast_.Call("OM2_LOGI", {ast_.Str("model_id=%u, InitResources: stepId mem allocated, addr=%p"),
                                                 model_id_, step_id_dev_addr_}));
}

void ResourcesFileCodeGenerator::BuildInitSessionScopeMemory(std::vector<BodyItem> &body,
                                                             const RuntimeResourceSemantic &runtime) {
  const uint64_t ss_key = kSessionScopeMemoryMask | RT_MEMORY_HBM;
  const auto ss_it = runtime.memory_infos.find(ss_key);
  if (ss_it == runtime.memory_infos.end() || ss_it->second.memory_size <= 0) {
    return;
  }
  (void)body.emplace_back(ast_.BlankLine());
  (void)body.emplace_back(ast_.Comment("Allocate session scope memory"));
  (void)body.emplace_back(ChkStatus(AclrtMalloc(
      session_scope_mem_ptr_.Addr(), static_cast<int64_t>(ss_it->second.memory_size), "ACL_MEM_MALLOC_HUGE_FIRST")));
}

void ResourcesFileCodeGenerator::BuildInitTsMemory(std::vector<BodyItem> &body,
                                                   const RuntimeResourceSemantic &runtime) {
  if (runtime.ts_block_sizes.empty()) {
    return;
  }
  auto block_size = ast_.Var("uint64_t", "size");
  auto ts_mem = ast_.Var("void *", "ts_mem");
  (void)body.emplace_back(ast_.BlankLine());
  (void)body.emplace_back(ast_.Comment("Allocate TS memory blocks, block sizes come from kTsMemBlockSizes"));
  (void)body.emplace_back(ast_.RangeFor(
      block_size, ast_.Var("", "kTsMemBlockSizes"),
      {ast_.VarDecl(ts_mem, nullptr), ChkStatus(AclrtMallocHelper(ts_mem.Addr(), block_size, "RT_MEMORY_TS", 0U)),
       ts_mem_ptrs_.PushBack(ts_mem)}));
}

void ResourcesFileCodeGenerator::BuildInitModelHandle(std::vector<BodyItem> &body, const VarRef &external_resources,
                                                      const std::string &model_name) {
  (void)body.emplace_back(ast_.BlankLine());
  (void)body.emplace_back(ast_.Comment("1. 创建 model"));
  (void)body.emplace_back(ast_.If(external_resources.Attr("external_rt_model") != nullptr,
                                  {ast_.Assign(model_handle_, external_resources.Attr("external_rt_model")),
                                   ast_.Assign(is_external_rt_model_, true)},
                                  {ChkStatus(AclmdlRIBuildBegin(model_handle_.Addr(), 0))}));
  (void)body.emplace_back(ChkStatus(AclmdlRISetName(model_handle_, ast_.Str(model_name))));
}

void ResourcesFileCodeGenerator::BuildInitOverflowAddr(std::vector<BodyItem> &body) {
  (void)body.emplace_back(ast_.BlankLine());
  (void)body.emplace_back(ast_.Comment("2. 获取overflow地址"));
  (void)body.emplace_back(ast_.Assign(overflow_addr_, nullptr));
  (void)body.emplace_back(ChkStatusIgnoreNotSupport(AclrtCtxGetFloatOverflowAddr(overflow_addr_.Addr())));
}

DeclNode *ResourcesFileCodeGenerator::BuildTsMemBlockSizesDecl(const RuntimeResourceSemantic &runtime) const {
  std::vector<Arg> block_sizes;
  for (const auto block_size : runtime.ts_block_sizes) {
    (void)block_sizes.push_back(Arg(ast_.ULong(block_size)));
  }
  return ast_.Field("constexpr uint64_t", "kTsMemBlockSizes[]", ast_.InitList(block_sizes));
}

void ResourcesFileCodeGenerator::BuildReleaseTsMemory(std::vector<BodyItem> &body,
                                                      const RuntimeResourceSemantic &runtime) {
  if (runtime.ts_block_sizes.empty()) {
    return;
  }
  auto i = ast_.Var("size_t", "i");
  (void)body.emplace_back(ast_.For(ast_.VarDecl(i, 0), i < ts_mem_ptrs_.Size(), ast_.PostInc(i),
                                   {ast_.If(ts_mem_ptrs_[i] != nullptr, {ChkStatus(AclrtFree(ts_mem_ptrs_[i]))})}));
}

MethodDef *ResourcesFileCodeGenerator::BuildReleaseResourcesMethod(const Om2CodegenModel &codegen_model) {
  std::vector<BodyItem> body = {
      ast_.Call("OM2_LOGI", {ast_.Str("ReleaseResources begin")}),
  };
  if (EmitHostInputCode(codegen_model)) {
    // host 暂存区不被 device 侧资源引用：先于任何可能提前返回的销毁操作释放，保证失败路径不泄漏
    (void)body.emplace_back(ast_.IgnoreOutput(ast_.Call("ReleaseInputMergeBuffer", {})));
  }
  const auto &runtime = codegen_model.runtime;
  if (runtime.has_hccl) {
    BuildReleaseResourcesMethodForHccl(body);
  }
  if (runtime.label_num > 0U) {
    auto label = ast_.Var("auto", "label");
    auto destroy_label = ast_.If(label != nullptr, {ChkStatus(AclrtDestroyLabel(label))});
    (void)body.emplace_back(ast_.If(!is_external_labels_, {ast_.RangeFor(label, label_list_, {destroy_label})}));
  }
  if (runtime.event_num > 0U) {
    auto event = ast_.Var("auto", "event");
    auto destroy_event = ast_.If(event != nullptr, {ChkStatus(AclrtDestroyEvent(event))});
    (void)body.emplace_back(ast_.If(!is_external_events_, {ast_.RangeFor(event, event_list_, {destroy_event})}));
  }
  if (runtime.notify_num > 0U) {
    auto notify = ast_.Var("auto", "notify");
    auto destroy_notify = ast_.If(notify != nullptr, {ChkStatus(AclrtDestroyNotify(notify))});
    (void)body.emplace_back(ast_.If(!is_external_notifies_, {ast_.RangeFor(notify, notify_list_, {destroy_notify})}));
  }
  if (runtime.stream_num > 0U) {
    auto stream = ast_.Var("auto", "stream");
    auto unbind_stream = ChkStatus(AclmdlRIUnbindStream(model_handle_, stream));
    (void)body.emplace_back(ast_.If(is_stream_list_bind_, {ast_.RangeFor(stream, stream_list_, {unbind_stream})}));
    auto destroy_stream = ast_.If(stream != nullptr, {ChkStatus(AclrtDestroyStream(stream))});
    (void)body.emplace_back(ast_.If(!is_external_streams_, {ast_.RangeFor(stream, stream_list_, {destroy_stream})}));
  }
  if (runtime.kernel_bin_num > 0U) {
    auto i = ast_.Var("size_t", "i");
    auto need_unload = ast_.Var("uint8_t", "need_unload");
    (void)body.emplace_back(ast_.For(
        ast_.VarDecl(i, 0), i < bin_handles_.Size(), ast_.PostInc(i),
        {
            ChkStatus(ast_.Call("callbacks_.lock_bin_handle_store", {})),
            MakeGuard("bin_lock_guard",
                      ast_.Lambda({LambdaCaptureSpec{"this", LambdaCaptureSpec::Kind::kByValue}},
                                  {ast_.IgnoreOutput(ast_.Call("callbacks_.unlock_bin_handle_store", {}))})),
            ast_.VarDecl(need_unload, 0),
            ChkStatus(ast_.Call("callbacks_.release_bin_handle_from_store", {bin_ids_[i].CStr(), need_unload.Addr()})),
            ast_.If(need_unload != 0, {ChkStatus(AclrtBinaryUnLoad(bin_handles_[i]))}),
        }));
  }
  BuildReleaseResourcesMethodForControlTask(body, runtime);
  auto i = ast_.Var("int", "i");
  // 句柄创建之前 InitResources 可能已经失败，此时句柄为空，不能销毁
  (void)body.emplace_back(ast_.If((!is_external_rt_model_) && (model_handle_ != nullptr),
                                  {ChkStatus(AclmdlRIDestroy(model_handle_)), ast_.Assign(model_handle_, nullptr)}, {},
                                  false));
  if (codegen_model.args_table.has_reserved_args_table) {
    // U2：设备已结束对参数的引用（RI 模型已销毁），此时清理 Callback 任务状态。
    // 逐元素逆序析构 CustomTaskState：context_holder 先销毁（解除 Tensor 与 Handler 槽位引用），
    // 再由 Om2ArgsHandlerDeleter 调用按值缓存的 destroy_args_handler 交回 GE 销毁。
    // 必须早于下方 dev_dynamic_mem_ptrs_ 释放（allocator 析构只删块包装，设备内存由该循环释放），
    // 也早于 args_table_ 成员析构（Handler 借用的池对象须活到 Destroy 完成，由成员声明顺序保证）。
    (void)body.emplace_back(ast_.Comment("U2: release custom task states after device stops referencing args"));
    (void)body.emplace_back(ast_.Var("", "custom_tasks_.clear()"));
  }
  // 释放顺序与申请顺序相反：TS 内存晚于会话内存申请，因此先释放
  BuildReleaseTsMemory(body, runtime);
  (void)body.emplace_back(ast_.If(session_scope_mem_ptr_ != nullptr, {
                                                                         ChkStatus(AclrtFree(session_scope_mem_ptr_)),
                                                                     }));
  (void)body.emplace_back(ast_.If(step_id_dev_addr_ != nullptr, {ChkStatus(AclrtFree(step_id_dev_addr_))}));
  (void)body.emplace_back(ast_.Assign(step_id_dev_addr_, nullptr));
  (void)body.emplace_back(
      ast_.For(ast_.VarDecl(i, 0), i < dev_ext_info_mem_ptrs_.Size(), ast_.PostInc(i),
               {
                   ast_.If(dev_ext_info_mem_ptrs_[i] != nullptr, {ChkStatus(AclrtFree(dev_ext_info_mem_ptrs_[i]))}),
               }));
  (void)body.emplace_back(
      ast_.For(ast_.VarDecl(i, 0), i < dev_dynamic_mem_ptrs_.Size(), ast_.PostInc(i),
               {
                   ast_.If(dev_dynamic_mem_ptrs_[i] != nullptr, {ChkStatus(AclrtFree(dev_dynamic_mem_ptrs_[i]))}),
               }));
  (void)body.emplace_back(ast_.If((owns_total_dev_mem_ == true) && (total_dev_mem_ptr_ != nullptr),
                                  {ChkStatus(AclrtFree(total_dev_mem_ptr_))}));
  (void)body.emplace_back(ast_.Assign(total_dev_mem_ptr_, nullptr));
  (void)body.emplace_back(ast_.Assign(owns_total_dev_mem_, false));
  (void)body.emplace_back(ast_.Call("OM2_LOGI", {ast_.Str("ReleaseResources done")}));
  (void)body.emplace_back(ast_.Return("ACL_SUCCESS"));
  return ast_.DefineMethod("Om2Model", "ReleaseResources", {}, "aclError", body);
}

void ResourcesFileCodeGenerator::BuildReleaseResourcesMethodForHccl(std::vector<BodyItem> &body) {
  auto follow_kv = ast_.Var("auto &", "follow_kv");
  auto hccl_stream = ast_.Var("void *", "hccl_stream");
  (void)body.emplace_back(ast_.RangeFor(
      follow_kv, main_follow_stream_mapping_,
      {ast_.RangeFor(hccl_stream, follow_kv.Attr("second"),
                     {ast_.If(hccl_stream != nullptr, {ChkStatus(AclmdlRIUnbindStream(model_handle_, hccl_stream)),
                                                       ChkStatus(AclrtDestroyStream(hccl_stream))})})}));
  (void)body.emplace_back(main_follow_stream_mapping_.Clear());
}

void ResourcesFileCodeGenerator::BuildReleaseResourcesMethodForControlTask(std::vector<BodyItem> &body,
                                                                           const RuntimeResourceSemantic &runtime) {
  if (runtime.has_label_switch) {
    auto label = ast_.Var("auto &", "label");
    (void)body.emplace_back(ast_.RangeFor(
        label, label_switch_label_list_,
        {
            ast_.If(label.Attr("second") != nullptr, {ChkStatus(AclrtDestroyLabelList(label.Attr("second")))}),
        }));
  }
  if (runtime.has_label_goto) {
    auto label_goto_arg = ast_.Var("auto &", "label_goto_arg");
    auto arg_addr = ast_.Var("void *", "arg_addr");
    (void)body.emplace_back(
        ast_.RangeFor(label_goto_arg, label_goto_args_,
                      {ast_.VarDecl(arg_addr, label_goto_arg.Attr("second").Attr("first")),
                       ast_.If(arg_addr != nullptr, {ChkStatus(AclrtDestroyLabelList(arg_addr))})}));
    (void)body.emplace_back(label_goto_args_.Clear());
  }
}
}  // namespace ge
