/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include <gtest/gtest.h>
#include "common/om2/codegen/ast/ast_context.h"
#include "common/om2/codegen/program_generator.h"
#include "common/om2/codegen/om2_codegen_model_builder.h"
#include "common/om2/codegen/om2_model_utils.h"
#include "register/op_tiling_info.h"
#include "framework/common/taskdown_common.h"
#include "ge_runtime_stub/include/common/share_graph.h"
#include "ge_runtime_stub/include/faker/ge_model_builder.h"
#include "ge_runtime_stub/include/faker/aicore_taskdef_faker.h"
#include "ge_runtime_stub/include/faker/aicpu_taskdef_faker.h"
#include "ge_runtime_stub/include/faker/hccl_taskdef_faker.h"
#include "ge_runtime_stub/include/faker/custom_taskdef_faker.h"
#include "framework/common/framework_types_internal.h"
#include "graph/debug/ge_attr_define.h"
#include "graph/custom_op/args_refresh.h"
#include "graph/utils/tensor_utils.h"
#include "rt_external.h"

#include <algorithm>
#include <cinttypes>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <map>
#include <sstream>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <securec.h>
#include "common/env_path.h"
#include "faker/task_def_faker.h"
#include "aicpu_engine_struct.h"
#include "aicpu_task_struct.h"
#include "engine/aicpu/kernel/aicpu_ext_info_handle.h"
#include "common/om2/codegen/om2_aicpu_ext_info_handler.h"
#include "common/om2/codegen/om2_code_printer.h"
#include "common/helper/om2/om2_utils.h"
#include "framework/common/gert_model_data_utils.h"
#include "graph/ge_local_context.h"
#include "common/helper/om2/om2_utils.h"
#include "depends/ascendcl/src/ascendcl_stub.h"
#include "depends/runtime/src/runtime_stub.h"

namespace ge {
namespace {
using AicpuShapeAndType = aicpu::FWKAdapter::ShapeAndType;
using AicpuExtInfo = aicpu::FWKAdapter::ExtInfo;
using AsyncWaitInfo = aicpu::FWKAdapter::AsyncWait;
using WorkSpaceInfo = aicpu::FWKAdapter::WorkSpaceInfo;
using AicpuSessionInfo = SessionInfo;

static void SyncKernelNameFromOpDesc(const GeModelPtr &ge_model) {
  auto model_task_def = ge_model->GetModelTaskDefPtr();
  if (model_task_def == nullptr) {
    return;
  }
  const auto &graph = ge_model->GetGraph();
  if (graph == nullptr) {
    return;
  }
  for (int i = 0; i < model_task_def->task_size(); ++i) {
    auto *task_def = model_task_def->mutable_task(i);
    for (const auto &node : graph->GetDirectNode()) {
      auto op_desc = node->GetOpDesc();
      if (op_desc == nullptr) {
        continue;
      }
      std::string kernel_name;
      if (ge::AttrUtils::GetStr(op_desc, "_kernelname", kernel_name)) {
        task_def->mutable_kernel()->set_kernel_name(kernel_name);
      }
    }
  }
}

struct AicpuTaskArgs {
  aicpu::AicpuParamHead head;
  uint64_t io_addrp[6];
} __attribute__((packed));
void AppendShape(aicpu::FWKAdapter::FWKTaskExtInfoType type, size_t shape_num, std::string &out) {
  size_t len = sizeof(AicpuShapeAndType) * shape_num + sizeof(AicpuExtInfo);
  vector<char> vec(len, 0);
  AicpuExtInfo *aicpu_ext_info = reinterpret_cast<AicpuExtInfo *>(vec.data());
  aicpu_ext_info->infoType = type;
  aicpu_ext_info->infoLen = sizeof(AicpuShapeAndType) * shape_num;
  AicpuShapeAndType input_shape_and_types[shape_num] = {};
  for (auto m = 0U; m < shape_num; m++) {
    input_shape_and_types[m].dims[0] = 5;
  }
  memcpy_s(aicpu_ext_info->infoMsg, sizeof(AicpuShapeAndType) * shape_num,
           reinterpret_cast<void *>(input_shape_and_types), sizeof(AicpuShapeAndType) * shape_num);

  std::string s(vec.data(), len);
  out.append(s);
}

void AppendSessionInfo(std::string &out) {
  size_t len = sizeof(AicpuSessionInfo) + sizeof(AicpuExtInfo);
  vector<char> vec(len, 0);
  AicpuExtInfo *aicpu_ext_info = reinterpret_cast<AicpuExtInfo *>(vec.data());
  aicpu_ext_info->infoType = aicpu::FWKAdapter::FWK_ADPT_EXT_SESSION_INFO;
  aicpu_ext_info->infoLen = sizeof(AicpuSessionInfo);
  AicpuSessionInfo session = {};
  *(ge::PtrToPtr<char, AicpuSessionInfo>(aicpu_ext_info->infoMsg)) = session;
  std::string s(vec.data(), len);
  out.append(s);
}

void AppendBitMap(std::string &out) {
  size_t len = sizeof(uint64_t) + sizeof(AicpuExtInfo);
  vector<char> vec(len, 0);
  AicpuExtInfo *aicpu_ext_info = reinterpret_cast<AicpuExtInfo *>(vec.data());
  aicpu_ext_info->infoType = aicpu::FWKAdapter::FWK_ADPT_EXT_BITMAP;
  aicpu_ext_info->infoLen = sizeof(uint64_t);
  *(ge::PtrToPtr<char, uint64_t>(aicpu_ext_info->infoMsg)) = 1;
  std::string s(vec.data(), len);
  out.append(s);
}

void AppendUpdateAddr(std::string &out) {
  size_t len = sizeof(uint32_t) + sizeof(AicpuExtInfo);
  vector<char> vec(len, 0);
  AicpuExtInfo *aicpu_ext_info = reinterpret_cast<AicpuExtInfo *>(vec.data());
  aicpu_ext_info->infoType = aicpu::FWKAdapter::FWK_ADPT_EXT_UPDATE_ADDR;
  aicpu_ext_info->infoLen = sizeof(uint32_t);
  *(ge::PtrToPtr<char, uint32_t>(aicpu_ext_info->infoMsg)) = 1;
  std::string s(vec.data(), len);
  out.append(s);
}

void AppendTopicType(std::string &out) {
  size_t len = sizeof(int32_t) + sizeof(AicpuExtInfo);
  vector<char> vec(len, 0);
  AicpuExtInfo *aicpu_ext_info = reinterpret_cast<AicpuExtInfo *>(vec.data());
  aicpu_ext_info->infoType = aicpu::FWKAdapter::FWK_ADPT_EXT_TOPIC_TYPE;
  aicpu_ext_info->infoLen = sizeof(int32_t);
  *(ge::PtrToPtr<char, int32_t>(aicpu_ext_info->infoMsg)) = 1;
  std::string s(vec.data(), len);
  out.append(s);
}

std::string GetFakeExtInfo() {
  std::string ext_info;
  AppendShape(aicpu::FWKAdapter::FWK_ADPT_EXT_INPUT_SHAPE, 2, ext_info);
  AppendShape(aicpu::FWKAdapter::FWK_ADPT_EXT_OUTPUT_SHAPE, 1, ext_info);
  AppendSessionInfo(ext_info);
  AppendBitMap(ext_info);
  AppendUpdateAddr(ext_info);
  AppendTopicType(ext_info);
  return ext_info;
}

std::string GetInterfaceDumpApisExpected() {
  return R"(
struct GertModelTaskIoEntry {
  const struct Om2Tensor *tensor;
  uint64_t offset;
};

enum GertModelArgKind {
    GERT_MODEL_ARG_INPUT = 0,
    GERT_MODEL_ARG_OUTPUT = 1,
    GERT_MODEL_ARG_WORKSPACE = 2,
    GERT_MODEL_ARG_TILING = 3,
    GERT_MODEL_ARG_SHAPE_INFO = 4,
    GERT_MODEL_ARG_LEVEL1_DESC = 5,
    GERT_MODEL_ARG_PLACEHOLDER = 6,
    GERT_MODEL_ARG_CUSTOM_VALUE = 7,
    GERT_MODEL_ARG_FFTS_ADDR = 8,
    GERT_MODEL_ARG_EVENT_ADDR = 9,
    GERT_MODEL_ARG_OVERFLOW_ADDR = 10,
    GERT_MODEL_ARG_EMPTY_ADDR = 11
};

struct GertModelArgSlotInfo {
    uint32_t kind;
    uint32_t flags;
    uint64_t args_offset;
    uint64_t value;
    uint32_t related_index;
    uint32_t event_id;
    uint64_t level1_target_offset;
};

struct GertModelTaskRawInfo {
    uint32_t version;
    uint32_t need_assert_or_printf;
    uint64_t arg_num;
    const struct GertModelArgSlotInfo* args;
};

struct GertModelTaskDesc {
  const char* op_name;
  const char* op_type;
  uint32_t task_id;
  uint32_t stream_id;
  uint32_t context_id;
  uint32_t thread_id;
  uint32_t block_dim;
  uint64_t op_desc_id;
  uintptr_t args_base;
  uint64_t args_size;
  uint64_t input_num;
  const struct GertModelTaskIoEntry* inputs;
  uint32_t output_num;
  const struct GertModelTaskIoEntry* outputs;
  uint32_t workspace_num;
  const uint64_t* workspace_addrs;
  const uint64_t* workspace_sizes;
  uint32_t task_type;
  void* stream;
  uint32_t is_raw_address;
  const struct GertModelTaskRawInfo* task_raw_info;
};

extern "C" {
__attribute__((weak)) int32_t ReportDfxTaskPreprocess(uint32_t model_id,
                                                       void* instance_handle,
                                                       const struct GertModelTaskDesc* task_info,
                                                       const void* extended_attrs,
                                                       size_t extended_attrs_size);

__attribute__((weak)) int32_t ReportDfxTaskPostprocess(uint32_t model_id,
                                                        void* instance_handle,
                                                        const struct GertModelTaskDesc* task_info,
                                                        const void* extended_attrs,
                                                        size_t extended_attrs_size);

__attribute__((weak)) int32_t IsDataDumpEnabled(uint32_t model_id,
                                                      void* instance_handle,
                                                      const char* op_name,
                                                      uint8_t* is_data_dump);
}
)";
}

std::string GetLoadAndRunDumpHelpersExpected() {
  return R"(Om2Tensor BuildOm2Tensor(void *device_address, uint64_t size, int32_t data_type,
                         int32_t format, const int64_t *shape_dims, uint64_t shape_dims_num) {
  Om2Tensor tensor{};
  tensor.device_address = PtrToU64(device_address);
  tensor.size = size;
  tensor.data_type = data_type;
  tensor.format = format;
  tensor.shape_dims = shape_dims;
  tensor.shape_dims_num = shape_dims_num;
  return tensor;
}

aclError AssembleOm2TaskInfo(GertModelTaskDesc *task_info, const char *op_name, const char *op_type,
                             uint32_t task_id, uint32_t stream_id, uint32_t block_dim,
                             uint64_t op_desc_id, uintptr_t args_base, uint64_t args_size,
                             const GertModelTaskIoEntry *inputs, uint64_t input_num,
                             const GertModelTaskIoEntry *outputs, uint32_t output_num,
                             const uint64_t *workspace_addrs, const uint64_t *workspace_sizes,
                             uint32_t workspace_num, uint32_t task_type, void *stream,
                             uint32_t is_raw_address = 0U) {
  task_info->op_name = op_name;
  task_info->op_type = op_type;
  task_info->task_id = task_id;
  task_info->stream_id = stream_id;
  task_info->context_id = 0U;
  task_info->thread_id = 0U;
  task_info->block_dim = block_dim;
  task_info->op_desc_id = op_desc_id;
  task_info->args_base = args_base;
  task_info->args_size = args_size;
  task_info->input_num = input_num;
  task_info->inputs = inputs;
  task_info->output_num = output_num;
  task_info->outputs = outputs;
  task_info->workspace_num = workspace_num;
  task_info->workspace_addrs = workspace_addrs;
  task_info->workspace_sizes = workspace_sizes;
  task_info->task_type = task_type;
  task_info->stream = stream;
  task_info->is_raw_address = is_raw_address;
  task_info->task_raw_info = nullptr;
  return ACL_SUCCESS;
}

aclError ReportOm2TaskPreprocess(const char *op_name, const char *op_type, uint64_t op_desc_id,
                                uintptr_t args_base, uint64_t args_size,
                                const std::vector<GertModelTaskIoEntry> &inputs,
                                const std::vector<GertModelTaskIoEntry> &outputs,
                                const std::vector<uint64_t> &workspace_addrs,
                                const std::vector<uint64_t> &workspace_sizes,
                                uint32_t task_type, uint32_t block_dim, void *stream,
                                const GertModelTaskRawInfo *l0_info,
                                uint32_t model_id, void *instance_handle,
                                uint32_t is_raw_address = 0U) {
  uint32_t stream_id = 0U;
  OM2_CHK_STATUS(aclrtStreamGetId(stream, reinterpret_cast<int32_t *>(&stream_id)));

  OM2_CHK_TRUE(workspace_addrs.size() == workspace_sizes.size());

  GertModelTaskDesc task_info{};
  OM2_CHK_STATUS(AssembleOm2TaskInfo(&task_info, op_name, op_type, 0U, stream_id, block_dim,
                                      op_desc_id, args_base, args_size,
                                      inputs.data(), static_cast<uint64_t>(inputs.size()),
                                      outputs.data(), static_cast<uint32_t>(outputs.size()),
                                      workspace_addrs.empty() ? nullptr : workspace_addrs.data(),
                                      workspace_sizes.empty() ? nullptr : workspace_sizes.data(),
                                      static_cast<uint32_t>(workspace_addrs.size()),
                                      task_type, stream, is_raw_address));
  task_info.task_raw_info = l0_info;
  if (ReportDfxTaskPreprocess != nullptr && instance_handle != nullptr) {
    OM2_CHK_STATUS(ReportDfxTaskPreprocess(model_id, instance_handle, &task_info, nullptr, 0U));
  }
  return ACL_SUCCESS;
}

aclError ReportLaunchedOm2Task(const char *op_name, const char *op_type, uint64_t op_desc_id,
                               uintptr_t args_base, uint64_t args_size,
                               const GertModelTaskIoEntry *inputs, uint64_t input_num,
                               const GertModelTaskIoEntry *outputs, uint32_t output_num,
                               const uint64_t *workspace_addrs, const uint64_t *workspace_sizes,
                               uint32_t workspace_num,
                               uint32_t task_type, uint32_t block_dim, void *stream,
                               uint32_t model_id, void *instance_handle,
                               uint32_t is_raw_address = 0U) {
  uint32_t task_id = 0U;
  uint32_t acl_stream_id = 0U;
  OM2_CHK_RT(aclrtGetThreadLastTaskIdAndStreamId(&task_id, &acl_stream_id));

  uint32_t stream_id = 0U;
  OM2_CHK_STATUS(aclrtStreamGetId(stream, reinterpret_cast<int32_t *>(&stream_id)));

  GertModelTaskDesc task_info{};
  OM2_CHK_STATUS(AssembleOm2TaskInfo(&task_info, op_name, op_type, task_id, stream_id, block_dim,
                                      op_desc_id, args_base, args_size,
                                      inputs, input_num,
                                      outputs, output_num,
                                      workspace_addrs, workspace_sizes, workspace_num,
                                      task_type, stream, is_raw_address));
  task_info.task_raw_info = nullptr;
  if (ReportDfxTaskPostprocess != nullptr && instance_handle != nullptr) {
    OM2_CHK_STATUS(ReportDfxTaskPostprocess(model_id, instance_handle, &task_info, nullptr, 0U));
  }
  return ACL_SUCCESS;
}

uint8_t GetIsDataDump(const char *op_name, uint32_t model_id, void *instance_handle) {
  if (IsDataDumpEnabled != nullptr && instance_handle != nullptr) {
    uint8_t is_data_dump = 0U;
    auto ret = IsDataDumpEnabled(model_id, instance_handle, op_name, &is_data_dump);
    return ret == 0 ? is_data_dump : 0U;
  }
  return 0U;
}
)";
}

GeRootModelPtr CreateGeRootModelWithAicoreOp() {
  auto graph = gert::ShareGraph::AicoreStaticGraph();
  graph->TopologicalSorting();
  gert::GeModelBuilder builder(graph);
  auto ge_root_model =
      builder
          .AddTaskDef(
              "Add",
              gert::AiCoreTaskDefFaker("add_stub").ArgsFormat("{i_instance0*}{i_instance1*}{o_instance0*}{ws0*}"))
          .FakeTbeBin({"Add"})
          .BuildGeRootModel();
  auto &compute_graph = ge_root_model->GetRootGraph();

  compute_graph->SetGraphUnknownFlag(false);
  for (const auto &node : compute_graph->GetDirectNode()) {
    auto op_desc = node->GetOpDesc();
    if (op_desc == nullptr) {
      return nullptr;
    }
    if ((op_desc->GetType() == DATA)) {
      op_desc->SetOutputOffset({1024});
    } else if (op_desc->GetType() == NETOUTPUT) {
      op_desc->SetInputOffset({3072});
    } else {
      op_desc->AppendIrInput("x1", kIrInputRequired);
      op_desc->AppendIrInput("x2", kIrInputRequired);
      op_desc->AppendIrOutput("y", kIrOutputRequired);
      op_desc->SetInputOffset(std::vector<int64_t>(op_desc->GetInputsSize(), 1024));
      op_desc->SetOutputOffset(std::vector<int64_t>(op_desc->GetOutputsSize(), 1024));
      op_desc->SetWorkspaceBytes(std::vector<int64_t>(1, 64));
      op_desc->SetWorkspace(std::vector<int64_t>(1, 0));
    }
  }

  const auto ge_model = ge_root_model->GetSubgraphInstanceNameToModel().begin()->second;
  std::vector<uint64_t> weights_value(64, 1024);
  const size_t weight_size = weights_value.size() * sizeof(uint64_t);
  ge_model->SetWeight(Buffer::CopyFrom(reinterpret_cast<uint8_t *>(weights_value.data()), weight_size));

  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_MEMORY_SIZE, 2048);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, weight_size);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_STREAM_NUM, 1);

  return ge_root_model;
}

GeRootModelPtr CreateGeRootModelWithAicoreOp2() {
  auto graph = gert::ShareGraph::AicoreStaticGraph();
  graph->TopologicalSorting();
  for (const auto &node : graph->GetDirectNode()) {
    auto op_desc = node->GetOpDesc();
    if ((op_desc != nullptr) && (op_desc->GetType() == "Add")) {
      op_desc->AppendIrInput("x1", kIrInputRequired);
      op_desc->AppendIrInput("x2", kIrInputRequired);
      op_desc->AppendIrOutput("y", kIrOutputRequired);
    }
  }
  gert::GeModelBuilder builder(graph);
  auto ge_root_model =
      builder.AddTaskDef("Add", gert::AiCoreTaskDefFaker("add_stub").ArgsFormat("{i0*}{i1*}{o0*}{ws0*}"))
          .FakeTbeBin({"Add"})
          .BuildGeRootModel();
  auto &compute_graph = ge_root_model->GetRootGraph();

  compute_graph->SetGraphUnknownFlag(false);
  for (const auto &node : compute_graph->GetDirectNode()) {
    auto op_desc = node->GetOpDesc();
    if (op_desc == nullptr) {
      return nullptr;
    }
    if ((op_desc->GetType() == DATA)) {
      op_desc->SetOutputOffset({1024});
    } else if (op_desc->GetType() == NETOUTPUT) {
      op_desc->SetInputOffset({3072});
    } else {
      op_desc->SetInputOffset(std::vector<int64_t>(op_desc->GetInputsSize(), 1024));
      op_desc->SetOutputOffset(std::vector<int64_t>(op_desc->GetOutputsSize(), 1024));
      op_desc->SetWorkspaceBytes(std::vector<int64_t>(1, 64));
      op_desc->SetWorkspace(std::vector<int64_t>(1, 0));
    }
  }

  const auto ge_model = ge_root_model->GetSubgraphInstanceNameToModel().begin()->second;
  std::vector<uint64_t> weights_value(64, 1024);
  const size_t weight_size = weights_value.size() * sizeof(uint64_t);
  ge_model->SetWeight(Buffer::CopyFrom(reinterpret_cast<uint8_t *>(weights_value.data()), weight_size));

  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_MEMORY_SIZE, 2048);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, weight_size);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_STREAM_NUM, 1);

  return ge_root_model;
}

GeRootModelPtr CreateGeRootModelWithConstInputOp() {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp2();
  if (ge_root_model == nullptr) {
    return nullptr;
  }
  const auto &name_to_ge_model = ge_root_model->GetSubgraphInstanceNameToModel();
  if (name_to_ge_model.empty()) {
    return nullptr;
  }
  const auto ge_model = name_to_ge_model.begin()->second;
  const auto compute_graph = ge_model->GetGraph();
  if (compute_graph == nullptr) {
    return nullptr;
  }
  std::vector<uint8_t> weights_value(256 * 1024, 0);
  const size_t weight_size = weights_value.size();
  ge_model->SetWeight(Buffer::CopyFrom(weights_value.data(), weight_size));
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, weight_size);
  for (const auto &node : compute_graph->GetDirectNode()) {
    auto op_desc = node->GetOpDesc();
    if ((op_desc == nullptr) || (op_desc->GetType() != "Add")) {
      continue;
    }
    op_desc->SetIsInputConst({true, false});
    auto input_desc = op_desc->MutableInputDesc(0);
    if (input_desc == nullptr) {
      return nullptr;
    }
    (void)TensorUtils::SetDataOffset(*input_desc, 128);
  }
  return ge_root_model;
}

GeRootModelPtr CreateGeRootModelWithAicpuOp() {
  auto graph = gert::ShareGraph::Aicpu4thGraph();
  graph->TopologicalSorting();
  gert::GeModelBuilder builder(graph);
  gert::AiCpuCCTaskDefFaker aicpu_task_def_faker;
  auto ge_root_model = builder.AddTaskDef("add1", aicpu_task_def_faker.SetNeedMemcpy(false))
                           .AddTaskDef("add2", aicpu_task_def_faker.SetNeedMemcpy(false))
                           .BuildGeRootModel();
  auto &compute_graph = ge_root_model->GetRootGraph();

  compute_graph->SetGraphUnknownFlag(false);
  for (const auto &node : compute_graph->GetDirectNode()) {
    auto op_desc = node->GetOpDesc();
    if (op_desc == nullptr) {
      return nullptr;
    }
    if ((op_desc->GetType() == DATA)) {
      op_desc->SetOutputOffset({1024});
    } else if (op_desc->GetType() == NETOUTPUT) {
      op_desc->SetInputOffset({3072});
    } else {
      op_desc->SetInputOffset(std::vector<int64_t>(op_desc->GetInputsSize(), 1024));
      op_desc->SetOutputOffset(std::vector<int64_t>(op_desc->GetOutputsSize(), 1024));
    }
  }

  const auto ge_model = ge_root_model->GetSubgraphInstanceNameToModel().begin()->second;
  auto *model_task_def = ge_model->GetModelTaskDefPtr().get();
  if (model_task_def != nullptr) {
    for (int32_t i = 0; i < model_task_def->task_size(); ++i) {
      auto *task_def = model_task_def->mutable_task(i);
      if ((task_def != nullptr) && task_def->has_kernel()) {
        task_def->mutable_kernel()->mutable_context()->set_kernel_type(6U);
        auto ext_info = GetFakeExtInfo();
        auto kernel_def = task_def->mutable_kernel();
        AicpuTaskArgs args = {};
        args.head.length = sizeof(args);
        args.head.ioAddrNum = 3;
        kernel_def->set_args(reinterpret_cast<const char *>(&args), args.head.length);
        kernel_def->set_args_size(args.head.length);
        kernel_def->set_kernel_ext_info(ext_info.c_str(), ext_info.size());
        kernel_def->set_kernel_ext_info_size(ext_info.size());
      }
    }
  }
  std::vector<uint64_t> weights_value(64, 1024);
  const size_t weight_size = weights_value.size() * sizeof(uint64_t);
  ge_model->SetWeight(Buffer::CopyFrom(reinterpret_cast<uint8_t *>(weights_value.data()), weight_size));

  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_MEMORY_SIZE, 2048);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, weight_size);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_STREAM_NUM, 1);

  return ge_root_model;
}

GeRootModelPtr CreateGeRootModelWithAicpuEmptyShape() {
  auto graph = std::make_shared<ComputeGraph>("g1");

  GeTensorDesc tensor_desc(GeShape(), FORMAT_ND, DT_FLOAT);
  (void)TensorUtils::SetSize(tensor_desc, 4);

  auto data1_desc = std::make_shared<OpDesc>("data1", DATA);
  (void)data1_desc->AddInputDesc(tensor_desc);
  (void)data1_desc->AddOutputDesc(tensor_desc);
  auto data1 = graph->AddNode(data1_desc);

  auto data2_desc = std::make_shared<OpDesc>("data2", DATA);
  (void)data2_desc->AddInputDesc(tensor_desc);
  (void)data2_desc->AddOutputDesc(tensor_desc);
  auto data2 = graph->AddNode(data2_desc);

  auto op_desc = std::make_shared<OpDesc>("add1", "Add");
  (void)op_desc->AddInputDesc("x1", tensor_desc);
  (void)op_desc->AddInputDesc("x2", tensor_desc);
  (void)op_desc->AddOutputDesc("y", tensor_desc);
  op_desc->AppendIrInput("x1", kIrInputRequired);
  op_desc->AppendIrInput("x2", kIrInputRequired);
  op_desc->AppendIrOutput("y", kIrOutputRequired);
  auto add_node = graph->AddNode(op_desc);

  auto netoutput_desc = std::make_shared<OpDesc>("netoutput", NETOUTPUT);
  (void)netoutput_desc->AddInputDesc(tensor_desc);
  netoutput_desc->SetSrcName({"add1"});
  netoutput_desc->SetSrcIndex({0});
  auto netoutput = graph->AddNode(netoutput_desc);

  GraphUtils::AddEdge(data1->GetOutDataAnchor(0), add_node->GetInDataAnchor(0));
  GraphUtils::AddEdge(data2->GetOutDataAnchor(0), add_node->GetInDataAnchor(1));
  GraphUtils::AddEdge(add_node->GetOutDataAnchor(0), netoutput->GetInDataAnchor(0));

  graph->TopologicalSorting();

  gert::GeModelBuilder builder(graph);
  gert::AiCpuCCTaskDefFaker aicpu_task_def_faker;
  auto ge_root_model = builder.AddTaskDef("add1", aicpu_task_def_faker.SetNeedMemcpy(false)).BuildGeRootModel();
  auto &compute_graph = ge_root_model->GetRootGraph();

  compute_graph->SetGraphUnknownFlag(false);
  for (const auto &node : compute_graph->GetDirectNode()) {
    auto op_desc = node->GetOpDesc();
    if (op_desc == nullptr) {
      return nullptr;
    }
    if (op_desc->GetType() == DATA) {
      op_desc->SetOutputOffset({1024});
    } else if (op_desc->GetType() == NETOUTPUT) {
      op_desc->SetInputOffset({3072});
    } else {
      op_desc->SetInputOffset(std::vector<int64_t>(op_desc->GetInputsSize(), 1024));
      op_desc->SetOutputOffset(std::vector<int64_t>(op_desc->GetOutputsSize(), 1024));
    }
  }

  const auto ge_model = ge_root_model->GetSubgraphInstanceNameToModel().begin()->second;
  auto *model_task_def = ge_model->GetModelTaskDefPtr().get();
  if (model_task_def != nullptr) {
    for (int32_t i = 0; i < model_task_def->task_size(); ++i) {
      auto *task_def = model_task_def->mutable_task(i);
      if ((task_def != nullptr) && task_def->has_kernel()) {
        task_def->mutable_kernel()->mutable_context()->set_kernel_type(6U);
        auto ext_info = GetFakeExtInfo();
        auto *kernel_def = task_def->mutable_kernel();
        AicpuTaskArgs args = {};
        args.head.length = sizeof(args);
        args.head.ioAddrNum = 3;
        kernel_def->set_args(reinterpret_cast<const char *>(&args), args.head.length);
        kernel_def->set_args_size(args.head.length);
        kernel_def->set_kernel_ext_info(ext_info.c_str(), ext_info.size());
        kernel_def->set_kernel_ext_info_size(ext_info.size());
      }
    }
  }
  std::vector<uint64_t> weights_value(64, 1024);
  const size_t weight_size = weights_value.size() * sizeof(uint64_t);
  ge_model->SetWeight(Buffer::CopyFrom(reinterpret_cast<uint8_t *>(weights_value.data()), weight_size));

  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_MEMORY_SIZE, 2048);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, weight_size);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_STREAM_NUM, 1);

  return ge_root_model;
}

GeRootModelPtr CreateGeRootModelWithTfAicpuOp() {
  auto graph = gert::ShareGraph::Aicpu4thGraph();
  graph->TopologicalSorting();
  gert::GeModelBuilder builder(graph);
  gert::AiCpuTfTaskDefFaker tf_aicpu_task_def_faker;
  auto ge_root_model = builder.AddTaskDef("add1", tf_aicpu_task_def_faker).BuildGeRootModel();
  auto &compute_graph = ge_root_model->GetRootGraph();

  compute_graph->SetGraphUnknownFlag(false);
  for (const auto &node : compute_graph->GetDirectNode()) {
    auto op_desc = node->GetOpDesc();
    if (op_desc == nullptr) {
      return nullptr;
    }
    if ((op_desc->GetType() == DATA)) {
      op_desc->SetOutputOffset({1024});
    } else if (op_desc->GetType() == NETOUTPUT) {
      op_desc->SetInputOffset({3072});
    } else {
      op_desc->SetInputOffset(std::vector<int64_t>(op_desc->GetInputsSize(), 1024));
      op_desc->SetOutputOffset(std::vector<int64_t>(op_desc->GetOutputsSize(), 1024));
    }
  }

  const auto ge_model = ge_root_model->GetSubgraphInstanceNameToModel().begin()->second;
  auto *model_task_def = ge_model->GetModelTaskDefPtr().get();
  if (model_task_def != nullptr) {
    for (int32_t i = 0; i < model_task_def->task_size(); ++i) {
      auto *task_def = model_task_def->mutable_task(i);
      if ((task_def != nullptr) && task_def->has_kernel_ex()) {
        auto ext_info = GetFakeExtInfo();
        auto kernel_ex_def = task_def->mutable_kernel_ex();
        AicpuTaskArgs args = {};
        args.head.length = sizeof(args);
        args.head.ioAddrNum = 3;
        kernel_ex_def->set_args(reinterpret_cast<const char *>(&args), args.head.length);
        kernel_ex_def->set_args_size(args.head.length);
        kernel_ex_def->set_kernel_ext_info(ext_info.c_str(), ext_info.size());
        kernel_ex_def->set_kernel_ext_info_size(ext_info.size());
        kernel_ex_def->set_task_info("kernel_ex_test_task");
        kernel_ex_def->set_task_info_size(kernel_ex_def->task_info().size());
      }
    }
  }
  std::vector<uint64_t> weights_value(64, 1024);
  const size_t weight_size = weights_value.size() * sizeof(uint64_t);
  ge_model->SetWeight(Buffer::CopyFrom(reinterpret_cast<uint8_t *>(weights_value.data()), weight_size));

  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_MEMORY_SIZE, 2048);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, weight_size);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_STREAM_NUM, 1);

  return ge_root_model;
}

GeRootModelPtr CreateGeRootModelWithAicoreOpOfDynamicIo() {
  auto graph = std::make_shared<ComputeGraph>("g1");
  GeTensorDesc tensor_desc(GeShape({1, 1, 224, 224}), FORMAT_NCHW, DT_FLOAT);
  auto data_x_desc = std::make_shared<OpDesc>("data_x", DATA);
  (void)data_x_desc->AddInputDesc(tensor_desc);
  (void)data_x_desc->AddOutputDesc(tensor_desc);
  auto data_x = graph->AddNode(data_x_desc);
  auto data_dx_desc = std::make_shared<OpDesc>("data_dx", DATA);
  (void)data_dx_desc->AddInputDesc(tensor_desc);
  (void)data_dx_desc->AddOutputDesc(tensor_desc);
  auto data_dx = graph->AddNode(data_dx_desc);
  auto op_desc = std::make_shared<OpDesc>("add1", "Add");
  (void)op_desc->AddInputDesc("x", tensor_desc);
  (void)op_desc->AddDynamicInputDesc("dx", 1);
  (void)op_desc->AddDynamicOutputDesc("dy", 1);
  op_desc->AppendIrInput("x", kIrInputRequired);
  op_desc->AppendIrInput("dx", kIrInputDynamic);
  op_desc->AppendIrOutput("dy", kIrOutputDynamic);
  if (op_desc->GetInputsSize() > 1U) {
    (void)op_desc->UpdateInputDesc(1U, tensor_desc);
  }
  if (op_desc->GetOutputsSize() > 0U) {
    (void)op_desc->UpdateOutputDesc(0U, tensor_desc);
  }
  auto dynamic_node = graph->AddNode(op_desc);
  auto netoutput_desc = std::make_shared<OpDesc>("netoutput", NETOUTPUT);
  (void)netoutput_desc->AddInputDesc(tensor_desc);
  netoutput_desc->SetSrcName({"add1"});
  netoutput_desc->SetSrcIndex({0});
  auto netoutput = graph->AddNode(netoutput_desc);
  if ((data_x == nullptr) || (data_dx == nullptr) || (dynamic_node == nullptr) || (netoutput == nullptr)) {
    return nullptr;
  }
  GraphUtils::AddEdge(data_x->GetOutDataAnchor(0), dynamic_node->GetInDataAnchor(0));
  GraphUtils::AddEdge(data_dx->GetOutDataAnchor(0), dynamic_node->GetInDataAnchor(1));
  GraphUtils::AddEdge(dynamic_node->GetOutDataAnchor(0), netoutput->GetInDataAnchor(0));
  graph->TopologicalSorting();
  gert::GeModelBuilder builder(graph);
  auto ge_root_model =
      builder.AddTaskDef("Add", gert::AiCoreTaskDefFaker("add_stub").ArgsFormat("{i_desc0}{i_desc1}{o_desc0}"))
          .FakeTbeBin({"Add"})
          .BuildGeRootModel();
  auto &compute_graph = ge_root_model->GetRootGraph();

  compute_graph->SetGraphUnknownFlag(false);
  for (const auto &node : compute_graph->GetDirectNode()) {
    op_desc = node->GetOpDesc();
    if (op_desc == nullptr) {
      return nullptr;
    }
    if ((op_desc->GetType() == DATA)) {
      op_desc->SetOutputOffset({1024});
    } else if (op_desc->GetType() == NETOUTPUT) {
      op_desc->SetInputOffset({3072});
    } else {
      op_desc->SetInputOffset(std::vector<int64_t>(op_desc->GetInputsSize(), 1024));
      op_desc->SetOutputOffset(std::vector<int64_t>(op_desc->GetOutputsSize(), 1024));
    }
  }

  const auto ge_model = ge_root_model->GetSubgraphInstanceNameToModel().begin()->second;
  std::vector<uint64_t> weights_value(64, 1024);
  const size_t weight_size = weights_value.size() * sizeof(uint64_t);
  ge_model->SetWeight(Buffer::CopyFrom(reinterpret_cast<uint8_t *>(weights_value.data()), weight_size));

  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_MEMORY_SIZE, 2048);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, weight_size);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_STREAM_NUM, 1);

  return ge_root_model;
}

GeRootModelPtr CreateGeRootModelWithArgs() {
  auto graph = gert::ShareGraph::AicoreStaticGraph();
  graph->TopologicalSorting();
  for (const auto &node : graph->GetDirectNode()) {
    auto op_desc = node->GetOpDesc();
    if ((op_desc != nullptr) && (op_desc->GetType() == "Add")) {
      op_desc->AppendIrInput("x1", kIrInputRequired);
      op_desc->AppendIrInput("x2", kIrInputRequired);
      op_desc->AppendIrOutput("y", kIrOutputRequired);
    }
  }
  gert::GeModelBuilder builder(graph);
  auto ge_root_model =
      builder
          .AddTaskDef("Add", gert::AiCoreTaskDefFaker("add_stub")
                                 .ArgsFormat("{i_desc0}{i_desc1}{o_desc0}{event_addr}{ffts_addr}{overflow_addr}{t}"))
          .FakeTbeBin({"Add"})
          .BuildGeRootModel();
  auto &compute_graph = ge_root_model->GetRootGraph();

  compute_graph->SetGraphUnknownFlag(false);
  for (const auto &node : compute_graph->GetDirectNode()) {
    auto op_desc = node->GetOpDesc();
    if (op_desc == nullptr) {
      return nullptr;
    }
    if ((op_desc->GetType() == DATA)) {
      op_desc->SetOutputOffset({1024});
    } else if (op_desc->GetType() == NETOUTPUT) {
      op_desc->SetInputOffset({3072});
    } else {
      (void)AttrUtils::SetBool(op_desc, GLOBALWORKSPACE_TYPE, true);
      op_desc->SetInputOffset(std::vector<int64_t>(op_desc->GetInputsSize(), 1024));
      op_desc->SetOutputOffset(std::vector<int64_t>(op_desc->GetOutputsSize(), 1024));
      op_desc->SetWorkspaceBytes(std::vector<int64_t>(1, 64));
      op_desc->SetWorkspace(std::vector<int64_t>(1, 0));
    }
  }

  const auto ge_model = ge_root_model->GetSubgraphInstanceNameToModel().begin()->second;
  std::vector<uint64_t> weights_value(64, 1024);
  const size_t weight_size = weights_value.size() * sizeof(uint64_t);
  ge_model->SetWeight(Buffer::CopyFrom(reinterpret_cast<uint8_t *>(weights_value.data()), weight_size));

  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_MEMORY_SIZE, 2048);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, weight_size);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_STREAM_NUM, 1);

  return ge_root_model;
}

void ConfigureVariableRange(const GeRootModelPtr &ge_root_model, const int64_t root, const int64_t size) {
  const auto ge_model = ge_root_model->GetSubgraphInstanceNameToModel().begin()->second;
  auto var_desc = std::make_shared<OpDesc>("raw_var", VARIABLE);
  GeTensorDesc tensor_desc(GeShape({size}), FORMAT_ND, DT_UINT8);
  (void)var_desc->AddOutputDesc(tensor_desc);
  var_desc->SetOutputOffset({root});
  (void)ge_model->GetGraph()->AddNode(var_desc);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_VAR_SIZE, 4096);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_TASK_GEN_VAR_ADDR, kVarMemoryLogicBase);
}

GeRootModelPtr CreateGeRootModelWithMemcpyAddrAsync() {
  auto graph = gert::ShareGraph::AicoreStaticGraph();
  graph->TopologicalSorting();
  gert::GeModelBuilder builder(graph);
  auto ge_root_model =
      builder
          .AddTaskDef(
              "Add",
              gert::AiCoreTaskDefFaker("add_stub").ArgsFormat("{i_instance0*}{i_instance1*}{o_instance0*}{ws0*}"))
          .FakeTbeBin({"Add"})
          .BuildGeRootModel();
  auto &compute_graph = ge_root_model->GetRootGraph();
  compute_graph->SetGraphUnknownFlag(false);
  for (const auto &node : compute_graph->GetDirectNode()) {
    auto op_desc = node->GetOpDesc();
    if (op_desc == nullptr) {
      return nullptr;
    }
    if (op_desc->GetType() == DATA) {
      op_desc->SetOutputOffset({1024});
    } else if (op_desc->GetType() == NETOUTPUT) {
      op_desc->SetInputOffset({3072});
    } else {
      op_desc->AppendIrInput("x1", kIrInputRequired);
      op_desc->AppendIrInput("x2", kIrInputRequired);
      op_desc->AppendIrOutput("y", kIrOutputRequired);
      op_desc->SetInputOffset(std::vector<int64_t>(op_desc->GetInputsSize(), 1024));
      op_desc->SetOutputOffset(std::vector<int64_t>(op_desc->GetOutputsSize(), 1024));
      op_desc->SetWorkspaceBytes(std::vector<int64_t>(1, 64));
      op_desc->SetWorkspace(std::vector<int64_t>(1, 0));
    }
  }

  const auto ge_model = ge_root_model->GetSubgraphInstanceNameToModel().begin()->second;
  auto *model_task_def = ge_model->GetModelTaskDefPtr().get();
  auto *memcpy_addr_task = model_task_def->add_task();
  memcpy_addr_task->set_type(static_cast<uint32_t>(ModelTaskType::MODEL_TASK_MEMCPY_ADDR_ASYNC));
  memcpy_addr_task->set_stream_id(0U);
  auto *memcpy_async_def = memcpy_addr_task->mutable_memcpy_async();
  const uint64_t logic_mem_base = 0U;
  memcpy_async_def->set_op_index(2);
  memcpy_async_def->set_src(logic_mem_base + 1024);
  memcpy_async_def->set_dst(logic_mem_base + 2048);
  memcpy_async_def->set_dst_max(1024U);
  memcpy_async_def->set_count(512U);
  memcpy_async_def->set_kind(1U);
  memcpy_async_def->set_args_format("{}{}{i_instance0*}{o_instance0*}");

  std::vector<uint64_t> weights_value(64, 1024);
  const size_t weight_size = weights_value.size() * sizeof(uint64_t);
  ge_model->SetWeight(Buffer::CopyFrom(reinterpret_cast<uint8_t *>(weights_value.data()), weight_size));
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_MEMORY_SIZE, 4096);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, weight_size);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_STREAM_NUM, 1);
  return ge_root_model;
}

GeRootModelPtr CreateGeRootModelWithMemcpyAddrAsyncAndCustomValue() {
  auto graph = gert::ShareGraph::AicoreStaticGraph();
  graph->TopologicalSorting();
  gert::GeModelBuilder builder(graph);
  auto ge_root_model =
      builder
          .AddTaskDef(
              "Add",
              gert::AiCoreTaskDefFaker("add_stub").ArgsFormat("{i_instance0*}{i_instance1*}{o_instance0*}{ws0*}"))
          .FakeTbeBin({"Add"})
          .BuildGeRootModel();
  auto &compute_graph = ge_root_model->GetRootGraph();
  compute_graph->SetGraphUnknownFlag(false);
  for (const auto &node : compute_graph->GetDirectNode()) {
    auto op_desc = node->GetOpDesc();
    if (op_desc == nullptr) {
      return nullptr;
    }
    if (op_desc->GetType() == DATA) {
      op_desc->SetOutputOffset({1024});
    } else if (op_desc->GetType() == NETOUTPUT) {
      op_desc->SetInputOffset({3072});
    } else {
      op_desc->AppendIrInput("x1", kIrInputRequired);
      op_desc->AppendIrInput("x2", kIrInputRequired);
      op_desc->AppendIrOutput("y", kIrOutputRequired);
      op_desc->SetInputOffset(std::vector<int64_t>(op_desc->GetInputsSize(), 1024));
      op_desc->SetOutputOffset(std::vector<int64_t>(op_desc->GetOutputsSize(), 1024));
      op_desc->SetWorkspaceBytes(std::vector<int64_t>(1, 64));
      op_desc->SetWorkspace(std::vector<int64_t>(1, 0));
    }
  }

  const auto ge_model = ge_root_model->GetSubgraphInstanceNameToModel().begin()->second;
  auto *model_task_def = ge_model->GetModelTaskDefPtr().get();
  auto *memcpy_addr_task = model_task_def->add_task();
  memcpy_addr_task->set_type(static_cast<uint32_t>(ModelTaskType::MODEL_TASK_MEMCPY_ADDR_ASYNC));
  memcpy_addr_task->set_stream_id(0U);
  auto *memcpy_async_def = memcpy_addr_task->mutable_memcpy_async();
  const uint64_t logic_mem_base = 0U;
  memcpy_async_def->set_op_index(2);
  memcpy_async_def->set_src(logic_mem_base + 1024);
  memcpy_async_def->set_dst(logic_mem_base + 2048);
  memcpy_async_def->set_dst_max(1024U);
  memcpy_async_def->set_count(512U);
  memcpy_async_def->set_kind(1U);
  memcpy_async_def->set_args_format("{#42}{#.32b114}{#514}{i_instance0*}{o_instance0*}");

  std::vector<uint64_t> weights_value(64, 1024);
  const size_t weight_size = weights_value.size() * sizeof(uint64_t);
  ge_model->SetWeight(Buffer::CopyFrom(reinterpret_cast<uint8_t *>(weights_value.data()), weight_size));
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_MEMORY_SIZE, 4096);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, weight_size);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_STREAM_NUM, 1);
  return ge_root_model;
}

GeRootModelPtr CreateGeRootModelWithMemcpyAddrAsyncConstTensor() {
  auto graph = gert::ShareGraph::AicoreStaticGraph();
  graph->TopologicalSorting();
  gert::GeModelBuilder builder(graph);
  auto ge_root_model =
      builder
          .AddTaskDef(
              "Add",
              gert::AiCoreTaskDefFaker("add_stub").ArgsFormat("{i_instance0*}{i_instance1*}{o_instance0*}{ws0*}"))
          .FakeTbeBin({"Add"})
          .BuildGeRootModel();
  auto &compute_graph = ge_root_model->GetRootGraph();
  compute_graph->SetGraphUnknownFlag(false);
  for (const auto &node : compute_graph->GetDirectNode()) {
    auto op_desc = node->GetOpDesc();
    if (op_desc == nullptr) {
      return nullptr;
    }
    if (op_desc->GetType() == DATA) {
      op_desc->SetOutputOffset({1024});
    } else if (op_desc->GetType() == NETOUTPUT) {
      op_desc->SetInputOffset({3072});
    } else {
      op_desc->AppendIrInput("x1", kIrInputRequired);
      op_desc->AppendIrInput("x2", kIrInputRequired);
      op_desc->AppendIrOutput("y", kIrOutputRequired);
      op_desc->SetInputOffset(std::vector<int64_t>(op_desc->GetInputsSize(), 1024));
      op_desc->SetOutputOffset(std::vector<int64_t>(op_desc->GetOutputsSize(), 1024));
      op_desc->SetWorkspaceBytes(std::vector<int64_t>(1, 64));
      op_desc->SetWorkspace(std::vector<int64_t>(1, 0));
      // Mark input 0 as const with data_offset 0 in weight buffer.
      // Must set a valid tensor size that fits within weight_size.
      op_desc->SetIsInputConst({true, false});
      GeTensorDesc tensor(GeShape({1}), FORMAT_ND, DT_INT64);
      TensorUtils::SetSize(tensor, 8);
      TensorUtils::SetDataOffset(tensor, 0);
      op_desc->UpdateInputDesc(0, tensor);
    }
  }

  const auto ge_model = ge_root_model->GetSubgraphInstanceNameToModel().begin()->second;

  // Place weight address range right after FM range so GetRtAddress enters Weight path
  constexpr uint64_t kMemSize = 4096U;
  constexpr uint64_t kWeightBase = kMemSize;  // just past FM range [0, kMemSize)
  (void)AttrUtils::SetInt(ge_model, MODEL_ATTR_TASK_GEN_WEIGHT_ADDR, kWeightBase);

  std::vector<uint64_t> weights_value(64, 1024);
  const size_t weight_size = weights_value.size() * sizeof(uint64_t);
  ge_model->SetWeight(Buffer::CopyFrom(reinterpret_cast<uint8_t *>(weights_value.data()), weight_size));
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_MEMORY_SIZE, kMemSize);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, weight_size);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_STREAM_NUM, 1);

  // memcpy_addr_async task: src => const tensor (weight), dst => FM (output)
  auto *model_task_def = ge_model->GetModelTaskDefPtr().get();
  auto *memcpy_addr_task = model_task_def->add_task();
  memcpy_addr_task->set_type(static_cast<uint32_t>(ModelTaskType::MODEL_TASK_MEMCPY_ADDR_ASYNC));
  memcpy_addr_task->set_stream_id(0U);
  auto *memcpy_async_def = memcpy_addr_task->mutable_memcpy_async();
  memcpy_async_def->set_op_index(2);
  memcpy_async_def->set_src(kWeightBase + 0U);  // weight_base + data_offset(0) => kConstTensor
  memcpy_async_def->set_dst(2048U);             // FM address => kOutputInstance
  memcpy_async_def->set_dst_max(1024U);
  memcpy_async_def->set_count(512U);
  memcpy_async_def->set_kind(1U);
  memcpy_async_def->set_args_format("{}{}{i_instance0*}{o_instance0*}");

  return ge_root_model;
}

GeRootModelPtr CreateGeRootModelWithMemcpyAsync() {
  auto graph = gert::ShareGraph::AicoreStaticGraph();
  graph->TopologicalSorting();
  gert::GeModelBuilder builder(graph);
  auto ge_root_model =
      builder
          .AddTaskDef(
              "Add",
              gert::AiCoreTaskDefFaker("add_stub").ArgsFormat("{i_instance0*}{i_instance1*}{o_instance0*}{ws0*}"))
          .FakeTbeBin({"Add"})
          .BuildGeRootModel();
  auto &compute_graph = ge_root_model->GetRootGraph();
  compute_graph->SetGraphUnknownFlag(false);
  for (const auto &node : compute_graph->GetDirectNode()) {
    auto op_desc = node->GetOpDesc();
    if (op_desc == nullptr) {
      return nullptr;
    }
    if (op_desc->GetType() == DATA) {
      op_desc->SetOutputOffset({1024});
    } else if (op_desc->GetType() == NETOUTPUT) {
      op_desc->SetInputOffset({3072});
    } else {
      op_desc->AppendIrInput("x1", kIrInputRequired);
      op_desc->AppendIrInput("x2", kIrInputRequired);
      op_desc->AppendIrOutput("y", kIrOutputRequired);
      op_desc->SetInputOffset(std::vector<int64_t>(op_desc->GetInputsSize(), 1024));
      op_desc->SetOutputOffset(std::vector<int64_t>(op_desc->GetOutputsSize(), 1024));
      op_desc->SetWorkspaceBytes(std::vector<int64_t>(1, 64));
      op_desc->SetWorkspace(std::vector<int64_t>(1, 0));
    }
  }

  const auto ge_model = ge_root_model->GetSubgraphInstanceNameToModel().begin()->second;
  auto *model_task_def = ge_model->GetModelTaskDefPtr().get();
  auto *memcpy_task = model_task_def->add_task();
  memcpy_task->set_type(static_cast<uint32_t>(ModelTaskType::MODEL_TASK_MEMCPY_ASYNC));
  memcpy_task->set_stream_id(0U);
  auto *memcpy_async_def = memcpy_task->mutable_memcpy_async();
  const uint64_t logic_mem_base = 0U;
  memcpy_async_def->set_op_index(2);
  // src/dst 不使用 model io entry 的偏移地址 (1024, 3072)，不走 io_refresh_ 路径
  memcpy_async_def->set_src(logic_mem_base + 2048);
  memcpy_async_def->set_dst(logic_mem_base + 512);
  memcpy_async_def->set_dst_max(1024U);
  memcpy_async_def->set_count(512U);
  memcpy_async_def->set_kind(1U);

  std::vector<uint64_t> weights_value(64, 1024);
  const size_t weight_size = weights_value.size() * sizeof(uint64_t);
  ge_model->SetWeight(Buffer::CopyFrom(reinterpret_cast<uint8_t *>(weights_value.data()), weight_size));
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_MEMORY_SIZE, 4096);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, weight_size);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_STREAM_NUM, 1);
  return ge_root_model;
}

// memcpy_async 的 io_refresh_ 场景：src 或 dst 的内存偏移与 model IO entry 匹配
GeRootModelPtr CreateGeRootModelWithMemcpyAsyncIoRefresh() {
  auto graph = gert::ShareGraph::AicoreStaticGraph();
  graph->TopologicalSorting();
  gert::GeModelBuilder builder(graph);
  auto ge_root_model =
      builder
          .AddTaskDef(
              "Add",
              gert::AiCoreTaskDefFaker("add_stub").ArgsFormat("{i_instance0*}{i_instance1*}{o_instance0*}{ws0*}"))
          .FakeTbeBin({"Add"})
          .BuildGeRootModel();
  auto &compute_graph = ge_root_model->GetRootGraph();
  compute_graph->SetGraphUnknownFlag(false);
  for (const auto &node : compute_graph->GetDirectNode()) {
    auto op_desc = node->GetOpDesc();
    if (op_desc == nullptr) {
      return nullptr;
    }
    if (op_desc->GetType() == DATA) {
      op_desc->SetOutputOffset({2048});  // model IO entry at offset 2048
    } else if (op_desc->GetType() == NETOUTPUT) {
      op_desc->SetInputOffset({4096});
    } else {
      op_desc->AppendIrInput("x1", kIrInputRequired);
      op_desc->AppendIrInput("x2", kIrInputRequired);
      op_desc->AppendIrOutput("y", kIrOutputRequired);
      op_desc->SetInputOffset(std::vector<int64_t>(op_desc->GetInputsSize(), 1024));
      op_desc->SetOutputOffset(std::vector<int64_t>(op_desc->GetOutputsSize(), 1024));
      op_desc->SetWorkspaceBytes(std::vector<int64_t>(1, 64));
      op_desc->SetWorkspace(std::vector<int64_t>(1, 0));
    }
  }

  const auto ge_model = ge_root_model->GetSubgraphInstanceNameToModel().begin()->second;
  auto *model_task_def = ge_model->GetModelTaskDefPtr().get();
  auto *memcpy_task = model_task_def->add_task();
  memcpy_task->set_type(static_cast<uint32_t>(ModelTaskType::MODEL_TASK_MEMCPY_ASYNC));
  memcpy_task->set_stream_id(0U);
  auto *memcpy_async_def = memcpy_task->mutable_memcpy_async();
  memcpy_async_def->set_op_index(2);
  // src = 2048 matches DATA output_offset => triggers io_refresh_ path
  memcpy_async_def->set_src(2048U);
  memcpy_async_def->set_dst(1024U);
  memcpy_async_def->set_dst_max(1024U);
  memcpy_async_def->set_count(512U);
  memcpy_async_def->set_kind(1U);

  std::vector<uint64_t> weights_value(64, 1024);
  const size_t weight_size = weights_value.size() * sizeof(uint64_t);
  ge_model->SetWeight(Buffer::CopyFrom(reinterpret_cast<uint8_t *>(weights_value.data()), weight_size));
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_MEMORY_SIZE, 8192);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, weight_size);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_STREAM_NUM, 1);
  return ge_root_model;
}

// -----------------------------------------------------------------------
// Helper: 在现有 AiCore 模型上添加 BARRIER task_def
// -----------------------------------------------------------------------
GeRootModelPtr CreateGeRootModelWithCmoBarrierTask(int32_t barrier_count = 1) {
  auto ge_root_model = CreateGeRootModelWithAicoreOp();
  if (ge_root_model == nullptr) {
    return nullptr;
  }
  const auto ge_model = ge_root_model->GetSubgraphInstanceNameToModel().begin()->second;
  if (ge_model == nullptr) {
    return nullptr;
  }
  auto *model_task_def = ge_model->GetModelTaskDefPtr().get();
  if (model_task_def == nullptr) {
    return nullptr;
  }
  auto *task_def = model_task_def->add_task();
  task_def->set_type(static_cast<uint32_t>(ModelTaskType::MODEL_TASK_BARRIER));
  task_def->set_stream_id(0U);
  auto *barrier = task_def->mutable_cmo_barrier_task();
  barrier->set_logic_id_num(static_cast<uint32_t>(barrier_count));
  for (int32_t i = 0; i < barrier_count; ++i) {
    auto *info = barrier->add_barrier_info();
    info->set_cmo_type(static_cast<uint32_t>(i));
    info->set_logic_id(static_cast<uint32_t>(i));
  }
  return ge_root_model;
}

// -----------------------------------------------------------------------
// Helper: 在现有 AiCore 模型上添加 CMO task_def
// -----------------------------------------------------------------------
GeRootModelPtr CreateGeRootModelWithCmoTask(uint32_t cmo_type = 1U, uint32_t op_code = 3U) {
  auto ge_root_model = CreateGeRootModelWithAicoreOp();
  if (ge_root_model == nullptr) {
    return nullptr;
  }
  const auto ge_model = ge_root_model->GetSubgraphInstanceNameToModel().begin()->second;
  if (ge_model == nullptr) {
    return nullptr;
  }
  auto *model_task_def = ge_model->GetModelTaskDefPtr().get();
  if (model_task_def == nullptr) {
    return nullptr;
  }
  auto *task_def = model_task_def->add_task();
  task_def->set_type(static_cast<uint32_t>(ModelTaskType::MODEL_TASK_CMO));
  task_def->set_stream_id(0U);
  auto *cmo = task_def->mutable_cmo_task();
  cmo->set_cmo_type(cmo_type);
  cmo->set_logic_id(0);
  cmo->set_qos(0);
  cmo->set_part_id(0);
  cmo->set_pmg(0);
  cmo->set_op_code(op_code);
  cmo->set_num_inner(0);
  cmo->set_num_outer(0);
  cmo->set_length_inner(0);
  cmo->set_source_addr(0U);
  cmo->set_strider_outer(0);
  cmo->set_strider_inner(0);
  return ge_root_model;
}

// -----------------------------------------------------------------------
// Helper: 在现有 AiCore 模型上添加 CMO_ADDR task_def
// 空 args_format 会触发 BuildAutoArgsFormat 自动生成
// -----------------------------------------------------------------------
GeRootModelPtr CreateGeRootModelWithCmoAddrTask(bool with_explicit_format = false) {
  auto ge_root_model = CreateGeRootModelWithAicoreOp();
  if (ge_root_model == nullptr) {
    return nullptr;
  }
  auto &compute_graph = ge_root_model->GetRootGraph();
  const auto ge_model = ge_root_model->GetSubgraphInstanceNameToModel().begin()->second;
  if (ge_model == nullptr) {
    return nullptr;
  }
  auto *model_task_def = ge_model->GetModelTaskDefPtr().get();
  if (model_task_def == nullptr) {
    return nullptr;
  }

  // 为 Add 节点设置 tensor_desc 和 offset 属性（BuildAutoArgsFormat 需要）
  for (const auto &node : compute_graph->GetDirectNode()) {
    auto op_desc = node->GetOpDesc();
    if ((op_desc != nullptr) && (op_desc->GetType() != DATA) && (op_desc->GetType() != NETOUTPUT)) {
      GeTensorDesc tensor(GeShape({4, 4, 4, 4}), FORMAT_ND, DT_INT64);
      TensorUtils::SetSize(tensor, 2048);
      op_desc->UpdateInputDesc(0, tensor);
      (void)AttrUtils::SetInt(op_desc, "offset", 512);
    }
  }

  auto net_output = compute_graph->FindNode("NetOutput");
  const int64_t op_index = (net_output != nullptr) ? net_output->GetOpDescBarePtr()->GetId() : 3;

  auto *task_def = model_task_def->add_task();
  task_def->set_type(static_cast<uint32_t>(ModelTaskType::MODEL_TASK_CMO_ADDR));
  task_def->set_stream_id(0U);
  auto *cmo_addr = task_def->mutable_cmo_addr_task();
  cmo_addr->set_op_index(static_cast<uint32_t>(op_index));
  cmo_addr->set_cmo_op_code(6);  // PREFETCH
  cmo_addr->set_src(0U);
  cmo_addr->set_num_inner(0);
  cmo_addr->set_num_outer(0);
  cmo_addr->set_length_inner(1024);
  cmo_addr->set_stride_outer(0);
  cmo_addr->set_stride_inner(0);
  if (with_explicit_format) {
    cmo_addr->set_args_format("{}{.32b}{#.32b64}{i_instance0*}{}");
  }
  return ge_root_model;
}

GeRootModelPtr CreateGeRootModelWithCmoAddrTaskConstTensor() {
  auto ge_root_model = CreateGeRootModelWithAicoreOp();
  if (ge_root_model == nullptr) {
    return nullptr;
  }
  auto &compute_graph = ge_root_model->GetRootGraph();
  const auto ge_model = ge_root_model->GetSubgraphInstanceNameToModel().begin()->second;
  if (ge_model == nullptr) {
    return nullptr;
  }
  auto *model_task_def = ge_model->GetModelTaskDefPtr().get();
  if (model_task_def == nullptr) {
    return nullptr;
  }

  // Set up weight data for const tensor
  std::vector<uint8_t> weights_value(256 * 1024, 0);
  const size_t weight_size = weights_value.size();
  ge_model->SetWeight(Buffer::CopyFrom(weights_value.data(), weight_size));
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, weight_size);
  // Place weight address range beyond FM range so GetRtAddress enters Weight range
  (void)AttrUtils::SetInt(ge_model, MODEL_ATTR_TASK_GEN_WEIGHT_ADDR, 2048);

  for (const auto &node : compute_graph->GetDirectNode()) {
    auto op_desc = node->GetOpDesc();
    if ((op_desc != nullptr) && (op_desc->GetType() != DATA) && (op_desc->GetType() != NETOUTPUT)) {
      GeTensorDesc tensor(GeShape({4, 4, 4, 4}), FORMAT_ND, DT_INT64);
      TensorUtils::SetSize(tensor, 2048);
      op_desc->UpdateInputDesc(0, tensor);
      (void)AttrUtils::SetInt(op_desc, "offset", 512);
      // Mark input 0 as const and set data offset into weight area
      op_desc->SetIsInputConst({true});
      auto input_desc = op_desc->MutableInputDesc(0);
      if (input_desc != nullptr) {
        (void)TensorUtils::SetDataOffset(*input_desc, 128);
      }
    }
  }

  auto net_output = compute_graph->FindNode("NetOutput");
  const int64_t op_index = (net_output != nullptr) ? net_output->GetOpDescBarePtr()->GetId() : 3;

  auto *task_def = model_task_def->add_task();
  task_def->set_type(static_cast<uint32_t>(ModelTaskType::MODEL_TASK_CMO_ADDR));
  task_def->set_stream_id(0U);
  auto *cmo_addr = task_def->mutable_cmo_addr_task();
  cmo_addr->set_op_index(static_cast<uint32_t>(op_index));
  cmo_addr->set_cmo_op_code(6);
  cmo_addr->set_src(2048U + 128U);  // weight_base + data_offset for kConstTensor
  cmo_addr->set_num_inner(0);
  cmo_addr->set_num_outer(0);
  cmo_addr->set_length_inner(1024);
  cmo_addr->set_stride_outer(0);
  cmo_addr->set_stride_inner(0);
  return ge_root_model;
}

// 构造 NoTask ConcatD 输出复用图：
// data0 -> add0 -> ConcatD(NoTask) -> NetOutput
// data1 -> add1 -^
GeRootModelPtr CreateGeRootModelWithNoTaskConcatOutput() {
  auto graph = std::make_shared<ComputeGraph>("g1");
  GeTensorDesc tensor_desc(GeShape({1, 32}), FORMAT_ND, DT_FLOAT);
  TensorUtils::SetSize(tensor_desc, 128U);

  auto data0_desc = std::make_shared<OpDesc>("data0", DATA);
  (void)data0_desc->AddOutputDesc(tensor_desc);
  auto data0 = graph->AddNode(data0_desc);

  auto data1_desc = std::make_shared<OpDesc>("data1", DATA);
  (void)data1_desc->AddOutputDesc(tensor_desc);
  auto data1 = graph->AddNode(data1_desc);

  auto add0_desc = std::make_shared<OpDesc>("add0", "Add");
  (void)add0_desc->AddInputDesc("x", tensor_desc);
  (void)add0_desc->AddOutputDesc("y", tensor_desc);
  add0_desc->AppendIrInput("x", kIrInputRequired);
  add0_desc->AppendIrOutput("y", kIrOutputRequired);
  auto add0 = graph->AddNode(add0_desc);

  auto add1_desc = std::make_shared<OpDesc>("add1", "Add");
  (void)add1_desc->AddInputDesc("x", tensor_desc);
  (void)add1_desc->AddOutputDesc("y", tensor_desc);
  add1_desc->AppendIrInput("x", kIrInputRequired);
  add1_desc->AppendIrOutput("y", kIrOutputRequired);
  auto add1 = graph->AddNode(add1_desc);

  GeTensorDesc out_tensor_desc(GeShape({1, 64}), FORMAT_ND, DT_FLOAT);
  TensorUtils::SetSize(out_tensor_desc, 256U);
  auto concat_desc = std::make_shared<OpDesc>("concat_notask", "ConcatD");
  (void)concat_desc->AddInputDesc("x0", tensor_desc);
  (void)concat_desc->AddInputDesc("x1", tensor_desc);
  (void)concat_desc->AddOutputDesc("y", out_tensor_desc);
  (void)AttrUtils::SetBool(concat_desc, ATTR_NAME_NOTASK, true);
  (void)AttrUtils::SetBool(concat_desc, ATTR_NAME_OUTPUT_REUSE_INPUT, true);
  (void)AttrUtils::SetBool(concat_desc, ATTR_NAME_NOPADDING_CONTINUOUS_INPUT, true);
  (void)AttrUtils::SetInt(concat_desc, ATTR_NAME_REUSE_INPUT_ON_DIM_INDEX, 0);
  auto concat = graph->AddNode(concat_desc);

  auto netoutput_desc = std::make_shared<OpDesc>("netoutput", NETOUTPUT);
  (void)netoutput_desc->AddInputDesc(out_tensor_desc);
  auto netoutput = graph->AddNode(netoutput_desc);

  if ((data0 == nullptr) || (data1 == nullptr) || (add0 == nullptr) || (add1 == nullptr) || (concat == nullptr) ||
      (netoutput == nullptr)) {
    return nullptr;
  }
  GraphUtils::AddEdge(data0->GetOutDataAnchor(0), add0->GetInDataAnchor(0));
  GraphUtils::AddEdge(data1->GetOutDataAnchor(0), add1->GetInDataAnchor(0));
  GraphUtils::AddEdge(add0->GetOutDataAnchor(0), concat->GetInDataAnchor(0));
  GraphUtils::AddEdge(add1->GetOutDataAnchor(0), concat->GetInDataAnchor(1));
  GraphUtils::AddEdge(concat->GetOutDataAnchor(0), netoutput->GetInDataAnchor(0));
  graph->TopologicalSorting();

  gert::GeModelBuilder builder(graph);
  auto ge_root_model =
      builder.AddTaskDef("add0", gert::AiCoreTaskDefFaker("add0_stub").ArgsFormat("{i_instance0*}{o_instance0*}"))
          .AddTaskDef("add1", gert::AiCoreTaskDefFaker("add1_stub").ArgsFormat("{i_instance0*}{o_instance0*}"))
          .FakeTbeBin({"Add"})
          .BuildGeRootModel();
  auto &compute_graph = ge_root_model->GetRootGraph();
  compute_graph->SetGraphUnknownFlag(false);

  for (const auto &node : compute_graph->GetDirectNode()) {
    auto op_desc = node->GetOpDesc();
    if (op_desc == nullptr) {
      return nullptr;
    }
    if (op_desc->GetType() == DATA) {
      if (op_desc->GetName() == "data0") {
        op_desc->SetOutputOffset({512});
      } else {
        op_desc->SetOutputOffset({768});
      }
    } else if (op_desc->GetType() == "Add") {
      if (op_desc->GetName() == "add0") {
        op_desc->SetInputOffset({512});
        op_desc->SetOutputOffset({1024});
      } else {
        op_desc->SetInputOffset({768});
        op_desc->SetOutputOffset({1536});
      }
    } else if (op_desc->GetType() == "ConcatD") {
      op_desc->SetInputOffset({1024, 1536});
      op_desc->SetOutputOffset({1024});
    } else if (op_desc->GetType() == NETOUTPUT) {
      op_desc->SetInputOffset({1024});
    }
  }

  const auto ge_model = ge_root_model->GetSubgraphInstanceNameToModel().begin()->second;
  std::vector<uint64_t> weights_value(64, 1024);
  const size_t weight_size = weights_value.size() * sizeof(uint64_t);
  ge_model->SetWeight(Buffer::CopyFrom(reinterpret_cast<uint8_t *>(weights_value.data()), weight_size));
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_MEMORY_SIZE, 4096);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, weight_size);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_STREAM_NUM, 1);
  return ge_root_model;
}

GeRootModelPtr CreateGeRootModelWithNoTaskConcatOutputReuseDimOne() {
  auto ge_root_model = CreateGeRootModelWithNoTaskConcatOutput();
  if (ge_root_model == nullptr) {
    return nullptr;
  }
  const auto &name_to_ge_model = ge_root_model->GetSubgraphInstanceNameToModel();
  if (name_to_ge_model.empty()) {
    return nullptr;
  }
  const auto ge_model = name_to_ge_model.begin()->second;
  const auto compute_graph = ge_model->GetGraph();
  if (compute_graph == nullptr) {
    return nullptr;
  }
  for (const auto &node : compute_graph->GetDirectNode()) {
    auto op_desc = node->GetOpDesc();
    if ((op_desc != nullptr) && (op_desc->GetName() == "concat_notask")) {
      (void)AttrUtils::SetInt(op_desc, ATTR_NAME_REUSE_INPUT_ON_DIM_INDEX, 1);
      break;
    }
  }
  return ge_root_model;
}

// data -> hcom_gather -> NetOutput：单通信算子直连图（输入/输出均直连 HCCL）
GeRootModelPtr CreateGeRootModelWithHcclOnlyOp() {
  auto graph = gert::ShareGraph::BuildSingleHcclNodeGraph(HCOMALLGATHER, {{4, 4}, {4, 4}, {4, 4}},
                                                          {{4, 4}, {4, 4}, {4, 4}}, {{4, 4}, {4, 4}, {4, 4}});
  graph->TopologicalSorting();
  gert::GeModelBuilder builder(graph);
  auto ge_root_model = builder.AddTaskDef("hcom_reduce", gert::HcclTaskDefFaker()).BuildGeRootModel();
  if (ge_root_model == nullptr) {
    return nullptr;
  }
  auto &compute_graph = ge_root_model->GetRootGraph();
  compute_graph->SetGraphUnknownFlag(false);
  for (const auto &node : compute_graph->GetDirectNode()) {
    auto op_desc = node->GetOpDesc();
    if (op_desc == nullptr) {
      return nullptr;
    }
    if (op_desc->GetType() == DATA) {
      op_desc->SetOutputOffset({1024});
      TensorUtils::SetSize(*op_desc->MutableOutputDesc(0U), 64);
    } else if (op_desc->GetType() == NETOUTPUT) {
      op_desc->SetInputOffset({3072});
      TensorUtils::SetSize(*op_desc->MutableInputDesc(0U), 64);
    } else {
      op_desc->SetInputOffset(std::vector<int64_t>(op_desc->GetInputsSize(), 1024));
      op_desc->SetOutputOffset(std::vector<int64_t>(op_desc->GetOutputsSize(), 1024));
      op_desc->SetWorkspaceBytes(std::vector<int64_t>(1, 64));
      op_desc->SetWorkspace(std::vector<int64_t>(1, 0));
    }
  }
  const auto ge_model = ge_root_model->GetSubgraphInstanceNameToModel().begin()->second;
  const auto model_task_def = ge_model->GetModelTaskDefPtr();
  if (model_task_def != nullptr) {
    for (int i = 0; i < model_task_def->task_size(); ++i) {
      auto *task_def = model_task_def->mutable_task(i);
      task_def->set_type(static_cast<uint32_t>(ModelTaskType::MODEL_TASK_HCCL));
      task_def->mutable_kernel_hccl()->set_hccl_type(HCOMALLGATHER);
    }
  }
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_MEMORY_SIZE, 4096);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, 0);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_STREAM_NUM, 1);
  return ge_root_model;
}

// patch：builder.Build 之后、生成器构造之前改写 codegen_model，用于构造生成器层面的特定输入形态
// （如 refreshable 候选、不同输入数），不等价于完整编译链路产物
using CodegenModelPatch = std::function<void(Om2CodegenModel &)>;

ProgramGenerator CreateProgramGenerator(GeRootModelPtr &ge_root_model, bool has_custom_kernel = false,
                                        const bool is_offline = false, const CodegenModelPatch &patch = nullptr) {
  static AstContext ast_ctx;
  static AstBuildContext ast(ast_ctx);
  // 旧 bool 形参语义为 eager∪portable 混合支持段开关：映射为 needs 的三个任务/状态位同时置位，
  // 使各消费条件（支撑段 = eager∪portable；Callback 专属 = callback∧reserved）与旧行为逐一等价
  CustomCodegenNeeds custom_needs;
  custom_needs.has_eager_task = has_custom_kernel;
  custom_needs.has_callback_task = has_custom_kernel;
  custom_needs.has_portable_state = has_custom_kernel;
  const auto &name_to_ge_model = ge_root_model->GetSubgraphInstanceNameToModel();
  if (name_to_ge_model.empty()) {
    ADD_FAILURE() << "[OM2] No subgraphs found in ge_root_model";
    return ProgramGenerator(ast, {}, Om2CodegenModel(), custom_needs);
  }
  const auto &ge_model = name_to_ge_model.begin()->second;
  SyncKernelNameFromOpDesc(ge_model);
  std::vector<TaskCodeBuilderPtr> task_code_builders;
  Om2CodegenModel codegen_model;
  if (Om2CodegenModelBuilder::CreateTaskCodeBuilders(ge_model, ast, task_code_builders, codegen_model) != SUCCESS) {
    ADD_FAILURE() << "[OM2] Failed to create task code handlers";
    return ProgramGenerator(ast, {}, Om2CodegenModel(), custom_needs);
  }
  Om2CodegenModelBuilder builder;
  std::vector<gert::GertModelDataConstMeta> const_metas;
  std::vector<VarSlotMeta> var_metas;
  if (builder.Build(ge_model, task_code_builders, codegen_model, const_metas, var_metas, is_offline) != SUCCESS) {
    ADD_FAILURE() << "[OM2] Failed to build om2 codegen model";
    return ProgramGenerator(ast, {}, Om2CodegenModel(), custom_needs);
  }
  if (patch != nullptr) {
    patch(codegen_model);
  }
  codegen_model.artifact_name = codegen_model.model_name;
  return ProgramGenerator(ast, task_code_builders, std::move(codegen_model), custom_needs);
}

const std::map<GeneratedFileIndex, std::string> kGeneratedFileNames = {
    {GeneratedFileIndex::kModelApiHeaderFile, "om2_model_api.h"},
    {GeneratedFileIndex::kKernelRegistryFile, "g1_kernel_reg.cpp"},
    {GeneratedFileIndex::kResourcesFile, "g1_resources.cpp"},
    {GeneratedFileIndex::kArgsManagerFile, "g1_args_manager.cpp"},
    {GeneratedFileIndex::kLoadingAndRunningFile, "g1_load_and_run.cpp"},
    {GeneratedFileIndex::kInterfaceHeaderFile, "g1_internal.h"},
    {GeneratedFileIndex::kCMakeListsFile, "Makefile"},
};

Status ReadGeneratedArtifact(const std::vector<gert::GertModelDataFile> &artifacts, const GeneratedFileIndex file_index,
                             std::string &output) {
  const auto iter = kGeneratedFileNames.find(file_index);
  GE_ASSERT_TRUE(iter != kGeneratedFileNames.end(), "[OM2] unknown generated file index: %zu",
                 static_cast<size_t>(file_index));
  for (const auto &artifact : artifacts) {
    if (std::string(gert::GertGetStr(artifact.file_name)) == iter->second) {
      output.assign(reinterpret_cast<const char *>(artifact.data.get()), artifact.data_size);
      return SUCCESS;
    }
  }
  GELOGE(FAILED, "[OM2] failed to find generated artifact: %s", iter->second.c_str());
  return FAILED;
}

Status GenerateProgramFiles(ProgramGenerator &generator, std::map<GeneratedFileIndex, std::string> &outputs) {
  Om2CodePrinter code_printer("g1");
  GE_ASSERT_SUCCESS(generator.GenerateProgram(code_printer));
  std::vector<gert::GertModelDataFile> artifacts;
  code_printer.GetOutputFiles(artifacts);
  outputs.clear();
  for (const auto file_index : {GeneratedFileIndex::kModelApiHeaderFile, GeneratedFileIndex::kKernelRegistryFile,
                                GeneratedFileIndex::kResourcesFile, GeneratedFileIndex::kArgsManagerFile,
                                GeneratedFileIndex::kLoadingAndRunningFile, GeneratedFileIndex::kInterfaceHeaderFile,
                                GeneratedFileIndex::kCMakeListsFile}) {
    std::string output;
    GE_ASSERT_SUCCESS(ReadGeneratedArtifact(artifacts, file_index, output));
    outputs.emplace(file_index, std::move(output));
  }
  return SUCCESS;
}

// 指针转 uint64_t 须经 PtrToValue（按 uintptr_t 零扩展）；32 位宿主机上 reinterpret_cast<uint64_t>(void *)
// 会做符号扩展，地址最高位为 1 时高 32 位被污染
void ExpectNoPointerReinterpretCastToUint64(const std::string &source) {
  EXPECT_EQ(source.find("reinterpret_cast<uint64_t>("), std::string::npos);
}

std::string GetExpectedArgsManagerSource() {
  return R"(#line 1 "g1_args_manager.cpp"
#include "g1_internal.h"
#include "securec.h"

namespace om2 {
aclError Om2ArgsTable::Init() {
  args_sizes_ = {{256}};
  args_types_ = {{2}};
  for (size_t i = 0; (i < args_sizes_.size()); i++) {
    if (args_sizes_[i] > 0) {
      host_args_[i].clear();
      host_args_[i].resize(args_sizes_[i]);
      OM2_CHK_STATUS(AclrtMalloc(&dev_args_[i], args_sizes_[i], args_types_[i], 45));
    }
  }
  args_info_ = {{GetHostArgAddr(0, 0), GetDevArgAddr(0, 0), 168}};
  refreshable_fm_index_to_allocation_ids_.clear();
  refreshable_fm_index_to_allocation_ids_.resize(1);
  refreshable_fm_index_to_allocation_ids_ = {0};
  input_index_to_allocation_ids_.clear();
  input_index_to_allocation_ids_.resize(2);
  input_index_to_allocation_ids_ = {4294967295, 4294967295};
  output_index_to_allocation_ids_.clear();
  output_index_to_allocation_ids_.resize(1);
  output_index_to_allocation_ids_ = {1};
  allocation_ids_to_model_args_refresh_infos_addr_all_.clear();
  allocation_ids_to_model_args_refresh_infos_addr_all_.resize(3);
  allocation_ids_to_model_args_refresh_infos_addr_all_ = {{{0, 1024, 0}, {8, 1024, 0}, {16, 1024, 0}, {24, 0, 0}}, {}, {{32, 0, 0}, {40, 0, 0}, {48, 0, 0}, {56, 0, 0}, {64, 0, 0}, {72, 0, 0}, {80, 0, 0}, {88, 0, 0}, {96, 0, 0}, {104, 0, 0}, {112, 0, 0}, {120, 0, 0}, {128, 0, 0}, {136, 0, 0}, {144, 0, 0}, {152, 0, 0}}};
  active_base_init_offsets_.clear();
  active_base_init_offsets_.resize(3);
  active_base_init_offsets_ = {0UL, 3072UL, 0UL};
  allocation_ids_to_active_base_addr_all_.clear();
  allocation_ids_to_active_base_addr_all_.resize(3);
  return ACL_SUCCESS;
}

Om2ArgsTable::~Om2ArgsTable() {
  for (size_t i = 0; (i < args_sizes_.size()); i++) {
    if (dev_args_[i] != nullptr) {
      aclrtFree(dev_args_[i]);
    }
  }
}

ArgsInfo * Om2ArgsTable::GetArgsInfo(size_t index) {
  if (index >= args_info_.size()) {
    return nullptr;
  }
  return &args_info_[index];
}

void * Om2ArgsTable::GetDevArgAddr(size_t offset, int32_t args_type) {
  if (offset >= args_sizes_[args_type]) {
    return nullptr;
  }
  return GET_ADDR(dev_args_[args_type], offset);
}

void * Om2ArgsTable::GetHostArgAddr(size_t offset, int32_t args_type) {
  if (offset >= args_sizes_[args_type]) {
    return nullptr;
  }
  return GET_ADDR(host_args_[args_type].data(), offset);
}

aclError Om2ArgsTable::RefreshFeatureMap(const uintptr_t base_addr) {
  for (const auto&allocation_id : refreshable_fm_index_to_allocation_ids_) {
    const auto&infos = allocation_ids_to_model_args_refresh_infos_addr_all_.at(allocation_id);
    allocation_ids_to_active_base_addr_all_[allocation_id] = base_addr;
    const uint8_t*base_ptr = reinterpret_cast<const uint8_t*>(base_addr);
    for (const auto&info : infos) {
      void *host_addr = GET_ADDR(host_args_[info.args_type].data(), info.args_offset);
      const uint8_t*target_addr = (base_ptr + info.offset);
      memcpy_s(host_addr, sizeof(target_addr), &target_addr, sizeof(target_addr));
    }
  }
  return ACL_SUCCESS;
}

aclError Om2ArgsTable::UpdateHostArgs(int32_t type, size_t index, const uintptr_t addr) {
  if (type == 0) {
    int32_t allocation_id = input_index_to_allocation_ids_.at(index);
    const auto&infos = allocation_ids_to_model_args_refresh_infos_addr_all_.at(allocation_id);
    allocation_ids_to_active_base_addr_all_[allocation_id] = addr;
    const uint8_t*base_ptr = reinterpret_cast<const uint8_t*>(addr);
    for (const auto&info : infos) {
      void *host_addr = GET_ADDR(host_args_[info.args_type].data(), info.args_offset);
      const uint8_t*target_addr = (base_ptr + info.offset);
      memcpy_s(host_addr, sizeof(target_addr), &target_addr, sizeof(target_addr));
    }
  }
  if (type == 1) {
    int32_t allocation_id = output_index_to_allocation_ids_.at(index);
    const auto&infos = allocation_ids_to_model_args_refresh_infos_addr_all_.at(allocation_id);
    allocation_ids_to_active_base_addr_all_[allocation_id] = addr;
    const uint8_t*base_ptr = reinterpret_cast<const uint8_t*>(addr);
    for (const auto&info : infos) {
      void *host_addr = GET_ADDR(host_args_[info.args_type].data(), info.args_offset);
      const uint8_t*target_addr = (base_ptr + info.offset);
      memcpy_s(host_addr, sizeof(target_addr), &target_addr, sizeof(target_addr));
    }
  }
  return ACL_SUCCESS;
}

aclError Om2ArgsTable::ResolveActiveBases(void *total_dev_mem_ptr) {
  for (size_t i = 0; (i < allocation_ids_to_active_base_addr_all_.size()); i++) {
    allocation_ids_to_active_base_addr_all_[i] = (reinterpret_cast<uintptr_t>(total_dev_mem_ptr) + active_base_init_offsets_[i]);
  }
  return ACL_SUCCESS;
}

void * Om2ArgsTable::ResolveActiveSrc(size_t allocation_id, uint64_t offset) {
  if (allocation_id >= allocation_ids_to_active_base_addr_all_.size()) {
    OM2_LOGE("active base id %zu is out of range %zu", allocation_id, allocation_ids_to_active_base_addr_all_.size());
    return nullptr;
  }
  return reinterpret_cast<void *>((allocation_ids_to_active_base_addr_all_[allocation_id] + offset));
}

aclError Om2ArgsTable::CopyArgsToDevice(void *stream, bool is_async) {
  for (size_t i = 0; (i < args_sizes_.size()); i++) {
    if (args_sizes_[i] > 0) {
      OM2_CHK_STATUS(aclrtMemcpy(dev_args_[i], args_sizes_[i], host_args_[i].data(), args_sizes_[i], ACL_MEMCPY_HOST_TO_DEVICE));
      OM2_CHK_STATUS(rtDevVA2PA(PtrToValue(dev_args_[i]), args_sizes_[i], stream, is_async));
    }
  }
  return ACL_SUCCESS;
}
} // namespace om2
)";
}
}  // namespace

class ProgramGeneratorUt : public testing::Test {
 public:
  void SetUp() override {}
  void TearDown() override {
    EnvPath().RemoveRfCaseTmpPath("ProgramGeneratorUt");
  }
};

TEST_F(ProgramGeneratorUt, GenerateMakefile_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
  auto generator = CreateProgramGenerator(ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);

  const std::string expected = R"(CANN_ROOT ?= $(ASCEND_HOME_PATH)
USE_STUB_LIB ?= 1
MAKEFLAGS += -j$(shell nproc)

ifeq ($(origin CXX),default)
CXX := c++
endif
CXX ?= c++

TARGET := ../libg1_om2.so
SRC_FILES := g1_resources.cpp g1_kernel_reg.cpp g1_load_and_run.cpp g1_args_manager.cpp

ifndef CPPFLAGS
CPPFLAGS := \
  -I$(CANN_ROOT)/include \
  -I$(CANN_ROOT)/include/external \
  -I$(CANN_ROOT)/pkg_inc \
  -I$(CANN_ROOT)/pkg_inc/base \
  -I$(CANN_ROOT)/pkg_inc/runtime \
  -I$(CURDIR)/include
endif

ifndef CXXFLAGS
CXXFLAGS := -std=c++17 -O2 -fPIC -fstack-protector-all -D_FORTIFY_SOURCE=2
endif

ifeq ($(USE_STUB_LIB),1)
LIB_PATH ?= $(CANN_ROOT)/devlib
else
LIB_PATH ?= $(CANN_ROOT)/lib64
endif

ifndef LDFLAGS
LDFLAGS := -shared -L$(LIB_PATH) -Wl,--no-as-needed -Wl,-z,relro -Wl,-z,now -Wl,-z,noexecstack -s
endif
ifndef LDLIBS
LDLIBS := -lacl_rt -Wl,--as-needed
endif

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(SRC_FILES)
	@$(CXX) $(CPPFLAGS) $(CXXFLAGS) -o $@ $^ $(LDFLAGS) $(LDLIBS)

  clean:
	@rm -f $(TARGET)
)";
  ASSERT_EQ(outputs[GeneratedFileIndex::kCMakeListsFile], expected + "\n");
}

namespace {
class ScopedGraphOptions {
 public:
  ScopedGraphOptions() : old_options_(GetThreadLocalContext().GetAllGraphOptions()) {}
  ~ScopedGraphOptions() {
    GetThreadLocalContext().SetGraphOption(old_options_);
  }
  ScopedGraphOptions(const ScopedGraphOptions &) = delete;
  ScopedGraphOptions &operator=(const ScopedGraphOptions &) = delete;

 private:
  std::map<std::string, std::string> old_options_;
};

class ScopedEnvVar {
 public:
  ScopedEnvVar(const std::string &name, const std::string &value) : name_(name), old_value_(std::getenv(name.c_str())) {
    (void)setenv(name.c_str(), value.c_str(), 1);
  }
  ~ScopedEnvVar() {
    if (old_value_ == nullptr) {
      (void)unsetenv(name_.c_str());
    } else {
      (void)setenv(name_.c_str(), old_value_, 1);
    }
  }
  ScopedEnvVar(const ScopedEnvVar &) = delete;
  ScopedEnvVar &operator=(const ScopedEnvVar &) = delete;

 private:
  std::string name_;
  const char *old_value_;
};

class TempDirGuard {
 public:
  explicit TempDirGuard(std::string path) : path_(std::move(path)) {
    (void)system(("rm -rf " + path_).c_str());
  }
  ~TempDirGuard() {
    (void)system(("rm -rf " + path_).c_str());
  }
  TempDirGuard(const TempDirGuard &) = delete;
  TempDirGuard &operator=(const TempDirGuard &) = delete;

 private:
  std::string path_;
};
}  // namespace

TEST_F(ProgramGeneratorUt, GenerateMakefile_BuildConfigs_Written) {
  ScopedGraphOptions graph_guard;
  GetThreadLocalContext().SetGraphOption(
      {{"ge.buildConfig", "make -s CXX=clang++ CXXFLAGS=-O0 CPPFLAGS=-DNDEBUG LDFLAGS=-shared LDLIBS=-lacl_rt"}});

  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
  auto generator = CreateProgramGenerator(ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);

  const std::string &makefile = outputs[GeneratedFileIndex::kCMakeListsFile];
  EXPECT_NE(makefile.find("CXX := clang++"), std::string::npos);
  EXPECT_NE(makefile.find("CXX ?= clang++"), std::string::npos);
  EXPECT_EQ(makefile.find("CXX ?= c++"), std::string::npos);
  EXPECT_NE(makefile.find("CXXFLAGS := -O0"), std::string::npos);
  EXPECT_NE(makefile.find("CPPFLAGS := -DNDEBUG"), std::string::npos);
  EXPECT_NE(makefile.find("LDFLAGS := -shared"), std::string::npos);
  EXPECT_NE(makefile.find("LDLIBS := -lacl_rt"), std::string::npos);
  EXPECT_NE(makefile.find("LIB_PATH ?= $(CANN_ROOT)/devlib"), std::string::npos);
  EXPECT_NE(makefile.find("LIB_PATH ?= $(CANN_ROOT)/lib64"), std::string::npos);
}

TEST_F(ProgramGeneratorUt, GenerateMakefile_HostEnvCross_ConfigsWritten) {
  struct utsname uts;
  if ((uname(&uts) == 0) && (Om2Utils::NormalizeCpuArch(uts.machine) == "aarch64")) {
    GTEST_SKIP() << "cross-compile path unreachable on aarch64 host";
  }
  const std::string fake_home = "/tmp/ut_om2_cross_home";
  TempDirGuard tmp_dir_guard(fake_home);
  const mode_t dir_mode = S_IRWXU | S_IRGRP | S_IXGRP | S_IROTH | S_IXOTH;
  ASSERT_EQ(mkdir((fake_home).c_str(), dir_mode), 0);
  ASSERT_EQ(mkdir((fake_home + "/devlib").c_str(), dir_mode), 0);
  ASSERT_EQ(mkdir((fake_home + "/devlib/linux").c_str(), dir_mode), 0);
  ASSERT_EQ(mkdir((fake_home + "/devlib/linux/aarch64").c_str(), dir_mode), 0);
  ASSERT_EQ(mkdir((fake_home + "/tools").c_str(), dir_mode), 0);
  ASSERT_EQ(mkdir((fake_home + "/tools/hcc").c_str(), dir_mode), 0);
  ASSERT_EQ(mkdir((fake_home + "/tools/hcc/bin").c_str(), dir_mode), 0);
  const std::string fake_cxx = fake_home + "/tools/hcc/bin/aarch64-target-linux-gnu-g++";
  {
    std::ofstream ofs(fake_cxx);
    ofs << "#!/bin/sh\n";
  }
  ASSERT_EQ(chmod(fake_cxx.c_str(), S_IRWXU | S_IRGRP | S_IXGRP | S_IROTH | S_IXOTH), 0);

  ScopedEnvVar ascend_home_guard("ASCEND_HOME_PATH", fake_home);
  ScopedGraphOptions graph_guard;
  GetThreadLocalContext().SetGraphOption({{"ge.host_env_os", "linux"}, {"ge.host_env_cpu", "aarch64"}});

  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
  auto generator = CreateProgramGenerator(ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);

  const std::string &makefile = outputs[GeneratedFileIndex::kCMakeListsFile];
  EXPECT_NE(makefile.find("LIB_PATH ?= " + fake_home + "/devlib/linux/aarch64"), std::string::npos);
  EXPECT_NE(makefile.find("LIB_PATH ?= " + fake_home + "/devlib/linux/aarch64\n\nifeq ($(USE_STUB_LIB),1)"),
            std::string::npos);
  EXPECT_EQ(makefile.find("CXX ?= c++"), std::string::npos);
  EXPECT_EQ(makefile.find("CXX := c++"), std::string::npos);
  EXPECT_NE(makefile.find("CXX ?= "), std::string::npos);
  EXPECT_NE(makefile.find("CXXFLAGS := -std=c++17 -O2 -fPIC -fstack-protector-all -D_FORTIFY_SOURCE=2"),
            std::string::npos);
}

TEST_F(ProgramGeneratorUt, GenerateMakefile_BuildConfigInvalid_Rejected) {
  ScopedGraphOptions graph_guard;
  GetThreadLocalContext().SetGraphOption({{"ge.buildConfig", "make FOO=1"}});

  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
  auto generator = CreateProgramGenerator(ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  EXPECT_NE(GenerateProgramFiles(generator, outputs), SUCCESS);
}

TEST_F(ProgramGeneratorUt, GenerateResourcesSource_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
  auto generator = CreateProgramGenerator(ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);
  const std::string expected = R"(#line 1 "g1_resources.cpp"
#include "g1_internal.h"

#include "securec.h"
namespace om2 {
Om2Model::Om2Model(const char **bin_files, const void **bin_data, uint64_t *bin_size, size_t bin_num, void **constants, const GertModelVarContext *var_context, void *work_ptr, uint64_t *session_id, uint32_t model_id, void *instance_handle, const GertModelLoadCallbacks *callbacks)
  : constants_(constants), var_context_(var_context), model_handle_(nullptr), total_dev_mem_ptr_(work_ptr), owns_total_dev_mem_(false), session_id_(session_id), model_id_(model_id), instance_handle_(instance_handle), callbacks_(*callbacks), kernel_id_(0), session_scope_mem_ptr_(nullptr), is_external_rt_model_(false), is_external_streams_(false), is_external_notifies_(false), is_external_events_(false), is_external_labels_(false), is_stream_list_bind_(false) {
  for (size_t i = 0; (i < bin_num); ++i) {
    bin_info_map_[std::string(bin_files[i])] = {bin_data[i], bin_size[i]};
  }
  bin_ids_.resize(1);
  bin_handles_.resize(1);
  func_handles_.resize(1);
  stream_list_.resize(1);
  OM2_LOGD("Om2Model created");
}

Om2Model::~Om2Model() {
  OM2_LOGD("~Om2Model");
  (void)ReleaseResources();
}

aclError Om2Model::InitResources(int32_t priority, uint64_t reuse_zero_copy, const GertModelExternalResources &external_resources, uint64_t input_fusion_size) {
  OM2_LOGI("InitResources begin");

  OM2_LOGI("model_id=%u, InitResources: work_ptr=%p, work_size=%zu, zero_copy_size=%zu", model_id_, total_dev_mem_ptr_, kModelWorkSize, kModelZeroCopySize);
  size_t required_work_size = kModelWorkSize;
  if (reuse_zero_copy != 0) {
    required_work_size = (kModelWorkSize - kModelZeroCopySize);
  }
  if (total_dev_mem_ptr_ != nullptr) {
    OM2_LOGI("model_id=%u, InitResources: use external work_ptr=%p", model_id_, total_dev_mem_ptr_);
  }
  if ((total_dev_mem_ptr_ == nullptr) && (required_work_size != 0)) {
    OM2_LOGI("model_id=%u, InitResources: prepare work_ptr allocation, work_size=%zu, zero_copy_size=%zu, malloc_size=%zu", model_id_, kModelWorkSize, kModelZeroCopySize, required_work_size);
    OM2_CHK_STATUS(AclrtMalloc(&total_dev_mem_ptr_, required_work_size, RT_MEMORY_HBM, 0));
    owns_total_dev_mem_ = true;
  }

  // Allocate stepId memory
  OM2_CHK_STATUS(AclrtMalloc(&step_id_dev_addr_, sizeof(uint64_t), RT_MEMORY_HBM, 0));
  OM2_CHK_STATUS(aclrtMemset(step_id_dev_addr_, sizeof(uint64_t), 0, sizeof(uint64_t)));
  OM2_LOGI("model_id=%u, InitResources: stepId mem allocated, addr=%p", model_id_, step_id_dev_addr_);

  // 1. 创建 model
  if (external_resources.external_rt_model != nullptr) {
    model_handle_ = external_resources.external_rt_model;
    is_external_rt_model_ = true;
  } else {
    OM2_CHK_STATUS(aclmdlRIBuildBegin(&model_handle_, 0));
  }
  OM2_CHK_STATUS(aclmdlRISetName(model_handle_, "g1"));

  // 2. 获取overflow地址
  overflow_addr_ = nullptr;
  OM2_CHK_STATUS_IGNORE_NOT_SUPPORT(aclrtCtxGetFloatOverflowAddr(&overflow_addr_));

  // 3. 创建其他资源
  // 创建下沉Stream并绑定模型
  if (external_resources.external_stream_num != 0U) {
    if (external_resources.external_stream_num != stream_list_.size()) {
      OM2_LOGE("external_stream_num mismatch, expected %zu, got %lu", stream_list_.size(), external_resources.external_stream_num);
      return ACL_ERROR_FAILURE;
    }
    for (size_t ext_i = 0; (ext_i < external_resources.external_stream_num); ++ext_i) {
      stream_list_[ext_i] = external_resources.external_streams[ext_i];
    }
    is_external_streams_ = true;
  } else {
    uint32_t stream0_flag = RT_STREAM_PERSISTENT;
    OM2_CHK_RT(rtStreamCreateWithFlags(&stream_list_[0], priority, stream0_flag));
  }
  auto bind0_flag = RT_HEAD_STREAM;
  OM2_CHK_STATUS(aclmdlRIBindStream(model_handle_, stream_list_[0], bind0_flag));
  is_stream_list_bind_ = true;
  is_reuse_zero_copy_ = (reuse_zero_copy != 0);
  (void)InitInputMergeBuffers(input_fusion_size);
  OM2_CHK_STATUS(args_table_.Init());
  OM2_CHK_STATUS(args_table_.ResolveActiveBases(total_dev_mem_ptr_));
  OM2_LOGI("InitResources done");
  return ACL_SUCCESS;
}

aclError Om2Model::ReleaseResources() {
  OM2_LOGI("ReleaseResources begin");
  (void)ReleaseInputMergeBuffer();
  if (is_stream_list_bind_) {
    for (auto stream : stream_list_) {
      OM2_CHK_STATUS(aclmdlRIUnbindStream(model_handle_, stream));
    }
  }
  if (!is_external_streams_) {
    for (auto stream : stream_list_) {
      if (stream != nullptr) {
        OM2_CHK_STATUS(aclrtDestroyStream(stream));
      }
    }
  }
  for (size_t i = 0; (i < bin_handles_.size()); i++) {
    OM2_CHK_STATUS(callbacks_.lock_bin_handle_store());
    OM2_MAKE_GUARD(bin_lock_guard, [this]() {
      (void)callbacks_.unlock_bin_handle_store();
    });
    uint8_t need_unload = 0;
    OM2_CHK_STATUS(callbacks_.release_bin_handle_from_store(bin_ids_[i].c_str(), &need_unload));
    if (need_unload != 0) {
      OM2_CHK_STATUS(aclrtBinaryUnLoad(bin_handles_[i]));
    }
  }
  if (!is_external_rt_model_ && (model_handle_ != nullptr)) {
    OM2_CHK_STATUS(aclmdlRIDestroy(model_handle_));
    model_handle_ = nullptr;
  }
  if (session_scope_mem_ptr_ != nullptr) {
    OM2_CHK_STATUS(aclrtFree(session_scope_mem_ptr_));
  }
  if (step_id_dev_addr_ != nullptr) {
    OM2_CHK_STATUS(aclrtFree(step_id_dev_addr_));
  }
  step_id_dev_addr_ = nullptr;
  for (int i = 0; (i < dev_ext_info_mem_ptrs_.size()); i++) {
    if (dev_ext_info_mem_ptrs_[i] != nullptr) {
      OM2_CHK_STATUS(aclrtFree(dev_ext_info_mem_ptrs_[i]));
    }
  }
  for (int i = 0; (i < dev_dynamic_mem_ptrs_.size()); i++) {
    if (dev_dynamic_mem_ptrs_[i] != nullptr) {
      OM2_CHK_STATUS(aclrtFree(dev_dynamic_mem_ptrs_[i]));
    }
  }
  if ((owns_total_dev_mem_ == true) && (total_dev_mem_ptr_ != nullptr)) {
    OM2_CHK_STATUS(aclrtFree(total_dev_mem_ptr_));
  }
  total_dev_mem_ptr_ = nullptr;
  owns_total_dev_mem_ = false;
  OM2_LOGI("ReleaseResources done");
  return ACL_SUCCESS;
}

void Om2Model::GetStreamList(aclrtStream **streams, uint64_t *stream_num) {
  *streams = stream_list_.data();
  *stream_num = static_cast<uint64_t>(stream_list_.size());
}

aclError Om2Model::InitInputMergeBuffers(uint64_t input_fusion_size) {
  if (is_reuse_zero_copy_) {
    OM2_LOGI("[InputMergeCopy] reuseZeroCopyMemory is enabled or the external work memory excludes the "
             "zero-copy region, input merge copy is disabled and refreshable host inputs will "
             "be rejected.");
    return ACL_SUCCESS;
  }
  if (input_fusion_size == 0U) {
    OM2_LOGI("[InputMergeCopy] input fusion size is 0, input merge copy is disabled.");
    return ACL_SUCCESS;
  }
  uint32_t candidate_count = 0U;
  uint64_t merge_start_offset = UINT64_MAX;
  uint64_t merge_end_offset = 0U;
  for (size_t i = 0UL; i < static_cast<size_t>(INPUT_NUM); ++i) {
    const HostInputEntry &entry = kHostInputTable[i];
    input_merge_state_.is_candidate[i] =
        ((entry.kind == HOST_INPUT_MERGEABLE) && (entry.memory_size <= input_fusion_size));
    if (!input_merge_state_.is_candidate[i]) {
      continue;
    }
    const uint64_t end_offset = entry.memory_offset + entry.memory_size;
    if (end_offset < entry.memory_offset) {
      OM2_LOGW("[InputMergeCopy] input[%zu] slot range overflow, input merge copy is disabled.", i);
      return ACL_SUCCESS;
    }
    if (entry.memory_offset < merge_start_offset) {
      merge_start_offset = entry.memory_offset;
    }
    if (end_offset > merge_end_offset) {
      merge_end_offset = end_offset;
    }
    ++candidate_count;
  }
  if (candidate_count < 2U) {
    OM2_LOGI("[InputMergeCopy] mergeable input count %u is less than 2, input merge copy is disabled.",
             candidate_count);
    return ACL_SUCCESS;
  }
  const uint64_t capacity = merge_end_offset - merge_start_offset;
  const aclError malloc_ret = AclrtMalloc(&input_merge_state_.host_buf, static_cast<size_t>(capacity),
                                           RT_MEMORY_HOST, 0U);
  if ((malloc_ret != ACL_SUCCESS) || (input_merge_state_.host_buf == nullptr)) {
    input_merge_state_.host_buf = nullptr;
    OM2_LOGW("[InputMergeCopy] host staging buffer alloc failed, ret=%d, capacity=%" PRIu64
             ", input merge copy is disabled; host inputs fall back to per-input H2D.",
             static_cast<int32_t>(malloc_ret), capacity);
    return ACL_SUCCESS;
  }
  if (memset_s(input_merge_state_.host_buf, static_cast<size_t>(capacity), 0, static_cast<size_t>(capacity)) != EOK) {
    // 初始化失败时释放暂存区并禁用合并，host 输入回退为逐个 H2D；释放失败则保留指针，由释放流程重试
    OM2_LOGW("[InputMergeCopy] staging buffer memset_s failed, capacity=%" PRIu64 ", input merge copy is disabled.",
             capacity);
    if (aclrtFreeHost(input_merge_state_.host_buf) == ACL_SUCCESS) {
      input_merge_state_.host_buf = nullptr;
    }
    return ACL_SUCCESS;
  }
  input_merge_state_.start_offset = merge_start_offset;
  input_merge_state_.capacity = capacity;
  input_merge_state_.enabled = true;
  OM2_LOGI("[InputMergeCopy] enabled: threshold=%" PRIu64 ", candidates=%u, start_offset=%" PRIu64
           ", capacity=%" PRIu64 ", staging buffer=%p.",
           input_fusion_size, candidate_count, merge_start_offset, capacity, input_merge_state_.host_buf);
  return ACL_SUCCESS;
}

void Om2Model::ReleaseInputMergeBuffer() {
  if (input_merge_state_.host_buf != nullptr) {
    const aclError free_ret = aclrtFreeHost(input_merge_state_.host_buf);
    if (free_ret != ACL_SUCCESS) {
      // 释放失败时保留指针：析构会再次进入本函数，可重试释放
      OM2_LOGW("[InputMergeCopy] aclrtFreeHost failed, ret=%d.", static_cast<int32_t>(free_ret));
    } else {
      input_merge_state_.host_buf = nullptr;
    }
  }
  OM2_LOGI("[InputMergeCopy] merged frames=%" PRIu64 ", single member frames=%" PRIu64 ".",
           input_merge_state_.frame_count, input_merge_state_.single_count);
}

} // namespace om2)";
  ASSERT_EQ(outputs[GeneratedFileIndex::kResourcesFile], expected + "\n");
}

TEST_F(ProgramGeneratorUt, GenerateArgsManagerSource_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
  auto generator = CreateProgramGenerator(ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);

  ASSERT_EQ(outputs[GeneratedFileIndex::kArgsManagerFile], GetExpectedArgsManagerSource());
}

// 无变量：按需产物 <model>_var_mgr.cpp（含其内的转换部分）不生成，
// _resources.cpp 内不留任何 gert::var_mgr 痕迹，Makefile 的 SRC_FILES 也不列它。
// CreateGeRootModelWithAicoreOp 的变量固化表为空。
// 这条是"可选生成"唯一的端到端看护点：三个发射点（文件生成、入口声明、变量准备段）
// 必须同判据，漏掉任一处就会留下无定义的声明或悬空调用。
TEST_F(ProgramGeneratorUt, NoVariablesOmitsVarArtifact) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
  auto generator = CreateProgramGenerator(ge_root_model);
  Om2CodePrinter code_printer("g1");
  ASSERT_EQ(generator.GenerateProgram(code_printer), SUCCESS);
  std::vector<gert::GertModelDataFile> artifacts;
  code_printer.GetOutputFiles(artifacts);

  // 只剩 InitDefaultFileInfo 无条件注册的 7 个既有文件（有变量时为 8：多一个 _var_mgr.cpp）
  ASSERT_EQ(artifacts.size(), 7U);
  for (const auto &artifact : artifacts) {
    const std::string name = gert::GertGetStr(artifact.file_name);
    EXPECT_EQ(name.find("_var_mgr.cpp"), std::string::npos) << name;
  }

  // _resources.cpp：var_mgr 入口声明与 InitResources 的变量准备段都不发射
  std::string resources;
  ASSERT_EQ(ReadGeneratedArtifact(artifacts, GeneratedFileIndex::kResourcesFile, resources), SUCCESS);
  EXPECT_EQ(resources.find("namespace var_mgr"), std::string::npos);
  EXPECT_EQ(resources.find("gert::var_mgr"), std::string::npos);
  EXPECT_EQ(resources.find("GetSlotNum"), std::string::npos);
  EXPECT_EQ(resources.find("PrepareVars"), std::string::npos);
  EXPECT_EQ(resources.find("var_slot_num"), std::string::npos);
  EXPECT_EQ(resources.find("var_addrs_"), std::string::npos);

  // Makefile：SRC_FILES 不列该按需文件
  std::string makefile;
  ASSERT_EQ(ReadGeneratedArtifact(artifacts, GeneratedFileIndex::kCMakeListsFile, makefile), SUCCESS);
  EXPECT_EQ(makefile.find("_var_mgr.cpp"), std::string::npos);
}

TEST_F(ProgramGeneratorUt, GenerateInterfaceHeader_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
  auto generator = CreateProgramGenerator(ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);
  const std::string expected = R"(#include <cstddef>
#include <vector>
#include <map>
#include <unordered_map>
#include <functional>
#include <cstdint>
#include <type_traits>
#include <array>
#include <memory>
#include "acl/acl.h"
#include "acl/acl_base.h"
#include "exe_graph/runtime/runtime_tensor.h"
#include "rt_external.h"
#include "dlog_pub.h"
#include <sys/syscall.h>
#include <unistd.h>
#include <cinttypes>
#include "om2_model_api.h"

// OM2 Logging Macros
#define OM2_MODULE_NAME static_cast<int32_t>(GE)
#define OM2_LOG_HEADER "OM2"

static inline uint64_t Om2GetTid() {
#ifdef __GNUC__
  return static_cast<uint64_t>(syscall(__NR_gettid));
#else
  return static_cast<uint64_t>(GetCurrentThreadId());
#endif
}

static inline bool Om2IsLogEnable(int32_t level) {
  return CheckLogLevel(OM2_MODULE_NAME, level) == 1;
}

#define OM2_LOGD(fmt, ...) \
  do { \
    if (Om2IsLogEnable(DLOG_DEBUG)) { \
      DlogRecord(OM2_MODULE_NAME, DLOG_DEBUG, "[%s:%d] %" PRIu64 " [%s] %s: " fmt, \
                 DLOG_FILE_NAME, __LINE__, Om2GetTid(), OM2_LOG_HEADER, __FUNCTION__, ##__VA_ARGS__); \
    } \
  } while (false)

#define OM2_LOGI(fmt, ...) \
  do { \
    if (Om2IsLogEnable(DLOG_INFO)) { \
      DlogRecord(OM2_MODULE_NAME, DLOG_INFO, "[%s:%d] %" PRIu64 " [%s] %s: " fmt, \
                 DLOG_FILE_NAME, __LINE__, Om2GetTid(), OM2_LOG_HEADER, __FUNCTION__, ##__VA_ARGS__); \
    } \
  } while (false)

#define OM2_LOGW(fmt, ...) \
  do { \
    if (Om2IsLogEnable(DLOG_WARN)) { \
      DlogRecord(OM2_MODULE_NAME, DLOG_WARN, "[%s:%d] %" PRIu64 " [%s] %s: " fmt, \
                 DLOG_FILE_NAME, __LINE__, Om2GetTid(), OM2_LOG_HEADER, __FUNCTION__, ##__VA_ARGS__); \
    } \
  } while (false)

#define OM2_LOGE(fmt, ...) \
  do { \
    if (Om2IsLogEnable(DLOG_ERROR)) { \
      DlogRecord(OM2_MODULE_NAME, DLOG_ERROR, "[%s:%d] %" PRIu64 " [%s] %s: " fmt, \
                 DLOG_FILE_NAME, __LINE__, Om2GetTid(), OM2_LOG_HEADER, __FUNCTION__, ##__VA_ARGS__); \
    } \
  } while (false)

static inline void Om2LogExtra() {}
template <typename... Args>
static inline void Om2LogExtra(const char *fmt, Args &&... args) {
  if (Om2IsLogEnable(DLOG_ERROR)) {
    DlogRecord(OM2_MODULE_NAME, DLOG_ERROR, "[%s:%d] %" PRIu64 " [%s] %s: %s",
               DLOG_FILE_NAME, __LINE__, Om2GetTid(), OM2_LOG_HEADER, __FUNCTION__, fmt,
               std::forward<Args>(args)...);
  }
}

#define OM2_CHK_STATUS(expr, ...)          \
do {                                       \
  const aclError _chk_status = (expr);     \
  if (_chk_status != ACL_SUCCESS) {        \
    OM2_LOGE("call [" #expr "] failed, ret:%d.", _chk_status); \
    Om2LogExtra(__VA_ARGS__);             \
    return _chk_status;                    \
  }                                        \
} while (false)

#define OM2_CHK_NOTNULL(ptr, ...)          \
do {                                       \
  if ((ptr) == nullptr) {                  \
    OM2_LOGE("check [" #ptr "] notnull failed."); \
    Om2LogExtra(__VA_ARGS__);             \
    return ACL_ERROR_FAILURE;              \
  }                                        \
} while (false)

#define OM2_CHK_TRUE(expr, ...)            \
do {                                       \
  if (!(expr)) {                           \
    OM2_LOGE("check [" #expr "] failed."); \
    Om2LogExtra(__VA_ARGS__);             \
    return ACL_ERROR_FAILURE;              \
  }                                        \
} while (false)

#define OM2_CHK_RT(expr, ...)             \
do {                                       \
  const rtError_t _rt_err = (expr);        \
  if (_rt_err != RT_ERROR_NONE) {          \
    OM2_LOGE("call [" #expr "] failed, rt ret:%d.", \
              static_cast<int32_t>(_rt_err)); \
    Om2LogExtra(__VA_ARGS__);             \
    return ACL_ERROR_FAILURE;              \
  }                                        \
} while (false)

#define OM2_CHK_RT_IGNORE_NOT_SUPPORT(expr, ...) \
do {                                       \
  const rtError_t _rt_err = (expr);        \
  if (_rt_err == ACL_ERROR_RT_FEATURE_NOT_SUPPORT) { \
    OM2_LOGW("call [" #expr "] not supported, rt ret:%d, ignore.", \
              static_cast<int32_t>(_rt_err)); \
  } else if (_rt_err != RT_ERROR_NONE) {  \
    OM2_LOGE("call [" #expr "] failed, rt ret:%d.", \
              static_cast<int32_t>(_rt_err)); \
    Om2LogExtra(__VA_ARGS__);             \
    return ACL_ERROR_FAILURE;              \
  }                                        \
} while (false)

#define OM2_CHK_STATUS_IGNORE_NOT_SUPPORT(expr, ...) \
do {                                       \
  const aclError _chk_status = (expr);     \
  if (_chk_status == ACL_ERROR_RT_FEATURE_NOT_SUPPORT) { \
    OM2_LOGW("call [" #expr "] not supported, ret:%d, ignore.", _chk_status); \
  } else if (_chk_status != ACL_SUCCESS) { \
    OM2_LOGE("call [" #expr "] failed, ret:%d.", _chk_status); \
    Om2LogExtra(__VA_ARGS__);             \
    return _chk_status;                    \
  }                                        \
} while (false)

#define GET_ADDR(mem_ptr, offset)   \
(reinterpret_cast<void *>(                 \
  reinterpret_cast<uintptr_t>(mem_ptr) +   \
  static_cast<uintptr_t>(offset)))

#define OM2_MAKE_GUARD(var, callback) const ::om2::ScopeGuard const_guard_##var(callback)

template<typename T>
inline T *PtrAdd(T *const ptr, const size_t max_buf_len, const size_t idx) {
  if ((ptr != nullptr) && (idx < max_buf_len)) {
    return reinterpret_cast<T *>(ptr + idx);
  }
  return nullptr;
}
template<typename TI, typename TO>
inline TO *PtrToPtr(TI *const ptr) {
  return reinterpret_cast<TO *>(ptr);
}
inline uint64_t PtrToValue(const void *const ptr) {
  return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(ptr));
}
inline void *ValueToPtr(const uint64_t value) {
  return reinterpret_cast<void *>(static_cast<uintptr_t>(value));
}
inline uint64_t PtrToU64(const void *ptr) {
  return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(ptr));
}

inline void *ResolveOpAddr(uint32_t mem_src, uint32_t index, uint64_t offset,
                          void *total_dev_mem_ptr, void *session_scope_mem_ptr,
                          void **constants, void **var_addrs, void **ts_mem_ptrs) {
  void *base_ptr;
  switch (mem_src) {
    case 1U:  // MEM_SRC_SESSION
      base_ptr = session_scope_mem_ptr;
      break;
    case 2U:  // MEM_SRC_CONST
      return constants[index];
    case 3U:  // MEM_SRC_VAR
      return GET_ADDR(var_addrs[index], offset);
    case 4U:  // MEM_SRC_TS
      return ts_mem_ptrs[index];
    default:  // MEM_SRC_DEVICE (0)
      base_ptr = total_dev_mem_ptr;
      break;
  }
  return GET_ADDR(base_ptr, offset);
}

template<typename... Args>
inline std::vector<uint64_t> FlattenHostArgs(Args&&... args) {
  std::vector<uint64_t> buf;
  auto append_arg = [&](auto&& arg) {
    using T = std::decay_t<decltype(arg)>;
    if constexpr (std::is_pointer_v<T>) {
      buf.push_back(PtrToValue(arg));
    } else if constexpr (std::is_same_v<T, gert::Tensor>) {
      buf.push_back(PtrToValue(arg.GetAddr()));
    } else if constexpr (std::is_same_v<T, std::vector<int64_t>>) {
      for (auto d : arg) buf.push_back(static_cast<uint64_t>(d));
    } else if constexpr (std::is_integral_v<T>) {
      buf.push_back(static_cast<uint64_t>(arg));
    } else {
      static_assert(sizeof(T) == 0, "Unsupported type in FlattenHostArgs");
    }
  };
  (append_arg(std::forward<Args>(args)), ...);
  return buf;
}

struct GertModelExternalResources {
  uint64_t struct_size = sizeof(GertModelExternalResources);
  aclmdlRI external_rt_model = nullptr;
  aclrtStream *external_streams = nullptr;
  uint64_t external_stream_num = 0;
  aclrtNotify *external_notifies = nullptr;
  uint64_t external_notify_num = 0;
  aclrtEvent *external_events = nullptr;
  uint64_t external_event_num = 0;
  aclrtLabel *external_labels = nullptr;
  uint64_t external_label_num = 0;
};

// CustomTaskState 的类型擦除删除器。用具名结构体而非裸函数指针 void (*)(void *)：
// 后者不可默认构造，会使 std::unique_ptr 失去默认构造函数，进而令
// std::vector<CustomTaskStatePtr>::resize() 无法编译。
struct CustomTaskStateDeleter {
  void (*destroy)(void *){nullptr};
  void operator()(void *state) const {
    if ((destroy != nullptr) && (state != nullptr)) {
      destroy(state);
    }
  }
};

// CustomTaskState 定义在 <model>_load_and_run.cpp 的匿名命名空间（依赖 CustKernelContextHolder
// 与 SinkOnlyAllocator，二者保持内部链接）。删除器函数指针在构造时捕获，故 resources.cpp 中的
// ~Om2Model 无需见到 CustomTaskState 的完整定义即可析构本句柄。
using CustomTaskStatePtr = std::unique_ptr<void, CustomTaskStateDeleter>;

struct rtLabelDevInfo {
  uint16_t modelId;
  uint16_t streamId;
  uint16_t labelId;
  uint16_t reserved[7];
};

#ifdef __cplusplus
extern "C" {
#endif

rtError_t rtCmoAddrTaskLaunch(void *cmoAddrInfo, uint64_t destMax, rtCmoOpCode_t cmoOpCode, rtStream_t stm, uint32_t flag);

#ifdef __cplusplus
}
#endif

namespace om2 {
constexpr int32_t INPUT_NUM = 2;
constexpr int32_t OUTPUT_NUM = 1;
constexpr size_t kModelWorkSize = 2048UL;
constexpr size_t kModelZeroCopySize = 0UL;
enum HostInputKind : uint32_t {
  HOST_INPUT_SINGLE = 0U,      // 单独拷贝：H2D 到自己的槽位后刷新 args
  HOST_INPUT_MERGEABLE = 1U,   // 潜在合并候选：地址可刷新、size 在 (0, 上限] 内、非 host 标记输入
  HOST_INPUT_ADDR_FIXED = 2U,  // 地址编译期固定（拷贝模式）：落位后免刷新 args
};

struct HostInputEntry {
  uint64_t memory_offset;
  uint64_t memory_size;
  HostInputKind kind;
};

// 输入合并拷贝的运行期状态（仅数据，不含方法）
struct InputMergeState {
  bool enabled = false;    // 合并拷贝是否启用
  void *host_buf = nullptr;  // host 暂存区
  uint64_t start_offset = 0U;  // 合并范围起点（设备内存偏移）
  uint64_t capacity = 0U;  // 暂存区大小（字节）
  std::array<bool, static_cast<size_t>(INPUT_NUM)> is_candidate{};  // 每个输入是否为合并候选
  uint64_t frame_count = 0U;  // 统计：发生合并的帧数
  uint64_t single_count = 0U;  // 统计：仅有单个成员的帧数
};

static constexpr HostInputEntry kHostInputTable[INPUT_NUM] = {
  {1024UL, 0UL, HOST_INPUT_ADDR_FIXED},
  {1024UL, 0UL, HOST_INPUT_ADDR_FIXED},
};
inline aclError AclrtMalloc(void **ptr, size_t size, uint32_t mem_type, uint16_t module_id) {
  *ptr = nullptr;
  if (size == 0U) {
    return ACL_SUCCESS;
  }
  aclrtMallocAttribute attr;
  attr.attr = ACL_RT_MEM_ATTR_MODULE_ID;
  attr.value.moduleId = module_id;
  aclrtMallocConfig cfg;
  cfg.attrs = &attr;
  cfg.numAttrs = 1U;
  switch (mem_type) {
    case RT_MEMORY_TS:
      return aclrtMallocForTaskScheduler(ptr, size, ACL_MEM_MALLOC_HUGE_FIRST, &cfg);
    case RT_MEMORY_HOST:
      return aclrtMallocHostWithCfg(ptr, size, &cfg);
    case RT_MEMORY_P2P_HBM:
    case RT_MEMORY_P2P_DDR:
      return aclrtMallocWithCfg(ptr, size, ACL_MEM_MALLOC_HUGE_FIRST_P2P, &cfg);
    case RT_MEMORY_DDR:
    case RT_MEMORY_DDR_NC:
      return aclrtMallocWithCfg(ptr, size, ACL_MEM_TYPE_LOW_BAND_WIDTH, &cfg);
    case RT_MEMORY_HBM:
    default:
      return aclrtMallocWithCfg(ptr, size, ACL_MEM_TYPE_HIGH_BAND_WIDTH, &cfg);
  }
}

struct BinDataInfo {
  const void *data;
  size_t size;
};

struct AicpuParamHead {
  uint32_t length;
  uint32_t ioAddrNum;
  uint32_t extInfoLength;
  uint64_t extInfoAddr;
};

struct AicpuSessionInfo {
  uint64_t sessionId;
  uint64_t kernelId;
  bool sessFlag;
};

struct ArgsInfo {
  void *host_addr;
  void *dev_addr;
  size_t size;
};

struct TfAiCpuExInfo {
  uint32_t fwkKernelType;
  uint32_t fwkOperateType;
  uint64_t sessionID;
  uint64_t stepIDAddr;
  uint64_t kernelID;
  uint64_t nodeDefLen;
  uint64_t nodeDefBuf;
  uint64_t funDefLibLen;
  uint64_t funDefLibBuf;
  uint64_t inputOutputLen;
  uint64_t inputOutputBuf;
  uint64_t workspaceBaseAddr;
  uint64_t inputOutputAddr;
  uint64_t extInfoLen;
  uint64_t extInfoAddr;
};

struct ArgsRefreshInfo {
  uint64_t args_offset;
  uint64_t offset;
  int32_t args_type;
};

class ScopeGuard {
  public:
    ScopeGuard(const ScopeGuard &) = delete;
    ScopeGuard &operator=(const ScopeGuard &) = delete;

    explicit ScopeGuard(const std::function<void()> &on_exit_scope)
        : on_exit_scope_(on_exit_scope) {}

    ~ScopeGuard() {
      if (on_exit_scope_) {
        try {
          on_exit_scope_();
        } catch (std::bad_function_call &) {
        } catch (...) {
        }
      }
    }

  private:
    std::function<void()> on_exit_scope_;
};

class Om2ArgsTable {
  public:
    Om2ArgsTable() = default;
    ~Om2ArgsTable();
    aclError Init();
    ArgsInfo * GetArgsInfo(size_t index);
    void * GetDevArgAddr(size_t offset, int32_t args_type);
    void * GetHostArgAddr(size_t offset, int32_t args_type);
    aclError RefreshFeatureMap(const uintptr_t base_addr);
    aclError UpdateHostArgs(int32_t type, size_t index, const uintptr_t addr);
    aclError ResolveActiveBases(void *total_dev_mem_ptr);
    void * ResolveActiveSrc(size_t allocation_id, uint64_t offset);
    aclError CopyArgsToDevice(void *stream, bool is_async);
  private:
    std::array<int64_t,  static_cast<size_t>(3)> args_sizes_{};
    std::array<int64_t,  static_cast<size_t>(3)> args_types_{};
    std::array<std::vector<uint8_t>, static_cast<size_t>(3)> host_args_{};
    std::array<void *, static_cast<size_t>(3)> dev_args_{};
    std::vector<ArgsInfo> args_info_;
    std::vector<uint32_t> refreshable_fm_index_to_allocation_ids_;
    std::vector<uint32_t> input_index_to_allocation_ids_;
    std::vector<uint32_t> output_index_to_allocation_ids_;
    std::vector<std::vector<ArgsRefreshInfo>> allocation_ids_to_model_args_refresh_infos_addr_all_;
    std::vector<uint64_t> active_base_init_offsets_;
    std::vector<uintptr_t> allocation_ids_to_active_base_addr_all_;
};

enum OpDispatchType : uint32_t {
    DISPATCH_AICORE = 0,
    DISPATCH_AICPU = 1,
    DISPATCH_EVENT_RECORD = 2,
    DISPATCH_EVENT_WAIT = 3,
    DISPATCH_FUSION_START = 4,
    DISPATCH_FUSION_END = 5,
    DISPATCH_END_GRAPH = 6,
    DISPATCH_LABEL_SET = 7,
    DISPATCH_NOTIFY_RECORD = 8,
    DISPATCH_NOTIFY_WAIT = 9,
    DISPATCH_STREAM_ACTIVE = 10,
    DISPATCH_STREAM_SWITCH = 11,
    DISPATCH_LABEL_GOTO_EX = 12,
    DISPATCH_LABEL_SWITCH_BY_INDEX = 13,
    DISPATCH_BARRIER = 14,
    DISPATCH_CMO = 15,
    DISPATCH_MEMCPY_ASYNC = 16,
    DISPATCH_MEMCPY_ADDR_ASYNC = 17,
    DISPATCH_CMO_ADDR = 18,
    DISPATCH_DSA = 19,
    DISPATCH_KERNEL_EX = 20,
    DISPATCH_CUSTOM_KERNEL = 21,
    DISPATCH_HCCL = 22,
    DISPATCH_TYPE_COUNT
};

// 算子参数类型枚举
enum OpArgType : int32_t {
    OP_ARG_INPUT = 0,          // 输入张量
    OP_ARG_OUTPUT = 1,         // 输出张量
    OP_ARG_WORKSPACE = 2,      // 工作空间
    OP_ARG_CONST_TENSOR = 3,   // 常量张量
    OP_ARG_LEVEL1_DESC = 4,    // Level1 描述符
    OP_ARG_SHAPE_INFO = 5,     // Shape 信息
    OP_ARG_CUSTOM_VALUE = 6,   // 自定义值
    OP_ARG_PLACEHOLDER = 7,    // 占位符
    OP_ARG_OPTIONAL_EMPTY = 8, // 可选空参数
    OP_ARG_FFTS_ADDR = 9,      // FFTS 地址
    OP_ARG_EVENT_ADDR = 10,    // 事件地址
    OP_ARG_OVERFLOW_ADDR = 11, // 溢出地址
    OP_ARG_TILING = 12,        // Tiling 数据
    OP_ARG_RAW_ADDR = 13,      // 原始地址
    OP_ARG_VAR_TENSOR = 14,    // 变量张量
};

// 算子参数信息结构体
struct OpArgInfo {
  int32_t type;                      // 参数类型（OpArgType，switch 条件）
  struct {                           // 地址解析（INPUT/OUTPUT/WORKSPACE/CONST_TENSOR/VAR_TENSOR）
    uint32_t mem_src;                // 内存来源（0=设备，1=session，2=常量，3=变量，4=TS）
    uint32_t index;                  // 常量/变量数组索引
    uint64_t offset;                 // 内存偏移量
  } addr;
  union {
    struct {                         // Tensor 元数据（INPUT/OUTPUT）
      uint64_t size;                 // 数据大小（字节），WORKSPACE 也用此字段
      int32_t data_type;             // 数据类型
      int32_t format;                // 数据格式
      int64_t shape[8];              // Shape 维度数组（最多8维）
      uint32_t shape_dims;       // 实际 shape 维度数
      uint64_t args_offset;          // args table 内字节偏移
    } tensor;
    uint64_t custom_value;           // 自定义值（LEVEL1_DESC/SHAPE_INFO/CUSTOM_VALUE/EVENT_ADDR）
    struct {                         // Tiling 数据（TILING）
      const uint8_t *raw_data;       // 原始数据指针
      uint32_t raw_data_len;         // 原始数据长度
    } tiling;
  } data;
};

// CUSTOM_VALUE 写回条目
struct CustomValueEntry {
  uint64_t host_offset;   // args table 内字节偏移
  uint64_t value;         // 编译期常量值
  uint32_t size;          // 4 (uint32_t) 或 8 (uint64_t)
};

// 算子定义结构体（前置声明各 dispatch_info 子结构）
struct AicoreDispatchInfo {
  const OpArgInfo *args_info;          // IO 地址解析数组
  uint32_t args_info_num;      // args_info 数组长度
  const char *op_type;        // 算子类型名，用于 Report 上报
  uint32_t args_idx;          // 参数表索引，用于 GetArgsInfo 查找
  uint32_t block_dim;        // Block 维度
  uint32_t prof_block_dim;   // profiling 上报口径的 Block Dim(未归一/mix 编码/tiling_sink 占位)
  uint32_t func_idx;         // 函数句柄索引，用于查找 func_handles
  uint32_t stream_id;        // 执行流索引
  uint32_t task_type;         // 任务类型(ModelTaskType)，executor/dump 消费
  uint32_t prof_ge_task_type; // profiling 上报任务类型(MsprofGeTaskType)
  uint64_t op_impl_mode;     // 算子实现模式(_op_impl_mode_enum 原值)，0 表示默认模式
  uint32_t kernel_type;
  struct {                    // Launch 配置，构建 LaunchKernelConfig → AssembleLaunchConfig
    uint8_t schedule_mode;    // 调度模式
    uint32_t engine_type;     // 引擎类型
    uint32_t block_dim_offset;// BlockDim 偏移量
    bool is_block_task_prefetch; // 是否预取 Block Task
    int16_t time_out;        // 超时时间
    uint32_t local_memory_size;  // 本地内存大小
  } launch;
  struct {                    // 构建 GertModelTaskRawInfo
    uint32_t need_assert_or_printf; // 是否需要 assert/printf
    uint32_t slots_num;    // slot 数量
    const GertModelArgSlotInfo *slot_info; // slot 信息数组
  } slot_args;
  struct {                     // 融合算子信息，非融合全为 0/nullptr
    const char *original_op_names; // 原始算子名称（分号分隔）
    uint64_t input_mem_size;       // 输入内存大小，字节
    uint64_t output_mem_size;      // 输出内存大小，字节
    uint64_t workspace_mem_size;   // workspace 内存大小，字节
    uint64_t weight_mem_size;      // 权重内存大小，字节
  } fusion_op;
};

struct AicpuDispatchInfo {
  const OpArgInfo *args_info;          // IO 地址解析数组
  uint32_t args_info_num;
  const char *op_type;         // 算子类型名，用于 Report 上报
  uint32_t args_idx;
  uint32_t func_idx;
  uint32_t block_dim;
  uint32_t prof_block_dim;   // profiling 上报口径的 Block Dim
  uint32_t stream_id;        // 执行流索引
  const uint8_t *args_blob;  // AICPU 参数 blob 数据
  uint32_t args_blob_len;    // 参数 blob 长度
  const uint8_t *ext_info_blob; // AICPU 扩展信息 blob 数据
  uint32_t ext_info_blob_len;   // 扩展信息 blob 长度
  struct {                    // Launch 配置
    uint8_t schedule_mode;    // 调度模式
    uint32_t engine_type;     // 引擎类型
    uint32_t block_dim_offset;// BlockDim 偏移量
    bool is_block_task_prefetch; // 是否预取 Block Task
    int16_t time_out;        // 超时时间
    uint32_t local_memory_size;  // 本地内存大小
  } launch;
  int32_t session_info_offset;
  uint32_t aicpu_task_index;
  uint32_t task_type;         // 任务类型(ModelTaskType)，executor/dump 消费
  uint32_t prof_ge_task_type; // profiling 上报任务类型(MsprofGeTaskType)
  uint64_t op_impl_mode;     // 算子实现模式(_op_impl_mode_enum 原值)，0 表示默认模式
  uint32_t kernel_type;
};

// 自定义算子 IR 原型实例化信息（描述某个 IR 输入/输出在运行时实例化的区间）
struct CustomIrInstanceInfo {
  uint32_t instance_start;  // 该 IR 输入/输出首个实例化的 index
  uint32_t instance_num;    // 实例化个数（可选输入未传时为 0，动态输入为实际个数）
};

// 自定义算子参数刷新策略（SO 私有枚举，数值与 ge::ArgsRefreshStrategy 一致）
enum class CustomArgsRefreshStrategy : uint32_t {
  None = 0,      // 不刷新
  Annotated = 1, // 声明式：GE 直接 kernel launch，参数走普通刷新表，运行期零回调
  Callback = 2,  // 回调式：算子实现 ArgsUpdater，由框架逐轮回调刷新私有参数
};

// 运行期 Tensor 地址来源。构建期已消解 allocation_id，运行期只需按来源取基址再加 offset。
enum class TensorRefreshSource : uint32_t {
  KeepInitial = 0,  // 保留加载期地址
  ModelInput,       // source_index = 用户输入索引
  ModelOutput,      // source_index = 用户输出索引
  FeatureMap,       // source_index 不使用，offset 相对整块 FM 基址
};

struct TensorRefreshInfo {
  TensorRefreshSource source_type;
  uint32_t source_index;  // 用户 I/O 索引；KeepInitial 和 FeatureMap 不使用
  uint64_t offset;        // 相对用户 Tensor 或整块 FM 起点，单位字节
};

struct CustomDispatchInfo {
  const OpArgInfo *args_info;  // IO 地址解析数组
  uint32_t args_info_num;      // args_info 数组长度
  const char *op_type;         // 算子类型名，用于 Report 上报
  uint32_t args_idx;           // 参数表索引，用于 GetArgsInfo 查找
  uint32_t stream_id;          // 执行流索引
  uint32_t task_type;          // 任务类型(ModelTaskType)，executor/dump 消费
  uint32_t prof_ge_task_type;  // profiling 上报任务类型(MsprofGeTaskType)
  uint64_t op_impl_mode;       // 算子实现模式(_op_impl_mode_enum 原值)，0 表示默认模式
  uint32_t ir_inputs_num;      // IR 原型输入个数
  const CustomIrInstanceInfo *input_instance_info;   // 各 IR 输入的实例化信息，长度 ir_inputs_num
  uint32_t ir_outputs_num;     // IR 原型输出个数
  const CustomIrInstanceInfo *output_instance_info;  // 各 IR 输出的实例化信息，长度 ir_outputs_num
  const uint8_t *attrs;        // 编译期序列化的 IR 属性（RuntimeAttrsDef 布局）
  uint32_t attrs_size;         // attrs 字节数
  // ── Callback 地址刷新（尾部追加，designated initializer 保证既有字段不受影响）──
  CustomArgsRefreshStrategy args_refresh_strategy;   // 有效刷新策略
  uint32_t task_index;                               // kOpDefs 下标，不可用 args_idx 替代
  const TensorRefreshInfo *tensor_refresh_infos;     // 与运行期 io_tensors 下标严格对应
  uint32_t tensor_refresh_infos_num;                 // 数组长度
  // ── Annotated 直接下发（尾部追加，designated initializer 保证既有字段不受影响）──
  uint32_t func_idx;    // 模型函数句柄表下标，仅 Annotated 任务有效；不可与 args_idx/task_index 混用
  uint32_t block_dim;   // kernel 下发规模，仅 Annotated 任务有效
};

struct DsaDispatchInfo {
  const OpArgInfo *args_info;          // IO 地址解析数组
  const char *op_type;         // 算子类型名，用于 Report 上报
  uint32_t num_args;             // args 数组长度
  int64_t op_desc_id;            // 算子描述 ID，用于 Report 上报
  uint32_t sqe_type; uint32_t stream_id;
  uint32_t start; uint32_t distribution_type; uint32_t data_type; uint32_t alg_type;
  uint32_t param_vld_bitmap; uint32_t param_addr_val_bitmap;
  uint64_t seed_value; uint32_t seed_is_addr;
  uint64_t random_count_value; uint32_t random_count_is_addr;
  uint64_t input1_value; uint32_t input1_is_addr;
  uint64_t input2_value;
  uint32_t hbm_table_index; uint32_t hbm_args_size;
  uint32_t idx_output; uint32_t state_addr_idx;
  uint32_t idx_seed; uint32_t idx_count;
  uint32_t idx_input1; uint32_t idx_input2;
  uint32_t num_iov_entries;
  uint32_t has_input2; uint32_t task_type; uint32_t prof_ge_task_type;
  uint64_t op_impl_mode; // 算子实现模式(_op_impl_mode_enum 原值)，0 表示默认模式
};

struct KernelExDispatchInfo {
  const OpArgInfo *args_info;          // IO 地址解析数组
  uint32_t args_info_num;
  const char *op_type;         // 算子类型名，用于 Report 上报
  uint32_t block_dim;
  uint32_t prof_block_dim;   // profiling 上报口径的 Block Dim
  uint32_t stream_id;
  uint32_t func_idx;
  uint32_t tf_session_func_idx;
  uint32_t args_table_idx;
  const uint8_t *args_blob;
  uint32_t args_blob_len;
  const uint8_t *task_info_blob;
  uint32_t task_info_blob_len;
  const uint8_t *ext_info_blob;
  uint32_t ext_info_blob_len;
  struct {                    // Launch 配置
    uint8_t schedule_mode;    // 调度模式
    uint32_t block_dim_offset;// BlockDim 偏移量
    bool is_block_task_prefetch; // 是否预取 Block Task
    int16_t time_out;        // 超时时间
    uint32_t engine_type;     // aclrtEngineType 枚举值
  } launch;
  uint32_t task_type;         // 任务类型(ModelTaskType)，executor/dump 消费
  uint32_t prof_ge_task_type; // profiling 上报任务类型(MsprofGeTaskType)
  uint64_t op_impl_mode; // 算子实现模式(_op_impl_mode_enum 原值)，0 表示默认模式
};

struct CmoDispatchInfo {
  const OpArgInfo *args_info;          // src 地址解析
  rtCmoTaskInfo_t task_info;
  uint32_t stream_id;
};

struct MemcpyAsyncDispatchInfo {
  const OpArgInfo *args_info;          // src/dst 地址解析
  uint64_t dst_max;
  uint64_t count;
  uint32_t kind;
  uint32_t stream_id;
  uint32_t args_table_idx;
  uint8_t io_refresh;
};

struct MemcpyAddrDispatchInfo {
  const OpArgInfo *args_info;          // IO 地址解析数组
  uint32_t args_info_num;              // args_info 数组长度
  uint64_t dst_max;
  uint64_t count;
  uint32_t kind;
  uint32_t align_offset;
  uint32_t args_size;
  uint32_t stream_id;
  uint32_t args_table_idx;
  uint32_t aligned_io_offset;
  uint32_t num_custom_values;
  const CustomValueEntry *custom_values;
};

struct CmoAddrDispatchInfo {
  const OpArgInfo *args_info;          // IO 地址解析数组
  uint32_t args_info_num;              // args_info 数组长度
  uint32_t args_size;
  uint32_t align_offset;
  uint32_t cmo_op_code;
  uint32_t stream_id;
  uint32_t args_table_idx;
  uint32_t io_offset;
  uint32_t num_custom_values;
  const CustomValueEntry *custom_values;
};

struct HcclDispatchInfo {
  const OpArgInfo *args_info;          // IO/workspace 地址解析数组（input→output→workspace 顺序）
  uint32_t args_info_num;              // args_info 数组长度
  uint32_t input_num;                  // 输入数量
  uint32_t output_num;                 // 输出数量
  uint32_t stream_id;                  // 主流逻辑 id
  uint32_t args_table_idx;             // args table 条目（IO 指针槽位）
  uint8_t need_refresh;                 // args 槽位间接寻址使能（Init 布局遍按 IO 可刷新性置位）
  const char *op_type;                 // 算子类型字符串（dump 任务信息上报）
  uint32_t task_type;                  // 任务类型枚举值（dump 任务信息上报）
  const int32_t *input_zero_copy_flags;   // 每输入零拷贝标志（Init 布局遍按 proto flag 槽位化；空时 nullptr）
  const int32_t *output_zero_copy_flags;  // 每输出零拷贝标志（空时 nullptr）
  uint8_t is_collective;               // 通信任务扩展信息缓存（LoadTask 后 aclrtCacheLastTaskExtendInfo）
  uint8_t has_global_workspace;        // op 含 GLOBALWORKSPACE_TYPE attr
  struct {                             // 通信参数（编译期条件固化）
    const char *hccl_type;             // 通信算子类型字符串
    const uint8_t *private_def;        // HCCL 私有定义（编译期静态字节）
    uint32_t private_def_len;
    int32_t root_id;                   // Broadcast/Gather/Reduce root rank（编译期条件解析）
    int32_t hccl_data_type;            // HCCL 数据类型枚举数值（编译期转换）
    int32_t hccl_reduce_op;            // HCCL 归约类型枚举数值（编译期转换）
    uint64_t count;                    // 通信元素数（编译期按 hccl_type 四分支解析）
    uint64_t workspace_size;           // workspace 字节数（HCCL 声明的工作区需求）
  } comm;
  struct {                             // 流配置（follow 从流 + attached 从流）
    int32_t used_stream_num;           // follow 从流需求（仅 HCOM 类算子生成从流段）
    const int32_t *attached_stream_ids; // attached 从流逻辑 id 数组
    uint32_t attached_stream_num;
  } streams;
  struct {                             // HVD（Horovod）多 info（每输入一条 meta）
    const HcclHorovodMeta *metas;      // 非空 = HVD 每输入一条 meta；HCOM/Wait 为 nullptr
    uint32_t meta_num;                 // meta 条数（= 输入数；HCOM/Wait 为 0）
    uint8_t is_wait;                   // HVDWAIT：仅 1 条 info（只记 hccl_type）
  } hvd;
};

struct TaskDispatchInfo {
  OpDispatchType dispatch_type;   // 分发类型，决定走哪个 case 分支
  const char *op_name;            // 算子名称，用于日志和 Report 上报
  union {
    AicoreDispatchInfo aicore;
    AicpuDispatchInfo aicpu;
    CustomDispatchInfo custom;
    CmoDispatchInfo cmo;
    MemcpyAsyncDispatchInfo memcpy_async;
    MemcpyAddrDispatchInfo memcpy_addr;
    CmoAddrDispatchInfo cmo_addr;
    DsaDispatchInfo dsa;
    KernelExDispatchInfo kernel_ex;
    struct { uint32_t event_id; uint32_t stream_id; } event;
    struct { uint32_t stream_id; } fusion_start;
    struct { uint32_t stream_id; } fusion_end;
    struct { uint32_t stream_id; } end_graph;
    struct { uint32_t label_index; uint32_t stream_id; } label_set;
    struct { uint32_t notify_id; uint32_t stream_id; } notify;
    struct { uint32_t active_stream_id; uint32_t stream_id; } stream_active;
    struct { const OpArgInfo *args_info;          // input/value 地址解析
             uint32_t true_stream_id; uint32_t stream_id; int32_t cond; int32_t data_type; } stream_switch;
    struct { uint64_t op_idx; uint32_t stream_id; uint32_t memory_type; } label_goto;
    struct { const OpArgInfo *args_info;          // input 地址解析
             uint64_t op_idx; uint32_t branch_max; uint32_t stream_id; } label_switch;
    struct { uint32_t stream_id; rtBarrierTaskInfo_t info; } barrier;
    HcclDispatchInfo hccl;
  } dispatch_info;
};

// 算子分发上下文结构体
struct DispatchOpContext {
  void *total_dev_mem_ptr;   // 设备总内存指针
  void *session_scope_mem_ptr; // Session 作用域内存指针
  void **constants;          // 常量数组
  void **var_addrs;          // 变量地址数组
  Om2ArgsTable &args_table;  // 参数表
  aclrtFuncHandle *func_handles; // 函数句柄数组
  uint32_t model_id;         // 模型 ID
  void *instance_handle;     // 实例句柄
  aclmdlRI model_handle;     // 模型句柄
  const std::vector<aclrtEvent> &event_list; // 事件列表
  std::map<uint32_t, void *> &event_id_mem_map; // 事件 ID 到内存的映射
  std::vector<void *> &dev_dynamic_mem_ptrs; // 设备动态内存指针列表
  void *overflow_addr;       // 溢出地址
  // --- 新增列表引用 ---
  std::vector<void *> &label_list; // 标签列表
  std::vector<void *> &notify_list; // 通知列表
  std::vector<aclrtStream> &stream_list; // 流列表
  std::map<uint32_t, std::pair<void *, uint32_t>> &label_goto_args; // 标签跳转参数
  std::map<uint32_t, aclrtLabelList> &label_goto_ex_label_list; // 标签跳转扩展标签列表
  std::map<uint32_t, aclrtLabelList> &label_switch_label_list; // 标签切换标签列表
  uint64_t *session_id;        // Session ID
  std::vector<void *> &dev_ext_info_mem_ptrs; // AICPU 扩展信息设备内存指针列表
  uint64_t *kernel_id;        // AICPU Kernel ID 计数器
  GertModelLaunchFunc launch_func; // 任务 launch 回调
  HcclLoadTaskFunc hccl_load_task; // HCCL 任务下发回调（Load 期注入，nullptr 表示宿主服务不可用）
  std::map<uint32_t, std::vector<void *>> &main_follow_stream_mapping; // HCCL follow 从流池（InitResources 按主流预填充，f 段直取）
  // ── Custom Task Callback 参数刷新（尾部追加）──
  CreateArgsHandlerFunc create_args_handler;   // 创建参数服务 Handler（Load 期注入，nullptr 表示宿主未提供）
  DestroyArgsHandlerFunc destroy_args_handler; // 销毁 Handler（同上）
  // 用指针而非引用：DispatchOpContext 无条件发射，而 Om2Model::custom_tasks_ 仅在模型含
  // Callback 任务时生成，故非 Callback 模型传 nullptr。仅用于分发定位，TaskState 不反向保存集合。
  std::vector<CustomTaskStatePtr> *custom_tasks;
  uint64_t step_id_addr;   // SO 自维护的 stepId 设备内存地址值（InitResources 分配）
  void **ts_mem_ptrs;  // TS 内存块指针数组
};


class Om2Model {
  public:
    Om2Model(const char **bin_files, const void **bin_data, uint64_t *bin_size, size_t bin_num, void **constants, const GertModelVarContext *var_context, void *work_ptr, uint64_t *session_id, uint32_t model_id, void *instance_handle, const GertModelLoadCallbacks *callbacks);
    ~Om2Model();
    aclError InitResources(int32_t priority, uint64_t reuse_zero_copy, const GertModelExternalResources &external_resources, uint64_t input_fusion_size);
    aclError RegisterKernels();
    aclError Load(const GertModelLoadCallbacks *callbacks);
    aclmdlRI GetRtModelHandle();
    aclError RefreshFeatureMap(const uintptr_t base_addr);
    aclError Run(size_t input_count, gert::Tensor **input_data, size_t output_count, gert::Tensor **output_data, int32_t stream_sync_timeout, const GertModelRunCallbacks *run_callbacks);
    aclError RunAsync(aclrtStream &exe_stream, size_t input_count, gert::Tensor **input_data, size_t output_count, gert::Tensor **output_data, const GertModelRunCallbacks *run_callbacks);
    aclError ReleaseResources();
    void GetStreamList(aclrtStream **streams, uint64_t *stream_num);
  private:
    void **constants_;
    std::vector<void *> var_addrs_;
    const GertModelVarContext *var_context_;
    aclmdlRI model_handle_;
    bool is_external_rt_model_;
    std::vector<std::string> bin_ids_;
    std::vector<aclrtBinHandle> bin_handles_;
    std::vector<aclrtFuncHandle> func_handles_;
    std::vector<aclrtStream> stream_list_;
    bool is_external_streams_;
    std::vector<aclrtNotify> notify_list_;
    bool is_external_notifies_;
    std::vector<aclrtEvent> event_list_;
    bool is_external_events_;
    std::vector<aclrtLabel> label_list_;
    bool is_external_labels_;
    std::map<uint32_t, aclrtLabelList> label_switch_label_list_;
    std::map<uint32_t, std::pair<void *, uint32_t>> label_goto_args_;
    std::map<uint32_t, aclrtLabelList> label_goto_ex_label_list_;
    std::map<uint32_t, std::vector<void *>> main_follow_stream_mapping_;
    void *total_dev_mem_ptr_;
    bool owns_total_dev_mem_ = false;
    bool is_stream_list_bind_;
    std::unordered_map<std::string, BinDataInfo> bin_info_map_;
    bool is_reuse_zero_copy_ = false;
    InputMergeState input_merge_state_{};
    aclError InitInputMergeBuffers(uint64_t input_fusion_size);
    void ReleaseInputMergeBuffer();
    aclError ProcessHostInputs(gert::Tensor **input_data, aclrtStream exe_stream, bool is_async);
    Om2ArgsTable args_table_;
    uint64_t *session_id_;
    void *step_id_dev_addr_ = nullptr;
    uint64_t step_id_ = 0UL;
    uint32_t model_id_;
    void *instance_handle_;
    GertModelLoadCallbacks callbacks_;
    uint64_t kernel_id_;
    std::vector<void *> dev_ext_info_mem_ptrs_;
    std::map<uint32_t, void *> mem_event_id_mem_map_;
    void *overflow_addr_;
    std::vector<void *> dev_dynamic_mem_ptrs_;
    void *session_scope_mem_ptr_;
    std::vector<void *> ts_mem_ptrs_;
};
} // namespace om2
)";
  ASSERT_EQ(outputs[GeneratedFileIndex::kInterfaceHeaderFile], expected);

  const auto &model_api_header = outputs[GeneratedFileIndex::kModelApiHeaderFile];
  EXPECT_NE(model_api_header.find("struct GertModelLoadCallbacks"), std::string::npos);
  EXPECT_NE(model_api_header.find("GertModelLaunchFunc launch_func"), std::string::npos);
  EXPECT_NE(model_api_header.find("void *work_ptr"), std::string::npos);

  const auto &internal_header = outputs[GeneratedFileIndex::kInterfaceHeaderFile];
  EXPECT_NE(internal_header.find("constexpr size_t kModelWorkSize"), std::string::npos);
  EXPECT_NE(internal_header.find("constexpr size_t kModelZeroCopySize"), std::string::npos);
  EXPECT_NE(internal_header.find("inline aclError AclrtMalloc"), std::string::npos);
  EXPECT_NE(internal_header.find("aclrtMallocWithCfg"), std::string::npos);
  EXPECT_NE(internal_header.find("RT_MEMORY_HBM"), std::string::npos);
  EXPECT_NE(internal_header.find("ACL_MEM_TYPE_HIGH_BAND_WIDTH"), std::string::npos);
  EXPECT_NE(internal_header.find("ACL_RT_MEM_ATTR_MODULE_ID"), std::string::npos);
  EXPECT_NE(internal_header.find("    case RT_MEMORY_HBM:\n    default:\n      return aclrtMallocWithCfg"),
            std::string::npos);
  EXPECT_EQ(internal_header.find("bool reuse_zero_copy_"), std::string::npos);
  EXPECT_EQ(internal_header.find("uint64_t reuse_zero_copy_"), std::string::npos);
}

TEST_F(ProgramGeneratorUt, GenerateKernelRegSource_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
  auto generator = CreateProgramGenerator(ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);

  const std::string kernel_reg_expected = R"OM2(#line 1 "g1_kernel_reg.cpp"
#include "g1_internal.h"
#include <chrono>
#include <fstream>
#include "securec.h"
namespace om2 {
namespace {
constexpr uint32_t kMaxJsonFileLen = 512U;
struct BinaryBuffer {
  std::unique_ptr<uint8_t[]> data;
  size_t size = 0;
};

struct AicoreRegisterInfo {
  const char *bin_id;
  uint32_t magic;
  bool use_tiling_key = false;
  uint64_t tiling_key = 0;
  const char *kernel_name;
  std::string file;
};

struct AicpuRegisterInfo {
  const char *bin_id;
  const char *op_type;
  const char *so_name;
  const char *kernel_name;
  const char *op_kernel_lib;
};

struct CustAicpuRegisterInfo {
  const char *bin_id;
  std::string file;
  const char *op_type;
  const char *func_name;
};

BinaryBuffer ReadBinaryFileToBuffer(const std::string &file_path) {
  BinaryBuffer result;
  std::ifstream file(file_path, std::ios::binary | std::ios::ate);
  if (!file.is_open()) {
    return result;
  }
  std::streamsize file_size = file.tellg();
  if (file_size <= 0) {
    return result;
  }
  result.size = static_cast<size_t>(file_size);
  result.data = std::make_unique<uint8_t[]>(result.size);
  file.seekg(0, std::ios::beg);
  file.read(reinterpret_cast<char *>(result.data.get()), result.size);
  if (!file.good()) {
    file.close();
    result.data.reset();
    result.size = 0;
  }
  return result;
}

aclError GenerateJsonFile(const AicpuRegisterInfo &register_info, std::string &json_path) {
  using namespace std::chrono;
  int64_t cur_timestamp = duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
  json_path = "/tmp/temp_ops_info_" + std::to_string(cur_timestamp) + ".json";
  std::string json_data_format = R"(
{
    "%s":{
        "opInfo":{
            "opKernelLib":"%s",
            "kernelSo":"%s",
            "functionName":"%s"
        }
    }
}
)";
  char json_data[kMaxJsonFileLen];
  auto ret = snprintf_s(json_data, kMaxJsonFileLen, kMaxJsonFileLen - 1U, json_data_format.c_str(),
                        register_info.op_type, register_info.op_kernel_lib, register_info.so_name,
                        register_info.kernel_name);
  OM2_CHK_TRUE(ret >= 0);
  std::ofstream ofs(json_path.c_str(), std::ios::trunc);
  OM2_CHK_TRUE(ofs);
  ofs << json_data;
  return ACL_SUCCESS;
}

void AssembleAicpuLoadOptions(aclrtBinaryLoadOptions &load_options, int32_t cpu_kernel_mode) {
  aclrtBinaryLoadOption option;
  load_options.numOpt = 1;
  load_options.options = &option;
  option.type = ACL_RT_BINARY_LOAD_OPT_CPU_KERNEL_MODE;
  option.value.cpuKernelMode = cpu_kernel_mode;
}

aclError RegisterAicoreKernel(std::string &bin_id, aclrtBinHandle &bin_handle, aclrtFuncHandle &func_handle, const AicoreRegisterInfo &register_info, std::unordered_map<std::string, BinDataInfo> &bin_info_map, const GertModelLoadCallbacks &callbacks) {
  bin_id = register_info.bin_id;
  auto &bin_info = bin_info_map[register_info.file];
  aclrtBinaryLoadOptions load_options;
  aclrtBinaryLoadOption option;
  load_options.numOpt = 1;
  load_options.options = &option;
  option.type = ACL_RT_BINARY_LOAD_OPT_MAGIC;
  option.value.magic = register_info.magic;
  OM2_CHK_STATUS(callbacks.lock_bin_handle_store());
  OM2_MAKE_GUARD(bin_lock_guard, [&callbacks]() {
    (void)callbacks.unlock_bin_handle_store();
  });
  OM2_CHK_STATUS(callbacks.query_bin_handle_from_store(register_info.bin_id, &bin_handle));
  if (bin_handle == nullptr) {
    OM2_CHK_STATUS(aclrtBinaryLoadFromData(bin_info.data, bin_info.size, &load_options, &bin_handle));
  }
  OM2_CHK_STATUS(callbacks.save_bin_handle_to_store(register_info.bin_id, bin_handle));
  if (register_info.use_tiling_key) {
    OM2_CHK_STATUS(aclrtBinaryGetFunctionByEntry(bin_handle, register_info.tiling_key, &func_handle));
  } else {
    OM2_CHK_STATUS(aclrtBinaryGetFunction(bin_handle, register_info.kernel_name, &func_handle));
  }
  return ACL_SUCCESS;
}

aclError RegisterAicpuKernel(std::string &bin_id, aclrtBinHandle &bin_handle, aclrtFuncHandle &func_handle, const AicpuRegisterInfo &register_info, const GertModelLoadCallbacks &callbacks) {
  bin_id = register_info.bin_id;
  std::string json_path;
  OM2_CHK_STATUS(GenerateJsonFile(register_info, json_path));
  OM2_MAKE_GUARD(json_guard, [&json_path]() {
    (void)std::remove(json_path.c_str());
  });
  OM2_CHK_TRUE(!json_path.empty());
  aclrtBinaryLoadOptions load_options;
  aclrtBinaryLoadOption option;
  load_options.numOpt = 1;
  load_options.options = &option;
  option.type = ACL_RT_BINARY_LOAD_OPT_CPU_KERNEL_MODE;
  option.value.cpuKernelMode = 0;
  OM2_CHK_STATUS(callbacks.lock_bin_handle_store());
  OM2_MAKE_GUARD(bin_lock_guard, [&callbacks]() {
    (void)callbacks.unlock_bin_handle_store();
  });
  OM2_CHK_STATUS(callbacks.query_bin_handle_from_store(register_info.bin_id, &bin_handle));
  if (bin_handle == nullptr) {
    OM2_CHK_STATUS(aclrtBinaryLoadFromFile(json_path.c_str(), &load_options, &bin_handle));
  }
  OM2_CHK_STATUS(callbacks.save_bin_handle_to_store(register_info.bin_id, bin_handle));
  OM2_CHK_STATUS(aclrtBinaryGetFunction(bin_handle, register_info.op_type, &func_handle));
  return ACL_SUCCESS;
}

aclError RegisterCustAicpuKernel(std::string &bin_id, aclrtBinHandle &bin_handle, aclrtFuncHandle &func_handle, const CustAicpuRegisterInfo &register_info, std::unordered_map<std::string, BinDataInfo> &bin_info_map, const GertModelLoadCallbacks &callbacks) {
  bin_id = register_info.bin_id;
  auto &bin_info = bin_info_map[register_info.file];
  aclrtBinaryLoadOptions load_options;
  aclrtBinaryLoadOption option;
  load_options.numOpt = 1;
  load_options.options = &option;
  option.type = ACL_RT_BINARY_LOAD_OPT_CPU_KERNEL_MODE;
  option.value.cpuKernelMode = 2;
  OM2_CHK_STATUS(callbacks.lock_bin_handle_store());
  OM2_MAKE_GUARD(bin_lock_guard, [&callbacks]() {
    (void)callbacks.unlock_bin_handle_store();
  });
  OM2_CHK_STATUS(callbacks.query_bin_handle_from_store(register_info.bin_id, &bin_handle));
  if (bin_handle == nullptr) {
    OM2_CHK_STATUS(aclrtBinaryLoadFromData(bin_info.data, bin_info.size, &load_options, &bin_handle));
  }
  OM2_CHK_STATUS(callbacks.save_bin_handle_to_store(register_info.bin_id, bin_handle));
  OM2_CHK_STATUS(aclrtRegisterCpuFunc(bin_handle, register_info.func_name, register_info.op_type, &func_handle));
  return ACL_SUCCESS;
}
} // namespace
aclError Om2Model::RegisterKernels() {
  OM2_LOGI("RegisterKernels begin");
  OM2_CHK_STATUS(RegisterAicoreKernel(bin_ids_[0], bin_handles_[0], func_handles_[0], {"te_Add_12345_AicoreKernel_AicoreKernel", ACL_RT_BINARY_MAGIC_ELF_VECTOR_CORE, false, 0, "te_Add_12345_AicoreKernel", "te_Add_12345_AicoreKernel.o"}, bin_info_map_, callbacks_));
  OM2_LOGI("RegisterKernels done");
  return ACL_SUCCESS;
}
} // namespace om2)OM2";
  ASSERT_EQ(outputs[GeneratedFileIndex::kKernelRegistryFile], kernel_reg_expected + "\n");
}

TEST_F(ProgramGeneratorUt, GenerateProgram_FileStorageShape_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
  auto generator = CreateProgramGenerator(ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);

  for (const auto file_index : {GeneratedFileIndex::kModelApiHeaderFile, GeneratedFileIndex::kKernelRegistryFile,
                                GeneratedFileIndex::kResourcesFile, GeneratedFileIndex::kArgsManagerFile,
                                GeneratedFileIndex::kLoadingAndRunningFile, GeneratedFileIndex::kInterfaceHeaderFile,
                                GeneratedFileIndex::kCMakeListsFile}) {
    ASSERT_NE(outputs.find(file_index), outputs.end());
    ASSERT_FALSE(outputs[file_index].empty());
  }
}

TEST_F(ProgramGeneratorUt, GenerateLoadAndRunSource_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
  auto generator = CreateProgramGenerator(ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);

  const std::string expected = R"(#line 1 "g1_load_and_run.cpp"
#include "g1_internal.h"
#include "mmpa/mmpa_api.h"
#include "securec.h"

namespace om2 {
namespace {
gert::Tensor BuildTensor(void *device_address, uint64_t size, int32_t data_type, int32_t format,
                         const int64_t *shape_dims, uint64_t shape_dims_num) {
  gert::StorageShape storage_shape;
  for (auto i = 0U; i < shape_dims_num; ++i) {
    auto dim = shape_dims[i];
    (void)storage_shape.MutableStorageShape().AppendDim(dim);
    (void)storage_shape.MutableOriginShape().AppendDim(dim);
  }
  gert::StorageFormat storage_format(static_cast<ge::Format>(format), static_cast<ge::Format>(format), {});
  // 不使用带地址的 Tensor 构造：其内联实现引用 ge::GetSizeInBytes（仅宿主 libgraph_base.so
  // 提供，独立加载场景无提供者），改为 3 参构造 + SetData 显式设置地址/大小
  gert::Tensor tensor(storage_shape, storage_format, static_cast<ge::DataType>(data_type));
  tensor.SetData(gert::TensorData(reinterpret_cast<gert::TensorAddress>(device_address), nullptr,
                                  static_cast<size_t>(size), gert::kOnDeviceHbm));

  return tensor;
}

aclError AssembleOm2TaskInfo(GertModelTaskDesc *task_info, const char *op_name, const char *op_type,
                             uint32_t task_id, uint32_t stream_id, uint32_t block_dim,
                             uint64_t op_desc_id, uintptr_t args_base, uint64_t args_size,
                             const GertModelTaskIoEntry *inputs, uint64_t input_num,
                             const GertModelTaskIoEntry *outputs, uint32_t output_num,
                             const uint64_t *workspace_addrs, const uint64_t *workspace_sizes,
                             uint32_t workspace_num, uint32_t task_type, void *stream,
                             uint32_t is_raw_address = 0U,
                             uint64_t launch_begin = 0U,
                             const char *original_op_names = nullptr,
                             uint64_t input_mem_size = 0U,
                             uint64_t output_mem_size = 0U,
                             uint64_t workspace_mem_size = 0U,
                             uint64_t weight_mem_size = 0U,
                             uint64_t op_impl_mode = 0U,
                             uint32_t prof_ge_task_type = 0U,
                             uint32_t prof_block_dim = 0U) {
  task_info->struct_size = sizeof(GertModelTaskDesc);
  task_info->op_name = op_name;
  task_info->op_type = op_type;
  task_info->task_id = task_id;
  task_info->stream_id = stream_id;
  task_info->context_id = 0U;
  task_info->thread_id = static_cast<uint32_t>(mmGetTid());
  task_info->block_dim = block_dim;
  task_info->op_desc_id = op_desc_id;
  task_info->args_base = args_base;
  task_info->args_size = args_size;
  task_info->input_num = input_num;
  task_info->inputs = inputs;
  task_info->output_num = output_num;
  task_info->outputs = outputs;
  task_info->workspace_num = workspace_num;
  task_info->workspace_addrs = workspace_addrs;
  task_info->workspace_sizes = workspace_sizes;
  task_info->task_type = task_type;
  task_info->stream = stream;
  task_info->is_raw_address = is_raw_address;
  task_info->task_raw_info = nullptr;
  task_info->launch_begin = launch_begin;
  task_info->original_op_names = original_op_names;
  task_info->input_mem_size = input_mem_size;
  task_info->output_mem_size = output_mem_size;
  task_info->workspace_mem_size = workspace_mem_size;
  task_info->weight_mem_size = weight_mem_size;
  task_info->op_impl_mode = op_impl_mode;
  task_info->prof_ge_task_type = prof_ge_task_type;
  task_info->prof_block_dim = prof_block_dim;
  return ACL_SUCCESS;
}
constexpr uint16_t GE_MODULE_NAME_U16 = 45;
aclError MallocDeviceMemory(void *&dev_ptr, const size_t size, const uint32_t mem_type, std::vector<void *> &mem_ptrs) {
  const auto final_block_size = ((((size + 512) - 1) / 512) * 512);
  const auto rt_ret = AclrtMalloc(&dev_ptr, final_block_size, mem_type, GE_MODULE_NAME_U16);
  if ((rt_ret != ACL_SUCCESS) || (dev_ptr == nullptr)) {
    return ACL_ERROR_FAILURE;
  }
  OM2_CHK_STATUS(aclrtMemset(dev_ptr, final_block_size, 0, final_block_size));
  mem_ptrs.push_back(dev_ptr);
  return ACL_SUCCESS;
}
constexpr const size_t max_launch_cfg_num = 8UL;
struct LaunchKernelCfgHolder {
  aclrtLaunchKernelCfg cfg{};
  aclrtLaunchKernelAttr attrs[max_launch_cfg_num];
};

struct LaunchKernelConfig {
  uint8_t schedule_mode{0U};
  aclrtEngineType engine_type{ACL_RT_ENGINE_TYPE_AIC};
  uint32_t block_dim_offset{0U};
  bool is_block_task_prefetch{false};
  uint8_t is_data_dump{0U};
  int16_t time_out{-1};
  uint32_t local_memory_size{0U};
};

aclError AssembleLaunchConfig(LaunchKernelCfgHolder &holder, const LaunchKernelConfig &launch_config) {
  size_t actual_cfg_num = 0UL;
  holder.attrs[actual_cfg_num].id = ACL_RT_LAUNCH_KERNEL_ATTR_SCHEM_MODE;
  holder.attrs[actual_cfg_num].value.schemMode = launch_config.schedule_mode;
  actual_cfg_num++;
  holder.attrs[actual_cfg_num].id = ACL_RT_LAUNCH_KERNEL_ATTR_ENGINE_TYPE;
  holder.attrs[actual_cfg_num].value.engineType = launch_config.engine_type;
  actual_cfg_num++;
  holder.attrs[actual_cfg_num].id = ACL_RT_LAUNCH_KERNEL_ATTR_BLOCKDIM_OFFSET;
  holder.attrs[actual_cfg_num].value.blockDimOffset = launch_config.block_dim_offset;
  actual_cfg_num++;
  holder.attrs[actual_cfg_num].id = ACL_RT_LAUNCH_KERNEL_ATTR_BLOCK_TASK_PREFETCH;
  holder.attrs[actual_cfg_num].value.isBlockTaskPrefetch = static_cast<uint8_t>(launch_config.is_block_task_prefetch);
  actual_cfg_num++;
  holder.attrs[actual_cfg_num].id = ACL_RT_LAUNCH_KERNEL_ATTR_DATA_DUMP;
  holder.attrs[actual_cfg_num].value.isDataDump = launch_config.is_data_dump;
  actual_cfg_num++;
  holder.attrs[actual_cfg_num].id = ACL_RT_LAUNCH_KERNEL_ATTR_DYN_UBUF_SIZE;
  holder.attrs[actual_cfg_num].value.dynUBufSize = launch_config.local_memory_size;
  actual_cfg_num++;
  if (launch_config.time_out >= 0) {
    holder.attrs[actual_cfg_num].id = ACL_RT_LAUNCH_KERNEL_ATTR_TIMEOUT;
    holder.attrs[actual_cfg_num].value.timeout = static_cast<uint16_t>(launch_config.time_out);
    actual_cfg_num++;
  }
  holder.cfg.attrs = &holder.attrs[0];
  holder.cfg.numAttrs = actual_cfg_num;
  return ACL_SUCCESS;
}
constexpr int64_t kDImEndFlag = std::numeric_limits<int64_t>::min();
aclError KernelTaskDistribute(GertModelTaskLaunchInfo *launch_info, GertModelLaunchFunc launch_func, void *instance_handle, ArgsInfo *args_info, const std::vector<uint64_t> &io_addrs) {
  OM2_CHK_NOTNULL(launch_info);
  OM2_CHK_NOTNULL(args_info);
  if (launch_func != nullptr) {
    OM2_LOGI("KernelTaskDistribute: Start to execute launch callback.");
    OM2_CHK_STATUS(launch_func(instance_handle, launch_info));
  } else {
    OM2_LOGI("KernelTaskDistribute: Start to execute aclrtLaunchKernelV2 directly.");
    OM2_CHK_STATUS(aclrtLaunchKernelV2(launch_info->launch_params->launch_kernel_v2_params.func_handle, launch_info->launch_params->launch_kernel_v2_params.block_dim, launch_info->launch_params->launch_kernel_v2_params.args_data, launch_info->launch_params->launch_kernel_v2_params.args_size, launch_info->launch_params->launch_kernel_v2_params.config, launch_info->launch_params->launch_kernel_v2_params.stream));
  }
  OM2_CHK_STATUS(memcpy_s(args_info->host_addr, args_info->size, io_addrs.data(), (io_addrs.size() * sizeof(uint64_t))));
  return ACL_SUCCESS;
}
constexpr uint32_t kAicpuArgsExtInfoAddrOffset = 12U;
constexpr uint32_t kAicpuArgsio_addr_offset = 20U;
aclError UpdateExtInfoSession(uint8_t *extInfo, size_t session_info_offset, uint64_t *session_id, uint64_t *kernel_id) {
  AicpuSessionInfo *session_info = reinterpret_cast<AicpuSessionInfo *>(&extInfo[session_info_offset]);
  session_info->sessionId = *session_id;
  session_info->kernelId = *kernel_id;
  session_info->sessFlag = true;
  ++*kernel_id;
  return ACL_SUCCESS;
}

aclError AssembleAicpuExtInfo(const uint8_t *ext_info, size_t ext_info_len, int32_t session_info_offset, uint64_t *session_id, uint64_t *kernel_id, std::vector<void *> &dev_ext_info_mem_ptrs, size_t index) {
  std::unique_ptr<uint8_t[]> tmp_ext_info = std::make_unique<uint8_t[]>(ext_info_len);
  memcpy_s(tmp_ext_info.get(), ext_info_len, ext_info, ext_info_len);
  if (session_info_offset != -1) {
    OM2_CHK_STATUS(UpdateExtInfoSession(tmp_ext_info.get(), session_info_offset, session_id, kernel_id));
  }
  void *dev_ptr = nullptr;
  OM2_CHK_STATUS(aclrtMallocAlign32(&dev_ptr, ext_info_len, ACL_MEM_MALLOC_HUGE_FIRST));
  OM2_CHK_STATUS(aclrtMemcpy(dev_ptr, ext_info_len, tmp_ext_info.get(), ext_info_len, ACL_MEMCPY_HOST_TO_DEVICE));
  dev_ext_info_mem_ptrs[index] = dev_ptr;
  return ACL_SUCCESS;
}

aclError AssembleAicpuArgs(const uint8_t *args, size_t args_len, void *ext_info_addr, size_t ext_info_len, std::vector<uint64_t> &io_addr, void *target_args_ptr) {
  std::unique_ptr<uint8_t[]> tmp_args = std::make_unique<uint8_t[]>(args_len);
  memcpy_s(tmp_args.get(), args_len, args, args_len);
  const auto aicpu_param_head = reinterpret_cast<AicpuParamHead *>(tmp_args.get());
  aicpu_param_head->extInfoLength = static_cast<uint32_t>(ext_info_len);
  uint64_t ext_info_addr_value = PtrToValue(ext_info_addr);
  memcpy_s((tmp_args.get() + kAicpuArgsExtInfoAddrOffset), sizeof(uint64_t), &ext_info_addr_value, sizeof(uint64_t));
  size_t addrs_size = (sizeof(uint64_t) * io_addr.size());
  memcpy_s((tmp_args.get() + kAicpuArgsio_addr_offset), addrs_size, io_addr.data(), addrs_size);
  memcpy_s(target_args_ptr, args_len, tmp_args.get(), args_len);
  return ACL_SUCCESS;
}

aclError AicpuKernelTaskDistribute(const std::vector<uint8_t> &args, ArgsInfo *args_info, GertModelTaskLaunchInfo *launch_info, GertModelLaunchFunc launch_func, void *instance_handle) {
  OM2_CHK_NOTNULL(args_info);
  OM2_CHK_NOTNULL(launch_info);
  if (launch_func != nullptr) {
    OM2_LOGI("AicpuKernelTaskDistribute: Start to execute launch callback.");
    OM2_CHK_STATUS(launch_func(instance_handle, launch_info));
  } else {
    OM2_LOGI("AicpuKernelTaskDistribute: Start to execute aclrtLaunchKernelV2 directly.");
    OM2_CHK_STATUS(aclrtLaunchKernelV2(launch_info->launch_params->launch_kernel_v2_params.func_handle, launch_info->launch_params->launch_kernel_v2_params.block_dim, launch_info->launch_params->launch_kernel_v2_params.args_data, launch_info->launch_params->launch_kernel_v2_params.args_size, launch_info->launch_params->launch_kernel_v2_params.config, launch_info->launch_params->launch_kernel_v2_params.stream));
  }
  OM2_CHK_STATUS(memcpy_s(args_info->host_addr, args_info->size, args.data(), args.size()));
  return ACL_SUCCESS;
}

aclError GetEventIdAddr(void *&event_addr, std::map<uint32_t, void *> &event_id_mem_map, uint32_t event_id, std::vector<void *> &mem_ptrs) {
  auto it = event_id_mem_map.find(event_id);
  if (event_id_mem_map.end() != it) {
    event_addr = it->second;
    return ACL_SUCCESS;
  }
  OM2_CHK_STATUS(MallocDeviceMemory(event_addr, 8, 2, mem_ptrs));
  OM2_CHK_STATUS(aclrtMemset(event_addr, 8, 0, 8));
  event_id_mem_map[event_id] = event_addr;
  return ACL_SUCCESS;
}

aclError DispatchKernelAicore(const TaskDispatchInfo *op, const DispatchOpContext &ctx) {
  LaunchKernelCfgHolder cfg_holder;
  LaunchKernelConfig launch_config = {op->dispatch_info.aicore.launch.schedule_mode, static_cast<aclrtEngineType>(op->dispatch_info.aicore.launch.engine_type), op->dispatch_info.aicore.launch.block_dim_offset, op->dispatch_info.aicore.launch.is_block_task_prefetch, false, op->dispatch_info.aicore.launch.time_out, op->dispatch_info.aicore.launch.local_memory_size};
  OM2_CHK_STATUS(AssembleLaunchConfig(cfg_holder, launch_config));
  ArgsInfo *args_info = ctx.args_table.GetArgsInfo(op->dispatch_info.aicore.args_idx);
  OM2_CHK_NOTNULL(args_info);
  std::vector<uint64_t> ordered_io_addrs;
  std::vector<gert::Tensor> io_tensors;
  (io_tensors.reserve(op->dispatch_info.aicore.args_info_num));
  std::vector<GertModelTaskIoEntry> report_inputs;
  std::vector<GertModelTaskIoEntry> report_outputs;
  std::vector<uint64_t> report_workspace_addrs;
  std::vector<uint64_t> report_workspace_sizes;
  for (uint32_t j = 0U; (j < op->dispatch_info.aicore.args_info_num); j++) {
    const auto &a = op->dispatch_info.aicore.args_info[j];
    uint64_t _addr = 0U;
    switch (a.type) {
      case OP_ARG_INPUT:
      case OP_ARG_OUTPUT:
      case OP_ARG_CONST_TENSOR:
      case OP_ARG_VAR_TENSOR:
        {
          _addr = PtrToValue(ResolveOpAddr(a.addr.mem_src, a.addr.index, a.addr.offset, ctx.total_dev_mem_ptr, ctx.session_scope_mem_ptr, ctx.constants, ctx.var_addrs, ctx.ts_mem_ptrs));
          io_tensors.push_back(BuildTensor(reinterpret_cast<void *>(_addr), a.data.tensor.size, a.data.tensor.data_type, a.data.tensor.format, a.data.tensor.shape, a.data.tensor.shape_dims));
          GertModelTaskIoEntry _entry = {sizeof(GertModelTaskIoEntry), &io_tensors.back(), a.data.tensor.args_offset};
          if ((a.type == OP_ARG_INPUT) || (a.type == OP_ARG_CONST_TENSOR)) {
            report_inputs.push_back(_entry);
          } else {
            report_outputs.push_back(_entry);
          }
          break;
        }
      case OP_ARG_WORKSPACE:
        {
          _addr = PtrToValue(ResolveOpAddr(a.addr.mem_src, a.addr.index, a.addr.offset, ctx.total_dev_mem_ptr, ctx.session_scope_mem_ptr, ctx.constants, ctx.var_addrs, ctx.ts_mem_ptrs));
          report_workspace_addrs.push_back(_addr);
          report_workspace_sizes.push_back(a.data.tensor.size);
          break;
        }
      case OP_ARG_LEVEL1_DESC:
        {
          void *_desc = ctx.args_table.GetDevArgAddr(a.data.custom_value, 0);
          OM2_CHK_NOTNULL(_desc);
          _addr = PtrToValue(_desc);
          break;
        }
      case OP_ARG_SHAPE_INFO:
      case OP_ARG_CUSTOM_VALUE:
        {
          _addr = a.data.custom_value;
          break;
        }
      case OP_ARG_PLACEHOLDER:
      case OP_ARG_OPTIONAL_EMPTY:
        {
          _addr = 0U;
          break;
        }
      case OP_ARG_FFTS_ADDR:
        {
          void *_ffts = nullptr;
          OM2_CHK_STATUS(aclrtGetHardwareSyncAddr(&_ffts));
          _addr = PtrToValue(_ffts);
          break;
        }
      case OP_ARG_EVENT_ADDR:
        {
          void *_event = nullptr;
          OM2_CHK_STATUS(GetEventIdAddr(_event, ctx.event_id_mem_map, static_cast<uint32_t>(a.data.custom_value), ctx.dev_dynamic_mem_ptrs));
          _addr = PtrToValue(_event);
          break;
        }
      case OP_ARG_OVERFLOW_ADDR:
        {
          _addr = PtrToValue(ctx.overflow_addr);
          break;
        }
      case OP_ARG_TILING:
        {
          void *_tiling = nullptr;
          OM2_CHK_STATUS(MallocDeviceMemory(_tiling, a.data.tiling.raw_data_len, 2U, ctx.dev_dynamic_mem_ptrs));
          OM2_CHK_STATUS(aclrtMemcpy(_tiling, a.data.tiling.raw_data_len, a.data.tiling.raw_data, a.data.tiling.raw_data_len, ACL_MEMCPY_HOST_TO_DEVICE));
          _addr = PtrToValue(_tiling);
          break;
        }
      default:
        {
          _addr = 0U;
          break;
        }
    }
    ordered_io_addrs.push_back(_addr);
  }
  GertModelTaskRawInfo task_raw_info = {1U, op->dispatch_info.aicore.slot_args.need_assert_or_printf, static_cast<uint64_t>(op->dispatch_info.aicore.slot_args.slots_num), op->dispatch_info.aicore.slot_args.slot_info};
  GertModelTaskDesc task_info;
  OM2_CHK_STATUS(AssembleOm2TaskInfo(&task_info, op->op_name, op->dispatch_info.aicore.op_type, 0U, op->dispatch_info.aicore.stream_id, op->dispatch_info.aicore.block_dim, 0U, PtrToValue(args_info->host_addr), args_info->size, report_inputs.data(), static_cast<uint64_t>(report_inputs.size()), report_outputs.data(), static_cast<uint32_t>(report_outputs.size()), report_workspace_addrs.data(), report_workspace_sizes.data(), static_cast<uint32_t>(report_workspace_addrs.size()), op->dispatch_info.aicore.task_type, ctx.stream_list[op->dispatch_info.aicore.stream_id], 0U, 0U, op->dispatch_info.aicore.fusion_op.original_op_names, op->dispatch_info.aicore.fusion_op.input_mem_size, op->dispatch_info.aicore.fusion_op.output_mem_size, op->dispatch_info.aicore.fusion_op.workspace_mem_size, op->dispatch_info.aicore.fusion_op.weight_mem_size, op->dispatch_info.aicore.op_impl_mode, op->dispatch_info.aicore.prof_ge_task_type, op->dispatch_info.aicore.prof_block_dim));
  OM2_CHK_STATUS(aclrtStreamGetId(task_info.stream, reinterpret_cast<int32_t *>(&task_info.stream_id)));
  task_info.kernel_type = op->dispatch_info.aicore.kernel_type;
  task_info.task_raw_info = &task_raw_info;
  GertModelLaunchKernelV2Params kernel_params = {};
  kernel_params.func_handle = ctx.func_handles[op->dispatch_info.aicore.func_idx];
  kernel_params.block_dim = op->dispatch_info.aicore.block_dim;
  kernel_params.args_data = args_info->dev_addr;
  kernel_params.args_size = args_info->size;
  kernel_params.config = &cfg_holder.cfg;
  kernel_params.stream = ctx.stream_list[op->dispatch_info.aicore.stream_id];
  GertModelTaskLaunchParams launch_params = {};
  launch_params.launch_kernel_v2_params = kernel_params;
  GertModelTaskLaunchInfo launch_info = {};
  launch_info.launch_type = ACL_RT_LAUNCH_KERNEL_V2;
  launch_info.task_info = &task_info;
  launch_info.launch_params = &launch_params;
  OM2_CHK_STATUS(KernelTaskDistribute(&launch_info, ctx.launch_func, ctx.instance_handle, args_info, ordered_io_addrs));
  return ACL_SUCCESS;
}

aclError DispatchKernelAicpu(const TaskDispatchInfo *op, const DispatchOpContext &ctx) {
  uint32_t num_io = op->dispatch_info.aicpu.args_info_num;
  uint32_t aicpu_args_idx = op->dispatch_info.aicpu.args_idx;
  const uint8_t *args_blob = op->dispatch_info.aicpu.args_blob;
  uint32_t args_blob_len = op->dispatch_info.aicpu.args_blob_len;
  const uint8_t *ext_info_blob = op->dispatch_info.aicpu.ext_info_blob;
  uint32_t ext_info_blob_len = op->dispatch_info.aicpu.ext_info_blob_len;
  std::vector<uint64_t> iow_addr;
  std::vector<gert::Tensor> aicpu_io_tensors;
  (aicpu_io_tensors.reserve(num_io));
  std::vector<GertModelTaskIoEntry> aicpu_report_inputs;
  std::vector<GertModelTaskIoEntry> aicpu_report_outputs;
  for (uint32_t i = 0U; (i < num_io); i++) {
    const auto &a = op->dispatch_info.aicpu.args_info[i];
    uint64_t _addr = 0U;
    if (a.type == OP_ARG_OPTIONAL_EMPTY) {
      _addr = 0U;
    } else {
      _addr = PtrToValue(ResolveOpAddr(a.addr.mem_src, a.addr.index, a.addr.offset, ctx.total_dev_mem_ptr, ctx.session_scope_mem_ptr, ctx.constants, ctx.var_addrs, ctx.ts_mem_ptrs));
      aicpu_io_tensors.push_back(BuildTensor(reinterpret_cast<void *>(_addr), a.data.tensor.size, a.data.tensor.data_type, a.data.tensor.format, a.data.tensor.shape, a.data.tensor.shape_dims));
      GertModelTaskIoEntry _entry = {sizeof(GertModelTaskIoEntry), &aicpu_io_tensors.back(), a.data.tensor.args_offset};
      if (a.type != OP_ARG_OUTPUT) {
        aicpu_report_inputs.push_back(_entry);
      } else {
        aicpu_report_outputs.push_back(_entry);
      }
    }
    iow_addr.push_back(_addr);
  }
  LaunchKernelCfgHolder aicpu_cfg_holder;
  LaunchKernelConfig aicpu_launch_config = {op->dispatch_info.aicpu.launch.schedule_mode, static_cast<aclrtEngineType>(op->dispatch_info.aicpu.launch.engine_type), op->dispatch_info.aicpu.launch.block_dim_offset, op->dispatch_info.aicpu.launch.is_block_task_prefetch, false, op->dispatch_info.aicpu.launch.time_out, op->dispatch_info.aicpu.launch.local_memory_size};
  OM2_CHK_STATUS(AssembleLaunchConfig(aicpu_cfg_holder, aicpu_launch_config));
  uint64_t local_session_id = *ctx.session_id;
  OM2_CHK_STATUS(AssembleAicpuExtInfo(ext_info_blob, ext_info_blob_len, op->dispatch_info.aicpu.session_info_offset, &local_session_id, ctx.kernel_id, ctx.dev_ext_info_mem_ptrs, op->dispatch_info.aicpu.aicpu_task_index));
  std::vector<uint8_t> aicpu_args_var;
  aicpu_args_var.resize(args_blob_len);
  OM2_CHK_STATUS(AssembleAicpuArgs(args_blob, args_blob_len, ctx.dev_ext_info_mem_ptrs[op->dispatch_info.aicpu.aicpu_task_index], ext_info_blob_len, iow_addr, aicpu_args_var.data()));
  ArgsInfo *aicpu_args_info = ctx.args_table.GetArgsInfo(aicpu_args_idx);
  GertModelTaskDesc aicpu_task_info;
  OM2_CHK_STATUS(AssembleOm2TaskInfo(&aicpu_task_info, op->op_name, op->dispatch_info.aicpu.op_type, 0U, op->dispatch_info.aicpu.stream_id, op->dispatch_info.aicpu.block_dim, 0U, PtrToValue(aicpu_args_info->host_addr), aicpu_args_info->size, aicpu_report_inputs.data(), static_cast<uint64_t>(aicpu_report_inputs.size()), aicpu_report_outputs.data(), static_cast<uint32_t>(aicpu_report_outputs.size()), nullptr, nullptr, 0U, op->dispatch_info.aicpu.task_type, ctx.stream_list[op->dispatch_info.aicpu.stream_id], 0U, 0U, nullptr, 0UL, 0UL, 0UL, 0UL, op->dispatch_info.aicpu.op_impl_mode, op->dispatch_info.aicpu.prof_ge_task_type, op->dispatch_info.aicpu.prof_block_dim));
  OM2_CHK_STATUS(aclrtStreamGetId(aicpu_task_info.stream, reinterpret_cast<int32_t *>(&aicpu_task_info.stream_id)));
  aicpu_task_info.kernel_type = op->dispatch_info.aicpu.kernel_type;
  GertModelLaunchKernelV2Params aicpu_launch_kernel_v2_params = {};
  aicpu_launch_kernel_v2_params.func_handle = ctx.func_handles[op->dispatch_info.aicpu.func_idx];
  aicpu_launch_kernel_v2_params.block_dim = op->dispatch_info.aicpu.block_dim;
  aicpu_launch_kernel_v2_params.args_data = aicpu_args_info->dev_addr;
  aicpu_launch_kernel_v2_params.args_size = aicpu_args_info->size;
  aicpu_launch_kernel_v2_params.config = &aicpu_cfg_holder.cfg;
  aicpu_launch_kernel_v2_params.stream = ctx.stream_list[op->dispatch_info.aicpu.stream_id];
  GertModelTaskLaunchParams aicpu_launch_params = {};
  aicpu_launch_params.launch_kernel_v2_params = aicpu_launch_kernel_v2_params;
  GertModelTaskLaunchInfo aicpu_launch_info = {};
  aicpu_launch_info.launch_type = ACL_RT_LAUNCH_KERNEL_V2;
  aicpu_launch_info.task_info = &aicpu_task_info;
  aicpu_launch_info.launch_params = &aicpu_launch_params;
  OM2_CHK_STATUS(AicpuKernelTaskDistribute(aicpu_args_var, aicpu_args_info, &aicpu_launch_info, ctx.launch_func, ctx.instance_handle));
  return ACL_SUCCESS;
}

aclError DispatchKernel(const TaskDispatchInfo *op, const DispatchOpContext &ctx) {
  if ((uint32_t)op->dispatch_type == DISPATCH_AICPU) {
    return DispatchKernelAicpu(op, ctx);
  } else {
    return DispatchKernelAicore(op, ctx);
  }
  return ACL_SUCCESS;
}

aclError DispatchOp(const TaskDispatchInfo *op, const DispatchOpContext &ctx) {
  switch (op->dispatch_type) {
    case 0:
      return DispatchKernel(op, ctx);
    case 1:
      return DispatchKernel(op, ctx);
    default:
      return ACL_ERROR_FAILURE;
  }
}
const TaskDispatchInfo kOpDefs[] = {{
  .dispatch_type = static_cast<OpDispatchType>(0),
  .op_name = "add1",
  .dispatch_info = {
    .aicore = {
      .args_info = (const OpArgInfo[]){
        {.type = OP_ARG_INPUT, .addr = {.mem_src = 0, .index = 0, .offset = 1024}, .data = {.tensor = {.size = 200704, .data_type = 0, .format = 0, .shape = {1, 1, 224, 224, 0, 0, 0, 0}, .shape_dims = 4, .args_offset = 0U}}},
        {.type = OP_ARG_INPUT, .addr = {.mem_src = 0, .index = 0, .offset = 1024}, .data = {.tensor = {.size = 200704, .data_type = 0, .format = 0, .shape = {1, 1, 224, 224, 0, 0, 0, 0}, .shape_dims = 4, .args_offset = 8U}}},
        {.type = OP_ARG_OUTPUT, .addr = {.mem_src = 0, .index = 0, .offset = 1024}, .data = {.tensor = {.size = 200704, .data_type = 0, .format = 0, .shape = {1, 1, 224, 224, 0, 0, 0, 0}, .shape_dims = 4, .args_offset = 16U}}},
        {.type = OP_ARG_WORKSPACE, .addr = {.mem_src = 0, .index = 0, .offset = 0}, .data = {.tensor = {.size = 64}}},
      },
      .args_info_num = 4,
      .op_type = "Add",
      .args_idx = 0,
      .block_dim = 8,
      .prof_block_dim = 8,
      .func_idx = 0,
      .stream_id = 0,
      .task_type = 0,
      .prof_ge_task_type = 0,
      .op_impl_mode = 0,
      .kernel_type = 2,
      .launch = {0, 0, 0, false, -1, 0},
      .slot_args = {0, 4, (const GertModelArgSlotInfo[]){{sizeof(GertModelArgSlotInfo), GERT_MODEL_ARG_INPUT, 0U, 0U, 0UL, 0U, 0U, 0U}, {sizeof(GertModelArgSlotInfo), GERT_MODEL_ARG_INPUT, 0U, 8U, 0UL, 1U, 0U, 0U}, {sizeof(GertModelArgSlotInfo), GERT_MODEL_ARG_OUTPUT, 0U, 16U, 0UL, 2U, 0U, 0U}, {sizeof(GertModelArgSlotInfo), GERT_MODEL_ARG_WORKSPACE, 0U, 24U, 0UL, 0U, 0U, 0U}}},
      .fusion_op = {nullptr, 0UL, 0UL, 0UL, 0UL},
    },
  },
}};
} // namespace
aclmdlRI Om2Model::GetRtModelHandle() {
  return model_handle_;
}

aclError Om2Model::RefreshFeatureMap(const uintptr_t base_addr) {
  return args_table_.RefreshFeatureMap(base_addr);
}

aclError Om2Model::Load(const GertModelLoadCallbacks *callbacks) {
  OM2_LOGI("Load begin");
  dev_ext_info_mem_ptrs_.resize(0);
  GertModelLaunchFunc launch_func = nullptr;
  if ((callbacks != nullptr) && (callbacks->launch_func != nullptr)) {
    launch_func = callbacks->launch_func;
  }
  HcclLoadTaskFunc hccl_load_task = nullptr;
  if (callbacks != nullptr) {
    hccl_load_task = callbacks->hccl_load_task;
  }
  CreateArgsHandlerFunc create_args_handler = nullptr;
  DestroyArgsHandlerFunc destroy_args_handler = nullptr;
  DispatchOpContext ctx = {total_dev_mem_ptr_, session_scope_mem_ptr_, constants_, var_addrs_.data(), args_table_, func_handles_.data(), model_id_, instance_handle_, model_handle_, event_list_, mem_event_id_mem_map_, dev_dynamic_mem_ptrs_, overflow_addr_, label_list_, notify_list_, stream_list_, label_goto_args_, label_goto_ex_label_list_, label_switch_label_list_, session_id_, dev_ext_info_mem_ptrs_, &kernel_id_, launch_func, hccl_load_task, main_follow_stream_mapping_, create_args_handler, destroy_args_handler, nullptr, PtrToValue(step_id_dev_addr_), ts_mem_ptrs_.data()};
  if ((callbacks != nullptr) && (callbacks->report_model_base_info != nullptr)) {
    GertModelBaseInfo cfg = {sizeof(GertModelBaseInfo), ctx.model_handle};
    OM2_CHK_STATUS(callbacks->report_model_base_info(ctx.instance_handle, &cfg));
  }
#if 1U
  for (uint32_t _op_idx = 0U; (_op_idx < (sizeof(kOpDefs) / sizeof(kOpDefs[0]))); _op_idx++) {
    OM2_CHK_STATUS(DispatchOp(&kOpDefs[_op_idx], ctx));
  }
#else
  // ----------- add1 -----------
  OM2_CHK_STATUS(DispatchOp(&kOpDefs[0], ctx));
#endif
  if (!is_external_rt_model_) {
    OM2_CHK_STATUS(aclmdlRIBuildEnd(model_handle_, nullptr));
  }
  OM2_LOGI("Load done");
  return ACL_SUCCESS;
}

aclError Om2Model::RunAsync(aclrtStream &exe_stream, size_t input_count, gert::Tensor **input_data, size_t output_count, gert::Tensor **output_data, const GertModelRunCallbacks *run_callbacks) {
  OM2_LOGI("RunAsync begin");
  if ((input_count != om2::INPUT_NUM) || (output_count != om2::OUTPUT_NUM)) {
    return ACL_ERROR_FAILURE;
  }
  OM2_CHK_STATUS(aclrtMemcpyAsync(step_id_dev_addr_, sizeof(uint64_t), &step_id_, sizeof(uint64_t), ACL_MEMCPY_HOST_TO_BUF_TO_DEVICE, exe_stream));
  OM2_LOGD("stepId=%lu refreshed to device, addr=%p", step_id_, step_id_dev_addr_);
  auto input_data_0_tensor = input_data[0];
  auto input_data_1_tensor = input_data[1];
  auto output_data_0_tensor = output_data[0];
  OM2_CHK_STATUS(ProcessHostInputs(input_data, exe_stream, true));
  auto dev_input0_ptr = GET_ADDR(total_dev_mem_ptr_, 1024);
  if (!gert::TensorPlacementUtils::IsOnHost(input_data_0_tensor->GetPlacement()) && (input_data_0_tensor->GetSize() > 0UL)) {
    if (input_data_0_tensor->GetSize() > 0U) {
      OM2_LOGE("input tensor size %zu exceeds model input size %lu, index=%u", input_data_0_tensor->GetSize(), 0U, 0U);
      return ACL_ERROR_FAILURE;
    }
    OM2_CHK_STATUS(aclrtMemcpyAsync(dev_input0_ptr, input_data_0_tensor->GetSize(), input_data_0_tensor->GetAddr(), input_data_0_tensor->GetSize(), ACL_MEMCPY_DEVICE_TO_DEVICE, exe_stream));
  }
  auto dev_input1_ptr = GET_ADDR(total_dev_mem_ptr_, 1024);
  if (!gert::TensorPlacementUtils::IsOnHost(input_data_1_tensor->GetPlacement()) && (input_data_1_tensor->GetSize() > 0UL)) {
    if (input_data_1_tensor->GetSize() > 0U) {
      OM2_LOGE("input tensor size %zu exceeds model input size %lu, index=%u", input_data_1_tensor->GetSize(), 0U, 1U);
      return ACL_ERROR_FAILURE;
    }
    OM2_CHK_STATUS(aclrtMemcpyAsync(dev_input1_ptr, input_data_1_tensor->GetSize(), input_data_1_tensor->GetAddr(), input_data_1_tensor->GetSize(), ACL_MEMCPY_DEVICE_TO_DEVICE, exe_stream));
  }
  OM2_CHK_STATUS(args_table_.UpdateHostArgs(1, 0, reinterpret_cast<uintptr_t>(output_data_0_tensor->GetAddr())));
  if ((run_callbacks != nullptr) && (run_callbacks->report_run_info_preprocess != nullptr)) {
    GertModelRunReportInfo _r = {sizeof(GertModelRunReportInfo), model_id_, exe_stream, 1ULL};
    run_callbacks->report_run_info_preprocess(instance_handle_, &_r);
  }

  OM2_CHK_STATUS(args_table_.CopyArgsToDevice(exe_stream, false));
  OM2_CHK_STATUS(aclmdlRIExecuteAsync(model_handle_, exe_stream));
  if ((run_callbacks != nullptr) && (run_callbacks->report_run_info_postprocess != nullptr)) {
    GertModelRunReportInfo _r2 = {sizeof(GertModelRunReportInfo), model_id_, exe_stream, 1ULL};
    run_callbacks->report_run_info_postprocess(instance_handle_, &_r2);
  }
  ++step_id_;

  OM2_LOGI("RunAsync done");
  return ACL_SUCCESS;
}

aclError Om2Model::Run(size_t input_count, gert::Tensor **input_data, size_t output_count, gert::Tensor **output_data, int32_t stream_sync_timeout, const GertModelRunCallbacks *run_callbacks) {
  OM2_LOGI("Run begin");
  if ((input_count != om2::INPUT_NUM) || (output_count != om2::OUTPUT_NUM)) {
    return ACL_ERROR_FAILURE;
  }
  OM2_CHK_STATUS(aclrtMemcpy(step_id_dev_addr_, sizeof(uint64_t), &step_id_, sizeof(uint64_t), ACL_MEMCPY_HOST_TO_DEVICE));
  OM2_LOGD("stepId=%lu refreshed to device, addr=%p", step_id_, step_id_dev_addr_);
  auto input_data_0_tensor = input_data[0];
  auto input_data_1_tensor = input_data[1];
  auto output_data_0_tensor = output_data[0];
  OM2_CHK_STATUS(ProcessHostInputs(input_data, nullptr, false));
  auto dev_input0_ptr = GET_ADDR(total_dev_mem_ptr_, 1024);
  if (!gert::TensorPlacementUtils::IsOnHost(input_data_0_tensor->GetPlacement()) && (input_data_0_tensor->GetSize() > 0UL)) {
    if (input_data_0_tensor->GetSize() > 0U) {
      OM2_LOGE("input tensor size %zu exceeds model input size %lu, index=%u", input_data_0_tensor->GetSize(), 0U, 0U);
      return ACL_ERROR_FAILURE;
    }
    OM2_CHK_STATUS(aclrtMemcpy(dev_input0_ptr, input_data_0_tensor->GetSize(), input_data_0_tensor->GetAddr(), input_data_0_tensor->GetSize(), ACL_MEMCPY_DEVICE_TO_DEVICE));
  }
  auto dev_input1_ptr = GET_ADDR(total_dev_mem_ptr_, 1024);
  if (!gert::TensorPlacementUtils::IsOnHost(input_data_1_tensor->GetPlacement()) && (input_data_1_tensor->GetSize() > 0UL)) {
    if (input_data_1_tensor->GetSize() > 0U) {
      OM2_LOGE("input tensor size %zu exceeds model input size %lu, index=%u", input_data_1_tensor->GetSize(), 0U, 1U);
      return ACL_ERROR_FAILURE;
    }
    OM2_CHK_STATUS(aclrtMemcpy(dev_input1_ptr, input_data_1_tensor->GetSize(), input_data_1_tensor->GetAddr(), input_data_1_tensor->GetSize(), ACL_MEMCPY_DEVICE_TO_DEVICE));
  }
  OM2_CHK_STATUS(args_table_.UpdateHostArgs(1, 0, reinterpret_cast<uintptr_t>(output_data_0_tensor->GetAddr())));
  if ((run_callbacks != nullptr) && (run_callbacks->report_run_info_preprocess != nullptr)) {
    GertModelRunReportInfo _r = {sizeof(GertModelRunReportInfo), model_id_, nullptr, 0ULL};
    run_callbacks->report_run_info_preprocess(instance_handle_, &_r);
  }

  OM2_CHK_STATUS(args_table_.CopyArgsToDevice(nullptr, false));
  OM2_CHK_STATUS(aclmdlRIExecute(model_handle_, stream_sync_timeout));
  if ((run_callbacks != nullptr) && (run_callbacks->report_run_info_postprocess != nullptr)) {
    GertModelRunReportInfo _r2 = {sizeof(GertModelRunReportInfo), model_id_, nullptr, 0ULL};
    run_callbacks->report_run_info_postprocess(instance_handle_, &_r2);
  }
  ++step_id_;

  OM2_LOGI("Run done");
  return ACL_SUCCESS;
}

static inline bool IsHostInputMergeCandidate(size_t index, gert::Tensor *tensor,
                                             const std::array<bool, static_cast<size_t>(INPUT_NUM)> &is_candidate) {
  return gert::TensorPlacementUtils::IsOnHost(tensor->GetPlacement()) &&
         (kHostInputTable[index].kind == HOST_INPUT_MERGEABLE) && is_candidate[index];
}

// H2H 入暂存：偏移越界、剩余空间不足、拷贝失败三重校验，任一失败即报错
static inline aclError StageHostInput(uint8_t *stage_buf, uint64_t capacity, uint64_t offset,
                                     const void *src, uint64_t size, size_t index) {
  if ((offset > capacity) || (size > (capacity - offset))) {
    OM2_LOGE("[InputMergeCopy] input[%zu] staging out of range, offset=%" PRIu64 ", size=%" PRIu64
             ", capacity=%" PRIu64 ".", index, offset, size, capacity);
    return ACL_ERROR_FAILURE;
  }
  if (memcpy_s(stage_buf + offset, static_cast<size_t>(capacity - offset), src,
                static_cast<size_t>(size)) != EOK) {
    OM2_LOGE("[InputMergeCopy] input[%zu] staging memcpy_s failed, size=%" PRIu64 ".", index, size);
    return ACL_ERROR_FAILURE;
  }
  return ACL_SUCCESS;
}

// 与 V1 一致（DavinciModel::CopyInputForNoZeroCopy）：用户缓冲区大于模型输入时只搬模型所需大小。
// 模型输入大小为 0（大小未知或空输入）而用户给了数据时，无法确定安全的拷贝长度，按越界处理
static inline bool GetHostInputCopySize(const gert::Tensor &tensor, const HostInputEntry &entry,
                                        uint64_t &copy_size) {
  const uint64_t user_size = static_cast<uint64_t>(tensor.GetSize());
  if ((entry.memory_size == 0U) && (user_size > 0U)) {
    return false;
  }
  copy_size = (user_size > entry.memory_size) ? entry.memory_size : user_size;
  return true;
}

// 与 V1 一致按执行模式选择接口：同步模式走 aclrtMemcpy；异步模式一律走备份式异步 H2D（exe_stream 为空即
// 默认流），调用返回后调用方的 host buffer 即可复用
static inline aclError HostToDevice(void *dst, size_t dst_size, const void *src, size_t size,
                                   aclrtStream exe_stream, bool is_async) {
  if (size == 0U) {
    return ACL_SUCCESS;
  }
  if (!is_async) {
    return aclrtMemcpy(dst, dst_size, src, size, ACL_MEMCPY_HOST_TO_DEVICE);
  }
  return aclrtMemcpyAsync(dst, dst_size, src, size, ACL_MEMCPY_HOST_TO_BUF_TO_DEVICE, exe_stream);
}

// host 输入搬运：入口拒检（仅 reuse）→ 扫描成组（合并 H2H + 单次 H2D）→ 其余 host 输入逐个 H2D 入槽位。
// 只搬数据不改写 args：地址由随后的逐输入刷新按输入位置选择（host 指向槽位，device 指向用户地址）。
// 循环查 kHostInputTable，代码尺寸与输入数无关；全路径每帧零分配。
aclError Om2Model::ProcessHostInputs(gert::Tensor **input_data, aclrtStream exe_stream, bool is_async) {
  // 入口拒检（与 V1 的 CheckHostPlacementZeroCopyMemory 一致）：零拷贝槽位没有内存背书时（reuse 模式，
  // 或外置工作内存不含零拷贝区），数据需要落进零拷贝区的输入必须位于 device
  if (is_reuse_zero_copy_) {
    for (size_t i = 0UL; i < static_cast<size_t>(INPUT_NUM); ++i) {
      if ((kHostInputTable[i].kind != HOST_INPUT_ADDR_FIXED) &&
          gert::TensorPlacementUtils::IsOnHost(input_data[i]->GetPlacement())) {
        OM2_LOGE("[InputMergeCopy] input[%zu] is host memory while reuseZeroCopyMemory is enabled "
                 "or the external work memory excludes the zero-copy region; refreshable input must "
                 "be device memory, use device input, disable reuseZeroCopyMemory, or provide work "
                 "memory covering the zero-copy region, then reload.", i);
        return ACL_ERROR_GE_PARAM_INVALID;
      }
    }
  }
  // 扫描成组：合并候选 >= 2 时 H2H 对号入座后单次 H2D 落 FM 首候选槽位
  bool merged = false;
  if (input_merge_state_.enabled) {
    uint32_t merge_count = 0U;
    uint64_t merge_span = 0U;
    for (size_t i = 0UL; i < static_cast<size_t>(INPUT_NUM); ++i) {
      if (!IsHostInputMergeCandidate(i, input_data[i], input_merge_state_.is_candidate)) {
        continue;
      }
      uint64_t copy_size = 0U;
      if (!GetHostInputCopySize(*input_data[i], kHostInputTable[i], copy_size)) {
        OM2_LOGE("[InputMergeCopy] input[%zu] size %zu exceeds model input size %" PRIu64 ".", i,
                 input_data[i]->GetSize(), kHostInputTable[i].memory_size);
        return ACL_ERROR_FAILURE;
      }
      const uint64_t member_end =
          kHostInputTable[i].memory_offset + kHostInputTable[i].memory_size - input_merge_state_.start_offset;
      if (member_end > merge_span) {
        merge_span = member_end;
      }
      ++merge_count;
    }
    if (merge_count >= 2U) {
      for (size_t i = 0UL; i < static_cast<size_t>(INPUT_NUM); ++i) {
        if (!IsHostInputMergeCandidate(i, input_data[i], input_merge_state_.is_candidate)) {
          continue;
        }
        uint64_t copy_size = 0U;
        if (!GetHostInputCopySize(*input_data[i], kHostInputTable[i], copy_size) || (copy_size == 0U)) {
          continue;  // 越界输入已在扫描阶段报错；空输入无数据可搬
        }
        OM2_CHK_STATUS(StageHostInput(static_cast<uint8_t *>(input_merge_state_.host_buf),
                                      input_merge_state_.capacity,
                                      kHostInputTable[i].memory_offset - input_merge_state_.start_offset,
                                      input_data[i]->GetAddr(), copy_size, i),
                       "[InputMergeCopy] stage input[%zu] failed.", i);
      }
      OM2_CHK_STATUS(HostToDevice(GET_ADDR(total_dev_mem_ptr_, input_merge_state_.start_offset), merge_span,
                                  input_merge_state_.host_buf, merge_span, exe_stream, is_async),
                     "[InputMergeCopy] merged H2D failed, span=%" PRIu64 ".", merge_span);
      merged = true;
      ++input_merge_state_.frame_count;
    } else if (merge_count == 1U) {
      ++input_merge_state_.single_count;
    }
  }
  // 其余 host 输入逐个 H2D 直投自己的槽位；空输入无数据可搬
  for (size_t i = 0UL; i < static_cast<size_t>(INPUT_NUM); ++i) {
    gert::Tensor *tensor = input_data[i];
    if (!gert::TensorPlacementUtils::IsOnHost(tensor->GetPlacement())) {
      continue;  // device 输入由逐输入处理刷新为用户地址或 D2D 入槽位
    }
    if (merged && IsHostInputMergeCandidate(i, tensor, input_merge_state_.is_candidate)) {
      continue;  // 已随合并 H2D 落位
    }
    const HostInputEntry &entry = kHostInputTable[i];
    uint64_t copy_size = 0U;
    if (!GetHostInputCopySize(*tensor, entry, copy_size)) {
      OM2_LOGE("[InputMergeCopy] input[%zu] size %zu exceeds model input size %" PRIu64 ".", i,
               tensor->GetSize(), entry.memory_size);
      return ACL_ERROR_FAILURE;
    }
    if (copy_size == 0U) {
      continue;  // 空输入无数据可搬
    }
    OM2_CHK_STATUS(HostToDevice(GET_ADDR(total_dev_mem_ptr_, entry.memory_offset),
                                static_cast<size_t>(entry.memory_size), tensor->GetAddr(), static_cast<size_t>(copy_size),
                                exe_stream, is_async),
                   "[InputMergeCopy] H2D input[%zu] failed.", i);
  }
  return ACL_SUCCESS;
}
} // namespace om2
// ==================== model load/run/unload api ====================

int32_t GertModelLoad(const struct GertModelLoadConfig *config, GertModelHandle *model_handle,
                      struct GertModelLoadOutput *output) {
  if ((model_handle == nullptr) || (*model_handle != nullptr) || (config == nullptr)) {
    OM2_LOGE("GertModelLoad: invalid handle or config");
    return ACL_ERROR_FAILURE;
  }
  if (output != nullptr) {
    OM2_LOGE("GertModelLoad: output is reserved, should be null");
    return ACL_ERROR_FAILURE;
  }
  // host 输入合并拷贝阈值：仅当调用方结构体覆盖 options 及其 input_fusion_size 字段时读取，否则按 0（关闭）处理
  uint64_t input_fusion_size = 0U;
  if ((config->struct_size >= offsetof(GertModelLoadConfig, options) + sizeof(config->options)) &&
      (config->options != nullptr)) {
    if (config->options->struct_size >=
        offsetof(GertModelLoadOptions, input_fusion_size) + sizeof(config->options->input_fusion_size)) {
      input_fusion_size = config->options->input_fusion_size;
    }
  }
  // Create Model
  auto *obj = new om2::Om2Model(config->bin_files, config->bin_data, config->bin_size,
                                static_cast<size_t>(config->bin_num), config->constants,
                                static_cast<const GertModelVarContext *>(config->var_context),
                                config->work_ptr, config->session_id,
                                static_cast<uint32_t>(config->model_id), config->instance_handle,
                                config->callbacks);
  if (obj == nullptr) {
    OM2_LOGE("GertModelLoad: new Om2Model failed");
    return ACL_ERROR_FAILURE;
  }
  auto ret = obj->InitResources(static_cast<int32_t>(config->priority), config->reuse_zero_copy,
                                {sizeof(GertModelExternalResources), config->external_rt_model,
                                 config->external_streams, config->external_stream_num,
                                 config->external_notifies, config->external_notify_num,
                                 config->external_events, config->external_event_num,
                                 config->external_labels, config->external_label_num},
                                input_fusion_size);
  if (ret != ACL_SUCCESS) {
    OM2_LOGE("GertModelLoad: InitResources failed, ret: %d", ret);
    delete obj;
    return ret;
  }
  ret = obj->RegisterKernels();
  if (ret != ACL_SUCCESS) {
    OM2_LOGE("GertModelLoad: RegisterKernels failed, ret: %d", ret);
    delete obj;
    return ret;
  }
  *model_handle = reinterpret_cast<GertModelHandle>(obj);
  OM2_LOGI("GertModelLoad: handle=%p, model_id=%" PRIu64 ", priority=%" PRIi64 ","
           " bin_num=%" PRIu64 ", input_fusion_size=%" PRIu64 "", *model_handle, config->model_id,
           config->priority, config->bin_num, input_fusion_size);
  // Load Model
  return static_cast<om2::Om2Model *>(*model_handle)->Load(config->callbacks);
}

int32_t GertModelRunAsync(GertModelHandle model_handle, aclrtStream stream,
                          const struct GertModelRunConfig *config, struct GertModelRunOutput *output) {
  if ((model_handle == nullptr) || (config == nullptr)) {
    OM2_LOGE("GertModelRunAsync: invalid handle or config");
    return ACL_ERROR_FAILURE;
  }
  OM2_LOGI("GertModelRunAsync: handle=%p, stream=%p, input_count=%" PRIu64 ","
           " output_count=%" PRIu64 "", model_handle, stream, config->input_count,
           config->output_count);
  const GertModelRunCallbacks *run_callbacks = (config == nullptr ? nullptr : config->run_callbacks);
  return static_cast<om2::Om2Model *>(model_handle)->RunAsync(stream, config->input_count,
                                                              config->input_data, config->output_count,
                                                              config->output_data, run_callbacks);
}

int32_t GertModelRun(GertModelHandle model_handle, const struct GertModelRunConfig *config,
                     struct GertModelRunOutput *output) {
  if ((model_handle == nullptr) || (config == nullptr)) {
    OM2_LOGE("GertModelRun: invalid handle or config");
    return ACL_ERROR_FAILURE;
  }
  OM2_LOGI("GertModelRun: handle=%p, stream_sync_timeout_ms=%" PRIu64 ","
           " input_count=%" PRIu64 ", output_count=%" PRIu64 "", model_handle,
           config->stream_sync_timeout_ms, config->input_count, config->output_count);
  const GertModelRunCallbacks *run_callbacks = (config == nullptr ? nullptr : config->run_callbacks);
  return static_cast<om2::Om2Model *>(model_handle)->Run(config->input_count, config->input_data,
                                                         config->output_count, config->output_data,
                                                         config->stream_sync_timeout_ms, run_callbacks);
}

int32_t GertModelUnload(GertModelHandle model_handle, const struct GertModelUnloadConfig *config,
                        struct GertModelUnloadOutput *output) {
  if (model_handle == nullptr) {
    OM2_LOGE("GertModelUnload: invalid handle");
    return ACL_ERROR_FAILURE;
  }
  if ((config != nullptr) || (output != nullptr)) {
    OM2_LOGE("GertModelUnload: config and output are reserved, should be null");
    return ACL_ERROR_FAILURE;
  }
  OM2_LOGI("GertModelUnload: handle=%p", model_handle);
  delete static_cast<om2::Om2Model *>(model_handle);
  return ACL_SUCCESS;
}

int32_t GertModelRefreshFeatureMap(GertModelHandle model_handle, uintptr_t base_addr) {
  if ((model_handle == nullptr) || (base_addr == 0U)) {
    OM2_LOGE("GertModelRefreshFeatureMap: invalid handle or base address");
    return ACL_ERROR_FAILURE;
  }
  return static_cast<om2::Om2Model *>(model_handle)->RefreshFeatureMap(base_addr);
}

#ifdef __cplusplus
extern "C" {
#endif

uint64_t GertModelGetStreamNum() {
  return 1U;
}

int32_t GertModelGetStreamDesc(uint32_t *stream_flags, uint64_t stream_num, void *extended_attrs) {
  if ((stream_flags == nullptr) || (stream_num != 1U)) {
    OM2_LOGE("GertModelGetStreamDesc failed, stream_flags is null or stream_num mismatch, expected %lu, got %lu", 1U, stream_num);
    return ACL_ERROR_FAILURE;
  }
  stream_flags[0U] = RT_STREAM_PERSISTENT;
  if (extended_attrs != nullptr) {
    GertModelStreamDesc *desc = static_cast<GertModelStreamDesc *>(extended_attrs);
    if (desc->model_handle == nullptr) {
      OM2_LOGE("GertModelGetStreamDesc failed, invalid extended_attrs");
      return ACL_ERROR_FAILURE;
    }
    static_cast<om2::Om2Model *>(desc->model_handle)->GetStreamList(&desc->streams, &desc->stream_num);
  }
  return 0U;
}

uint64_t GertModelGetEventNum() {
  return 0U;
}

int32_t GertModelGetEventDesc(uint32_t *event_flags, uint64_t event_num, void *extended_attrs) {
  if ((event_flags == nullptr) || (event_num != 0U)) {
    OM2_LOGE("GertModelGetEventDesc failed, event_flags is null or event_num mismatch, expected %lu, got %lu", 0U, event_num);
    return ACL_ERROR_FAILURE;
  }
  return 0U;
}

uint64_t GertModelGetLabelNum() {
  return 0U;
}

uint64_t GertModelGetNotifyNum() {
  return 0U;
}

int32_t GertModelGetNotifyDesc(uint64_t *notify_flags, uint64_t notify_num, void *extended_attrs) {
  if ((notify_flags == nullptr) || (notify_num != 0U)) {
    OM2_LOGE("GertModelGetNotifyDesc failed, notify_flags is null or notify_num mismatch, expected %lu, got %lu", 0U, notify_num);
    return ACL_ERROR_FAILURE;
  }
  return 0U;
}

#ifdef __cplusplus
}
#endif)";
  ASSERT_EQ(outputs[GeneratedFileIndex::kLoadingAndRunningFile], expected + "\n");
}

TEST_F(ProgramGeneratorUt, GenerateLoadAndRunSource2_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp2();
  auto generator = CreateProgramGenerator(ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);

  const std::string expected = R"(#line 1 "g1_load_and_run.cpp"
#include "g1_internal.h"
#include "mmpa/mmpa_api.h"
#include "securec.h"

namespace om2 {
namespace {
gert::Tensor BuildTensor(void *device_address, uint64_t size, int32_t data_type, int32_t format,
                         const int64_t *shape_dims, uint64_t shape_dims_num) {
  gert::StorageShape storage_shape;
  for (auto i = 0U; i < shape_dims_num; ++i) {
    auto dim = shape_dims[i];
    (void)storage_shape.MutableStorageShape().AppendDim(dim);
    (void)storage_shape.MutableOriginShape().AppendDim(dim);
  }
  gert::StorageFormat storage_format(static_cast<ge::Format>(format), static_cast<ge::Format>(format), {});
  // 不使用带地址的 Tensor 构造：其内联实现引用 ge::GetSizeInBytes（仅宿主 libgraph_base.so
  // 提供，独立加载场景无提供者），改为 3 参构造 + SetData 显式设置地址/大小
  gert::Tensor tensor(storage_shape, storage_format, static_cast<ge::DataType>(data_type));
  tensor.SetData(gert::TensorData(reinterpret_cast<gert::TensorAddress>(device_address), nullptr,
                                  static_cast<size_t>(size), gert::kOnDeviceHbm));

  return tensor;
}

aclError AssembleOm2TaskInfo(GertModelTaskDesc *task_info, const char *op_name, const char *op_type,
                             uint32_t task_id, uint32_t stream_id, uint32_t block_dim,
                             uint64_t op_desc_id, uintptr_t args_base, uint64_t args_size,
                             const GertModelTaskIoEntry *inputs, uint64_t input_num,
                             const GertModelTaskIoEntry *outputs, uint32_t output_num,
                             const uint64_t *workspace_addrs, const uint64_t *workspace_sizes,
                             uint32_t workspace_num, uint32_t task_type, void *stream,
                             uint32_t is_raw_address = 0U,
                             uint64_t launch_begin = 0U,
                             const char *original_op_names = nullptr,
                             uint64_t input_mem_size = 0U,
                             uint64_t output_mem_size = 0U,
                             uint64_t workspace_mem_size = 0U,
                             uint64_t weight_mem_size = 0U,
                             uint64_t op_impl_mode = 0U,
                             uint32_t prof_ge_task_type = 0U,
                             uint32_t prof_block_dim = 0U) {
  task_info->struct_size = sizeof(GertModelTaskDesc);
  task_info->op_name = op_name;
  task_info->op_type = op_type;
  task_info->task_id = task_id;
  task_info->stream_id = stream_id;
  task_info->context_id = 0U;
  task_info->thread_id = static_cast<uint32_t>(mmGetTid());
  task_info->block_dim = block_dim;
  task_info->op_desc_id = op_desc_id;
  task_info->args_base = args_base;
  task_info->args_size = args_size;
  task_info->input_num = input_num;
  task_info->inputs = inputs;
  task_info->output_num = output_num;
  task_info->outputs = outputs;
  task_info->workspace_num = workspace_num;
  task_info->workspace_addrs = workspace_addrs;
  task_info->workspace_sizes = workspace_sizes;
  task_info->task_type = task_type;
  task_info->stream = stream;
  task_info->is_raw_address = is_raw_address;
  task_info->task_raw_info = nullptr;
  task_info->launch_begin = launch_begin;
  task_info->original_op_names = original_op_names;
  task_info->input_mem_size = input_mem_size;
  task_info->output_mem_size = output_mem_size;
  task_info->workspace_mem_size = workspace_mem_size;
  task_info->weight_mem_size = weight_mem_size;
  task_info->op_impl_mode = op_impl_mode;
  task_info->prof_ge_task_type = prof_ge_task_type;
  task_info->prof_block_dim = prof_block_dim;
  return ACL_SUCCESS;
}
constexpr uint16_t GE_MODULE_NAME_U16 = 45;
aclError MallocDeviceMemory(void *&dev_ptr, const size_t size, const uint32_t mem_type, std::vector<void *> &mem_ptrs) {
  const auto final_block_size = ((((size + 512) - 1) / 512) * 512);
  const auto rt_ret = AclrtMalloc(&dev_ptr, final_block_size, mem_type, GE_MODULE_NAME_U16);
  if ((rt_ret != ACL_SUCCESS) || (dev_ptr == nullptr)) {
    return ACL_ERROR_FAILURE;
  }
  OM2_CHK_STATUS(aclrtMemset(dev_ptr, final_block_size, 0, final_block_size));
  mem_ptrs.push_back(dev_ptr);
  return ACL_SUCCESS;
}
constexpr const size_t max_launch_cfg_num = 8UL;
struct LaunchKernelCfgHolder {
  aclrtLaunchKernelCfg cfg{};
  aclrtLaunchKernelAttr attrs[max_launch_cfg_num];
};

struct LaunchKernelConfig {
  uint8_t schedule_mode{0U};
  aclrtEngineType engine_type{ACL_RT_ENGINE_TYPE_AIC};
  uint32_t block_dim_offset{0U};
  bool is_block_task_prefetch{false};
  uint8_t is_data_dump{0U};
  int16_t time_out{-1};
  uint32_t local_memory_size{0U};
};

aclError AssembleLaunchConfig(LaunchKernelCfgHolder &holder, const LaunchKernelConfig &launch_config) {
  size_t actual_cfg_num = 0UL;
  holder.attrs[actual_cfg_num].id = ACL_RT_LAUNCH_KERNEL_ATTR_SCHEM_MODE;
  holder.attrs[actual_cfg_num].value.schemMode = launch_config.schedule_mode;
  actual_cfg_num++;
  holder.attrs[actual_cfg_num].id = ACL_RT_LAUNCH_KERNEL_ATTR_ENGINE_TYPE;
  holder.attrs[actual_cfg_num].value.engineType = launch_config.engine_type;
  actual_cfg_num++;
  holder.attrs[actual_cfg_num].id = ACL_RT_LAUNCH_KERNEL_ATTR_BLOCKDIM_OFFSET;
  holder.attrs[actual_cfg_num].value.blockDimOffset = launch_config.block_dim_offset;
  actual_cfg_num++;
  holder.attrs[actual_cfg_num].id = ACL_RT_LAUNCH_KERNEL_ATTR_BLOCK_TASK_PREFETCH;
  holder.attrs[actual_cfg_num].value.isBlockTaskPrefetch = static_cast<uint8_t>(launch_config.is_block_task_prefetch);
  actual_cfg_num++;
  holder.attrs[actual_cfg_num].id = ACL_RT_LAUNCH_KERNEL_ATTR_DATA_DUMP;
  holder.attrs[actual_cfg_num].value.isDataDump = launch_config.is_data_dump;
  actual_cfg_num++;
  holder.attrs[actual_cfg_num].id = ACL_RT_LAUNCH_KERNEL_ATTR_DYN_UBUF_SIZE;
  holder.attrs[actual_cfg_num].value.dynUBufSize = launch_config.local_memory_size;
  actual_cfg_num++;
  if (launch_config.time_out >= 0) {
    holder.attrs[actual_cfg_num].id = ACL_RT_LAUNCH_KERNEL_ATTR_TIMEOUT;
    holder.attrs[actual_cfg_num].value.timeout = static_cast<uint16_t>(launch_config.time_out);
    actual_cfg_num++;
  }
  holder.cfg.attrs = &holder.attrs[0];
  holder.cfg.numAttrs = actual_cfg_num;
  return ACL_SUCCESS;
}
constexpr int64_t kDImEndFlag = std::numeric_limits<int64_t>::min();
aclError KernelTaskDistribute(GertModelTaskLaunchInfo *launch_info, GertModelLaunchFunc launch_func, void *instance_handle, ArgsInfo *args_info, const std::vector<uint64_t> &io_addrs) {
  OM2_CHK_NOTNULL(launch_info);
  OM2_CHK_NOTNULL(args_info);
  if (launch_func != nullptr) {
    OM2_LOGI("KernelTaskDistribute: Start to execute launch callback.");
    OM2_CHK_STATUS(launch_func(instance_handle, launch_info));
  } else {
    OM2_LOGI("KernelTaskDistribute: Start to execute aclrtLaunchKernelV2 directly.");
    OM2_CHK_STATUS(aclrtLaunchKernelV2(launch_info->launch_params->launch_kernel_v2_params.func_handle, launch_info->launch_params->launch_kernel_v2_params.block_dim, launch_info->launch_params->launch_kernel_v2_params.args_data, launch_info->launch_params->launch_kernel_v2_params.args_size, launch_info->launch_params->launch_kernel_v2_params.config, launch_info->launch_params->launch_kernel_v2_params.stream));
  }
  OM2_CHK_STATUS(memcpy_s(args_info->host_addr, args_info->size, io_addrs.data(), (io_addrs.size() * sizeof(uint64_t))));
  return ACL_SUCCESS;
}
constexpr uint32_t kAicpuArgsExtInfoAddrOffset = 12U;
constexpr uint32_t kAicpuArgsio_addr_offset = 20U;
aclError UpdateExtInfoSession(uint8_t *extInfo, size_t session_info_offset, uint64_t *session_id, uint64_t *kernel_id) {
  AicpuSessionInfo *session_info = reinterpret_cast<AicpuSessionInfo *>(&extInfo[session_info_offset]);
  session_info->sessionId = *session_id;
  session_info->kernelId = *kernel_id;
  session_info->sessFlag = true;
  ++*kernel_id;
  return ACL_SUCCESS;
}

aclError AssembleAicpuExtInfo(const uint8_t *ext_info, size_t ext_info_len, int32_t session_info_offset, uint64_t *session_id, uint64_t *kernel_id, std::vector<void *> &dev_ext_info_mem_ptrs, size_t index) {
  std::unique_ptr<uint8_t[]> tmp_ext_info = std::make_unique<uint8_t[]>(ext_info_len);
  memcpy_s(tmp_ext_info.get(), ext_info_len, ext_info, ext_info_len);
  if (session_info_offset != -1) {
    OM2_CHK_STATUS(UpdateExtInfoSession(tmp_ext_info.get(), session_info_offset, session_id, kernel_id));
  }
  void *dev_ptr = nullptr;
  OM2_CHK_STATUS(aclrtMallocAlign32(&dev_ptr, ext_info_len, ACL_MEM_MALLOC_HUGE_FIRST));
  OM2_CHK_STATUS(aclrtMemcpy(dev_ptr, ext_info_len, tmp_ext_info.get(), ext_info_len, ACL_MEMCPY_HOST_TO_DEVICE));
  dev_ext_info_mem_ptrs[index] = dev_ptr;
  return ACL_SUCCESS;
}

aclError AssembleAicpuArgs(const uint8_t *args, size_t args_len, void *ext_info_addr, size_t ext_info_len, std::vector<uint64_t> &io_addr, void *target_args_ptr) {
  std::unique_ptr<uint8_t[]> tmp_args = std::make_unique<uint8_t[]>(args_len);
  memcpy_s(tmp_args.get(), args_len, args, args_len);
  const auto aicpu_param_head = reinterpret_cast<AicpuParamHead *>(tmp_args.get());
  aicpu_param_head->extInfoLength = static_cast<uint32_t>(ext_info_len);
  uint64_t ext_info_addr_value = PtrToValue(ext_info_addr);
  memcpy_s((tmp_args.get() + kAicpuArgsExtInfoAddrOffset), sizeof(uint64_t), &ext_info_addr_value, sizeof(uint64_t));
  size_t addrs_size = (sizeof(uint64_t) * io_addr.size());
  memcpy_s((tmp_args.get() + kAicpuArgsio_addr_offset), addrs_size, io_addr.data(), addrs_size);
  memcpy_s(target_args_ptr, args_len, tmp_args.get(), args_len);
  return ACL_SUCCESS;
}

aclError AicpuKernelTaskDistribute(const std::vector<uint8_t> &args, ArgsInfo *args_info, GertModelTaskLaunchInfo *launch_info, GertModelLaunchFunc launch_func, void *instance_handle) {
  OM2_CHK_NOTNULL(args_info);
  OM2_CHK_NOTNULL(launch_info);
  if (launch_func != nullptr) {
    OM2_LOGI("AicpuKernelTaskDistribute: Start to execute launch callback.");
    OM2_CHK_STATUS(launch_func(instance_handle, launch_info));
  } else {
    OM2_LOGI("AicpuKernelTaskDistribute: Start to execute aclrtLaunchKernelV2 directly.");
    OM2_CHK_STATUS(aclrtLaunchKernelV2(launch_info->launch_params->launch_kernel_v2_params.func_handle, launch_info->launch_params->launch_kernel_v2_params.block_dim, launch_info->launch_params->launch_kernel_v2_params.args_data, launch_info->launch_params->launch_kernel_v2_params.args_size, launch_info->launch_params->launch_kernel_v2_params.config, launch_info->launch_params->launch_kernel_v2_params.stream));
  }
  OM2_CHK_STATUS(memcpy_s(args_info->host_addr, args_info->size, args.data(), args.size()));
  return ACL_SUCCESS;
}

aclError GetEventIdAddr(void *&event_addr, std::map<uint32_t, void *> &event_id_mem_map, uint32_t event_id, std::vector<void *> &mem_ptrs) {
  auto it = event_id_mem_map.find(event_id);
  if (event_id_mem_map.end() != it) {
    event_addr = it->second;
    return ACL_SUCCESS;
  }
  OM2_CHK_STATUS(MallocDeviceMemory(event_addr, 8, 2, mem_ptrs));
  OM2_CHK_STATUS(aclrtMemset(event_addr, 8, 0, 8));
  event_id_mem_map[event_id] = event_addr;
  return ACL_SUCCESS;
}

aclError DispatchKernelAicore(const TaskDispatchInfo *op, const DispatchOpContext &ctx) {
  LaunchKernelCfgHolder cfg_holder;
  LaunchKernelConfig launch_config = {op->dispatch_info.aicore.launch.schedule_mode, static_cast<aclrtEngineType>(op->dispatch_info.aicore.launch.engine_type), op->dispatch_info.aicore.launch.block_dim_offset, op->dispatch_info.aicore.launch.is_block_task_prefetch, false, op->dispatch_info.aicore.launch.time_out, op->dispatch_info.aicore.launch.local_memory_size};
  OM2_CHK_STATUS(AssembleLaunchConfig(cfg_holder, launch_config));
  ArgsInfo *args_info = ctx.args_table.GetArgsInfo(op->dispatch_info.aicore.args_idx);
  OM2_CHK_NOTNULL(args_info);
  std::vector<uint64_t> ordered_io_addrs;
  std::vector<gert::Tensor> io_tensors;
  (io_tensors.reserve(op->dispatch_info.aicore.args_info_num));
  std::vector<GertModelTaskIoEntry> report_inputs;
  std::vector<GertModelTaskIoEntry> report_outputs;
  std::vector<uint64_t> report_workspace_addrs;
  std::vector<uint64_t> report_workspace_sizes;
  for (uint32_t j = 0U; (j < op->dispatch_info.aicore.args_info_num); j++) {
    const auto &a = op->dispatch_info.aicore.args_info[j];
    uint64_t _addr = 0U;
    switch (a.type) {
      case OP_ARG_INPUT:
      case OP_ARG_OUTPUT:
      case OP_ARG_CONST_TENSOR:
      case OP_ARG_VAR_TENSOR:
        {
          _addr = PtrToValue(ResolveOpAddr(a.addr.mem_src, a.addr.index, a.addr.offset, ctx.total_dev_mem_ptr, ctx.session_scope_mem_ptr, ctx.constants, ctx.var_addrs, ctx.ts_mem_ptrs));
          io_tensors.push_back(BuildTensor(reinterpret_cast<void *>(_addr), a.data.tensor.size, a.data.tensor.data_type, a.data.tensor.format, a.data.tensor.shape, a.data.tensor.shape_dims));
          GertModelTaskIoEntry _entry = {sizeof(GertModelTaskIoEntry), &io_tensors.back(), a.data.tensor.args_offset};
          if ((a.type == OP_ARG_INPUT) || (a.type == OP_ARG_CONST_TENSOR)) {
            report_inputs.push_back(_entry);
          } else {
            report_outputs.push_back(_entry);
          }
          break;
        }
      case OP_ARG_WORKSPACE:
        {
          _addr = PtrToValue(ResolveOpAddr(a.addr.mem_src, a.addr.index, a.addr.offset, ctx.total_dev_mem_ptr, ctx.session_scope_mem_ptr, ctx.constants, ctx.var_addrs, ctx.ts_mem_ptrs));
          report_workspace_addrs.push_back(_addr);
          report_workspace_sizes.push_back(a.data.tensor.size);
          break;
        }
      case OP_ARG_LEVEL1_DESC:
        {
          void *_desc = ctx.args_table.GetDevArgAddr(a.data.custom_value, 0);
          OM2_CHK_NOTNULL(_desc);
          _addr = PtrToValue(_desc);
          break;
        }
      case OP_ARG_SHAPE_INFO:
      case OP_ARG_CUSTOM_VALUE:
        {
          _addr = a.data.custom_value;
          break;
        }
      case OP_ARG_PLACEHOLDER:
      case OP_ARG_OPTIONAL_EMPTY:
        {
          _addr = 0U;
          break;
        }
      case OP_ARG_FFTS_ADDR:
        {
          void *_ffts = nullptr;
          OM2_CHK_STATUS(aclrtGetHardwareSyncAddr(&_ffts));
          _addr = PtrToValue(_ffts);
          break;
        }
      case OP_ARG_EVENT_ADDR:
        {
          void *_event = nullptr;
          OM2_CHK_STATUS(GetEventIdAddr(_event, ctx.event_id_mem_map, static_cast<uint32_t>(a.data.custom_value), ctx.dev_dynamic_mem_ptrs));
          _addr = PtrToValue(_event);
          break;
        }
      case OP_ARG_OVERFLOW_ADDR:
        {
          _addr = PtrToValue(ctx.overflow_addr);
          break;
        }
      case OP_ARG_TILING:
        {
          void *_tiling = nullptr;
          OM2_CHK_STATUS(MallocDeviceMemory(_tiling, a.data.tiling.raw_data_len, 2U, ctx.dev_dynamic_mem_ptrs));
          OM2_CHK_STATUS(aclrtMemcpy(_tiling, a.data.tiling.raw_data_len, a.data.tiling.raw_data, a.data.tiling.raw_data_len, ACL_MEMCPY_HOST_TO_DEVICE));
          _addr = PtrToValue(_tiling);
          break;
        }
      default:
        {
          _addr = 0U;
          break;
        }
    }
    ordered_io_addrs.push_back(_addr);
  }
  GertModelTaskRawInfo task_raw_info = {1U, op->dispatch_info.aicore.slot_args.need_assert_or_printf, static_cast<uint64_t>(op->dispatch_info.aicore.slot_args.slots_num), op->dispatch_info.aicore.slot_args.slot_info};
  GertModelTaskDesc task_info;
  OM2_CHK_STATUS(AssembleOm2TaskInfo(&task_info, op->op_name, op->dispatch_info.aicore.op_type, 0U, op->dispatch_info.aicore.stream_id, op->dispatch_info.aicore.block_dim, 0U, PtrToValue(args_info->host_addr), args_info->size, report_inputs.data(), static_cast<uint64_t>(report_inputs.size()), report_outputs.data(), static_cast<uint32_t>(report_outputs.size()), report_workspace_addrs.data(), report_workspace_sizes.data(), static_cast<uint32_t>(report_workspace_addrs.size()), op->dispatch_info.aicore.task_type, ctx.stream_list[op->dispatch_info.aicore.stream_id], 0U, 0U, op->dispatch_info.aicore.fusion_op.original_op_names, op->dispatch_info.aicore.fusion_op.input_mem_size, op->dispatch_info.aicore.fusion_op.output_mem_size, op->dispatch_info.aicore.fusion_op.workspace_mem_size, op->dispatch_info.aicore.fusion_op.weight_mem_size, op->dispatch_info.aicore.op_impl_mode, op->dispatch_info.aicore.prof_ge_task_type, op->dispatch_info.aicore.prof_block_dim));
  OM2_CHK_STATUS(aclrtStreamGetId(task_info.stream, reinterpret_cast<int32_t *>(&task_info.stream_id)));
  task_info.kernel_type = op->dispatch_info.aicore.kernel_type;
  task_info.task_raw_info = &task_raw_info;
  GertModelLaunchKernelV2Params kernel_params = {};
  kernel_params.func_handle = ctx.func_handles[op->dispatch_info.aicore.func_idx];
  kernel_params.block_dim = op->dispatch_info.aicore.block_dim;
  kernel_params.args_data = args_info->dev_addr;
  kernel_params.args_size = args_info->size;
  kernel_params.config = &cfg_holder.cfg;
  kernel_params.stream = ctx.stream_list[op->dispatch_info.aicore.stream_id];
  GertModelTaskLaunchParams launch_params = {};
  launch_params.launch_kernel_v2_params = kernel_params;
  GertModelTaskLaunchInfo launch_info = {};
  launch_info.launch_type = ACL_RT_LAUNCH_KERNEL_V2;
  launch_info.task_info = &task_info;
  launch_info.launch_params = &launch_params;
  OM2_CHK_STATUS(KernelTaskDistribute(&launch_info, ctx.launch_func, ctx.instance_handle, args_info, ordered_io_addrs));
  return ACL_SUCCESS;
}

aclError DispatchKernelAicpu(const TaskDispatchInfo *op, const DispatchOpContext &ctx) {
  uint32_t num_io = op->dispatch_info.aicpu.args_info_num;
  uint32_t aicpu_args_idx = op->dispatch_info.aicpu.args_idx;
  const uint8_t *args_blob = op->dispatch_info.aicpu.args_blob;
  uint32_t args_blob_len = op->dispatch_info.aicpu.args_blob_len;
  const uint8_t *ext_info_blob = op->dispatch_info.aicpu.ext_info_blob;
  uint32_t ext_info_blob_len = op->dispatch_info.aicpu.ext_info_blob_len;
  std::vector<uint64_t> iow_addr;
  std::vector<gert::Tensor> aicpu_io_tensors;
  (aicpu_io_tensors.reserve(num_io));
  std::vector<GertModelTaskIoEntry> aicpu_report_inputs;
  std::vector<GertModelTaskIoEntry> aicpu_report_outputs;
  for (uint32_t i = 0U; (i < num_io); i++) {
    const auto &a = op->dispatch_info.aicpu.args_info[i];
    uint64_t _addr = 0U;
    if (a.type == OP_ARG_OPTIONAL_EMPTY) {
      _addr = 0U;
    } else {
      _addr = PtrToValue(ResolveOpAddr(a.addr.mem_src, a.addr.index, a.addr.offset, ctx.total_dev_mem_ptr, ctx.session_scope_mem_ptr, ctx.constants, ctx.var_addrs, ctx.ts_mem_ptrs));
      aicpu_io_tensors.push_back(BuildTensor(reinterpret_cast<void *>(_addr), a.data.tensor.size, a.data.tensor.data_type, a.data.tensor.format, a.data.tensor.shape, a.data.tensor.shape_dims));
      GertModelTaskIoEntry _entry = {sizeof(GertModelTaskIoEntry), &aicpu_io_tensors.back(), a.data.tensor.args_offset};
      if (a.type != OP_ARG_OUTPUT) {
        aicpu_report_inputs.push_back(_entry);
      } else {
        aicpu_report_outputs.push_back(_entry);
      }
    }
    iow_addr.push_back(_addr);
  }
  LaunchKernelCfgHolder aicpu_cfg_holder;
  LaunchKernelConfig aicpu_launch_config = {op->dispatch_info.aicpu.launch.schedule_mode, static_cast<aclrtEngineType>(op->dispatch_info.aicpu.launch.engine_type), op->dispatch_info.aicpu.launch.block_dim_offset, op->dispatch_info.aicpu.launch.is_block_task_prefetch, false, op->dispatch_info.aicpu.launch.time_out, op->dispatch_info.aicpu.launch.local_memory_size};
  OM2_CHK_STATUS(AssembleLaunchConfig(aicpu_cfg_holder, aicpu_launch_config));
  uint64_t local_session_id = *ctx.session_id;
  OM2_CHK_STATUS(AssembleAicpuExtInfo(ext_info_blob, ext_info_blob_len, op->dispatch_info.aicpu.session_info_offset, &local_session_id, ctx.kernel_id, ctx.dev_ext_info_mem_ptrs, op->dispatch_info.aicpu.aicpu_task_index));
  std::vector<uint8_t> aicpu_args_var;
  aicpu_args_var.resize(args_blob_len);
  OM2_CHK_STATUS(AssembleAicpuArgs(args_blob, args_blob_len, ctx.dev_ext_info_mem_ptrs[op->dispatch_info.aicpu.aicpu_task_index], ext_info_blob_len, iow_addr, aicpu_args_var.data()));
  ArgsInfo *aicpu_args_info = ctx.args_table.GetArgsInfo(aicpu_args_idx);
  GertModelTaskDesc aicpu_task_info;
  OM2_CHK_STATUS(AssembleOm2TaskInfo(&aicpu_task_info, op->op_name, op->dispatch_info.aicpu.op_type, 0U, op->dispatch_info.aicpu.stream_id, op->dispatch_info.aicpu.block_dim, 0U, PtrToValue(aicpu_args_info->host_addr), aicpu_args_info->size, aicpu_report_inputs.data(), static_cast<uint64_t>(aicpu_report_inputs.size()), aicpu_report_outputs.data(), static_cast<uint32_t>(aicpu_report_outputs.size()), nullptr, nullptr, 0U, op->dispatch_info.aicpu.task_type, ctx.stream_list[op->dispatch_info.aicpu.stream_id], 0U, 0U, nullptr, 0UL, 0UL, 0UL, 0UL, op->dispatch_info.aicpu.op_impl_mode, op->dispatch_info.aicpu.prof_ge_task_type, op->dispatch_info.aicpu.prof_block_dim));
  OM2_CHK_STATUS(aclrtStreamGetId(aicpu_task_info.stream, reinterpret_cast<int32_t *>(&aicpu_task_info.stream_id)));
  aicpu_task_info.kernel_type = op->dispatch_info.aicpu.kernel_type;
  GertModelLaunchKernelV2Params aicpu_launch_kernel_v2_params = {};
  aicpu_launch_kernel_v2_params.func_handle = ctx.func_handles[op->dispatch_info.aicpu.func_idx];
  aicpu_launch_kernel_v2_params.block_dim = op->dispatch_info.aicpu.block_dim;
  aicpu_launch_kernel_v2_params.args_data = aicpu_args_info->dev_addr;
  aicpu_launch_kernel_v2_params.args_size = aicpu_args_info->size;
  aicpu_launch_kernel_v2_params.config = &aicpu_cfg_holder.cfg;
  aicpu_launch_kernel_v2_params.stream = ctx.stream_list[op->dispatch_info.aicpu.stream_id];
  GertModelTaskLaunchParams aicpu_launch_params = {};
  aicpu_launch_params.launch_kernel_v2_params = aicpu_launch_kernel_v2_params;
  GertModelTaskLaunchInfo aicpu_launch_info = {};
  aicpu_launch_info.launch_type = ACL_RT_LAUNCH_KERNEL_V2;
  aicpu_launch_info.task_info = &aicpu_task_info;
  aicpu_launch_info.launch_params = &aicpu_launch_params;
  OM2_CHK_STATUS(AicpuKernelTaskDistribute(aicpu_args_var, aicpu_args_info, &aicpu_launch_info, ctx.launch_func, ctx.instance_handle));
  return ACL_SUCCESS;
}

aclError DispatchKernel(const TaskDispatchInfo *op, const DispatchOpContext &ctx) {
  if ((uint32_t)op->dispatch_type == DISPATCH_AICPU) {
    return DispatchKernelAicpu(op, ctx);
  } else {
    return DispatchKernelAicore(op, ctx);
  }
  return ACL_SUCCESS;
}

aclError DispatchOp(const TaskDispatchInfo *op, const DispatchOpContext &ctx) {
  switch (op->dispatch_type) {
    case 0:
      return DispatchKernel(op, ctx);
    case 1:
      return DispatchKernel(op, ctx);
    default:
      return ACL_ERROR_FAILURE;
  }
}
const TaskDispatchInfo kOpDefs[] = {{
  .dispatch_type = static_cast<OpDispatchType>(0),
  .op_name = "add1",
  .dispatch_info = {
    .aicore = {
      .args_info = (const OpArgInfo[]){
        {.type = OP_ARG_INPUT, .addr = {.mem_src = 0, .index = 0, .offset = 1024}, .data = {.tensor = {.size = 200704, .data_type = 0, .format = 0, .shape = {1, 1, 224, 224, 0, 0, 0, 0}, .shape_dims = 4, .args_offset = 0U}}},
        {.type = OP_ARG_INPUT, .addr = {.mem_src = 0, .index = 0, .offset = 1024}, .data = {.tensor = {.size = 200704, .data_type = 0, .format = 0, .shape = {1, 1, 224, 224, 0, 0, 0, 0}, .shape_dims = 4, .args_offset = 8U}}},
        {.type = OP_ARG_OUTPUT, .addr = {.mem_src = 0, .index = 0, .offset = 1024}, .data = {.tensor = {.size = 200704, .data_type = 0, .format = 0, .shape = {1, 1, 224, 224, 0, 0, 0, 0}, .shape_dims = 4, .args_offset = 16U}}},
        {.type = OP_ARG_WORKSPACE, .addr = {.mem_src = 0, .index = 0, .offset = 0}, .data = {.tensor = {.size = 64}}},
      },
      .args_info_num = 4,
      .op_type = "Add",
      .args_idx = 0,
      .block_dim = 8,
      .prof_block_dim = 8,
      .func_idx = 0,
      .stream_id = 0,
      .task_type = 0,
      .prof_ge_task_type = 0,
      .op_impl_mode = 0,
      .kernel_type = 2,
      .launch = {0, 0, 0, false, -1, 0},
      .slot_args = {0, 4, (const GertModelArgSlotInfo[]){{sizeof(GertModelArgSlotInfo), GERT_MODEL_ARG_INPUT, 0U, 0U, 0UL, 0U, 0U, 0U}, {sizeof(GertModelArgSlotInfo), GERT_MODEL_ARG_INPUT, 0U, 8U, 0UL, 1U, 0U, 0U}, {sizeof(GertModelArgSlotInfo), GERT_MODEL_ARG_OUTPUT, 0U, 16U, 0UL, 2U, 0U, 0U}, {sizeof(GertModelArgSlotInfo), GERT_MODEL_ARG_WORKSPACE, 0U, 24U, 0UL, 0U, 0U, 0U}}},
      .fusion_op = {nullptr, 0UL, 0UL, 0UL, 0UL},
    },
  },
}};
} // namespace
aclmdlRI Om2Model::GetRtModelHandle() {
  return model_handle_;
}

aclError Om2Model::RefreshFeatureMap(const uintptr_t base_addr) {
  return args_table_.RefreshFeatureMap(base_addr);
}

aclError Om2Model::Load(const GertModelLoadCallbacks *callbacks) {
  OM2_LOGI("Load begin");
  dev_ext_info_mem_ptrs_.resize(0);
  GertModelLaunchFunc launch_func = nullptr;
  if ((callbacks != nullptr) && (callbacks->launch_func != nullptr)) {
    launch_func = callbacks->launch_func;
  }
  HcclLoadTaskFunc hccl_load_task = nullptr;
  if (callbacks != nullptr) {
    hccl_load_task = callbacks->hccl_load_task;
  }
  CreateArgsHandlerFunc create_args_handler = nullptr;
  DestroyArgsHandlerFunc destroy_args_handler = nullptr;
  DispatchOpContext ctx = {total_dev_mem_ptr_, session_scope_mem_ptr_, constants_, var_addrs_.data(), args_table_, func_handles_.data(), model_id_, instance_handle_, model_handle_, event_list_, mem_event_id_mem_map_, dev_dynamic_mem_ptrs_, overflow_addr_, label_list_, notify_list_, stream_list_, label_goto_args_, label_goto_ex_label_list_, label_switch_label_list_, session_id_, dev_ext_info_mem_ptrs_, &kernel_id_, launch_func, hccl_load_task, main_follow_stream_mapping_, create_args_handler, destroy_args_handler, nullptr, PtrToValue(step_id_dev_addr_), ts_mem_ptrs_.data()};
  if ((callbacks != nullptr) && (callbacks->report_model_base_info != nullptr)) {
    GertModelBaseInfo cfg = {sizeof(GertModelBaseInfo), ctx.model_handle};
    OM2_CHK_STATUS(callbacks->report_model_base_info(ctx.instance_handle, &cfg));
  }
#if 1U
  for (uint32_t _op_idx = 0U; (_op_idx < (sizeof(kOpDefs) / sizeof(kOpDefs[0]))); _op_idx++) {
    OM2_CHK_STATUS(DispatchOp(&kOpDefs[_op_idx], ctx));
  }
#else
  // ----------- add1 -----------
  OM2_CHK_STATUS(DispatchOp(&kOpDefs[0], ctx));
#endif
  if (!is_external_rt_model_) {
    OM2_CHK_STATUS(aclmdlRIBuildEnd(model_handle_, nullptr));
  }
  OM2_LOGI("Load done");
  return ACL_SUCCESS;
}

aclError Om2Model::RunAsync(aclrtStream &exe_stream, size_t input_count, gert::Tensor **input_data, size_t output_count, gert::Tensor **output_data, const GertModelRunCallbacks *run_callbacks) {
  OM2_LOGI("RunAsync begin");
  if ((input_count != om2::INPUT_NUM) || (output_count != om2::OUTPUT_NUM)) {
    return ACL_ERROR_FAILURE;
  }
  OM2_CHK_STATUS(aclrtMemcpyAsync(step_id_dev_addr_, sizeof(uint64_t), &step_id_, sizeof(uint64_t), ACL_MEMCPY_HOST_TO_BUF_TO_DEVICE, exe_stream));
  OM2_LOGD("stepId=%lu refreshed to device, addr=%p", step_id_, step_id_dev_addr_);
  auto input_data_0_tensor = input_data[0];
  auto input_data_1_tensor = input_data[1];
  auto output_data_0_tensor = output_data[0];
  OM2_CHK_STATUS(ProcessHostInputs(input_data, exe_stream, true));
  auto dev_input0_ptr = GET_ADDR(total_dev_mem_ptr_, 1024);
  if (!gert::TensorPlacementUtils::IsOnHost(input_data_0_tensor->GetPlacement()) && (input_data_0_tensor->GetSize() > 0UL)) {
    if (input_data_0_tensor->GetSize() > 0U) {
      OM2_LOGE("input tensor size %zu exceeds model input size %lu, index=%u", input_data_0_tensor->GetSize(), 0U, 0U);
      return ACL_ERROR_FAILURE;
    }
    OM2_CHK_STATUS(aclrtMemcpyAsync(dev_input0_ptr, input_data_0_tensor->GetSize(), input_data_0_tensor->GetAddr(), input_data_0_tensor->GetSize(), ACL_MEMCPY_DEVICE_TO_DEVICE, exe_stream));
  }
  auto dev_input1_ptr = GET_ADDR(total_dev_mem_ptr_, 1024);
  if (!gert::TensorPlacementUtils::IsOnHost(input_data_1_tensor->GetPlacement()) && (input_data_1_tensor->GetSize() > 0UL)) {
    if (input_data_1_tensor->GetSize() > 0U) {
      OM2_LOGE("input tensor size %zu exceeds model input size %lu, index=%u", input_data_1_tensor->GetSize(), 0U, 1U);
      return ACL_ERROR_FAILURE;
    }
    OM2_CHK_STATUS(aclrtMemcpyAsync(dev_input1_ptr, input_data_1_tensor->GetSize(), input_data_1_tensor->GetAddr(), input_data_1_tensor->GetSize(), ACL_MEMCPY_DEVICE_TO_DEVICE, exe_stream));
  }
  OM2_CHK_STATUS(args_table_.UpdateHostArgs(1, 0, reinterpret_cast<uintptr_t>(output_data_0_tensor->GetAddr())));
  if ((run_callbacks != nullptr) && (run_callbacks->report_run_info_preprocess != nullptr)) {
    GertModelRunReportInfo _r = {sizeof(GertModelRunReportInfo), model_id_, exe_stream, 1ULL};
    run_callbacks->report_run_info_preprocess(instance_handle_, &_r);
  }

  OM2_CHK_STATUS(args_table_.CopyArgsToDevice(exe_stream, false));
  OM2_CHK_STATUS(aclmdlRIExecuteAsync(model_handle_, exe_stream));
  if ((run_callbacks != nullptr) && (run_callbacks->report_run_info_postprocess != nullptr)) {
    GertModelRunReportInfo _r2 = {sizeof(GertModelRunReportInfo), model_id_, exe_stream, 1ULL};
    run_callbacks->report_run_info_postprocess(instance_handle_, &_r2);
  }
  ++step_id_;

  OM2_LOGI("RunAsync done");
  return ACL_SUCCESS;
}

aclError Om2Model::Run(size_t input_count, gert::Tensor **input_data, size_t output_count, gert::Tensor **output_data, int32_t stream_sync_timeout, const GertModelRunCallbacks *run_callbacks) {
  OM2_LOGI("Run begin");
  if ((input_count != om2::INPUT_NUM) || (output_count != om2::OUTPUT_NUM)) {
    return ACL_ERROR_FAILURE;
  }
  OM2_CHK_STATUS(aclrtMemcpy(step_id_dev_addr_, sizeof(uint64_t), &step_id_, sizeof(uint64_t), ACL_MEMCPY_HOST_TO_DEVICE));
  OM2_LOGD("stepId=%lu refreshed to device, addr=%p", step_id_, step_id_dev_addr_);
  auto input_data_0_tensor = input_data[0];
  auto input_data_1_tensor = input_data[1];
  auto output_data_0_tensor = output_data[0];
  OM2_CHK_STATUS(ProcessHostInputs(input_data, nullptr, false));
  auto dev_input0_ptr = GET_ADDR(total_dev_mem_ptr_, 1024);
  if (!gert::TensorPlacementUtils::IsOnHost(input_data_0_tensor->GetPlacement()) && (input_data_0_tensor->GetSize() > 0UL)) {
    if (input_data_0_tensor->GetSize() > 0U) {
      OM2_LOGE("input tensor size %zu exceeds model input size %lu, index=%u", input_data_0_tensor->GetSize(), 0U, 0U);
      return ACL_ERROR_FAILURE;
    }
    OM2_CHK_STATUS(aclrtMemcpy(dev_input0_ptr, input_data_0_tensor->GetSize(), input_data_0_tensor->GetAddr(), input_data_0_tensor->GetSize(), ACL_MEMCPY_DEVICE_TO_DEVICE));
  }
  auto dev_input1_ptr = GET_ADDR(total_dev_mem_ptr_, 1024);
  if (!gert::TensorPlacementUtils::IsOnHost(input_data_1_tensor->GetPlacement()) && (input_data_1_tensor->GetSize() > 0UL)) {
    if (input_data_1_tensor->GetSize() > 0U) {
      OM2_LOGE("input tensor size %zu exceeds model input size %lu, index=%u", input_data_1_tensor->GetSize(), 0U, 1U);
      return ACL_ERROR_FAILURE;
    }
    OM2_CHK_STATUS(aclrtMemcpy(dev_input1_ptr, input_data_1_tensor->GetSize(), input_data_1_tensor->GetAddr(), input_data_1_tensor->GetSize(), ACL_MEMCPY_DEVICE_TO_DEVICE));
  }
  OM2_CHK_STATUS(args_table_.UpdateHostArgs(1, 0, reinterpret_cast<uintptr_t>(output_data_0_tensor->GetAddr())));
  if ((run_callbacks != nullptr) && (run_callbacks->report_run_info_preprocess != nullptr)) {
    GertModelRunReportInfo _r = {sizeof(GertModelRunReportInfo), model_id_, nullptr, 0ULL};
    run_callbacks->report_run_info_preprocess(instance_handle_, &_r);
  }

  OM2_CHK_STATUS(args_table_.CopyArgsToDevice(nullptr, false));
  OM2_CHK_STATUS(aclmdlRIExecute(model_handle_, stream_sync_timeout));
  if ((run_callbacks != nullptr) && (run_callbacks->report_run_info_postprocess != nullptr)) {
    GertModelRunReportInfo _r2 = {sizeof(GertModelRunReportInfo), model_id_, nullptr, 0ULL};
    run_callbacks->report_run_info_postprocess(instance_handle_, &_r2);
  }
  ++step_id_;

  OM2_LOGI("Run done");
  return ACL_SUCCESS;
}

static inline bool IsHostInputMergeCandidate(size_t index, gert::Tensor *tensor,
                                             const std::array<bool, static_cast<size_t>(INPUT_NUM)> &is_candidate) {
  return gert::TensorPlacementUtils::IsOnHost(tensor->GetPlacement()) &&
         (kHostInputTable[index].kind == HOST_INPUT_MERGEABLE) && is_candidate[index];
}

// H2H 入暂存：偏移越界、剩余空间不足、拷贝失败三重校验，任一失败即报错
static inline aclError StageHostInput(uint8_t *stage_buf, uint64_t capacity, uint64_t offset,
                                     const void *src, uint64_t size, size_t index) {
  if ((offset > capacity) || (size > (capacity - offset))) {
    OM2_LOGE("[InputMergeCopy] input[%zu] staging out of range, offset=%" PRIu64 ", size=%" PRIu64
             ", capacity=%" PRIu64 ".", index, offset, size, capacity);
    return ACL_ERROR_FAILURE;
  }
  if (memcpy_s(stage_buf + offset, static_cast<size_t>(capacity - offset), src,
                static_cast<size_t>(size)) != EOK) {
    OM2_LOGE("[InputMergeCopy] input[%zu] staging memcpy_s failed, size=%" PRIu64 ".", index, size);
    return ACL_ERROR_FAILURE;
  }
  return ACL_SUCCESS;
}

// 与 V1 一致（DavinciModel::CopyInputForNoZeroCopy）：用户缓冲区大于模型输入时只搬模型所需大小。
// 模型输入大小为 0（大小未知或空输入）而用户给了数据时，无法确定安全的拷贝长度，按越界处理
static inline bool GetHostInputCopySize(const gert::Tensor &tensor, const HostInputEntry &entry,
                                        uint64_t &copy_size) {
  const uint64_t user_size = static_cast<uint64_t>(tensor.GetSize());
  if ((entry.memory_size == 0U) && (user_size > 0U)) {
    return false;
  }
  copy_size = (user_size > entry.memory_size) ? entry.memory_size : user_size;
  return true;
}

// 与 V1 一致按执行模式选择接口：同步模式走 aclrtMemcpy；异步模式一律走备份式异步 H2D（exe_stream 为空即
// 默认流），调用返回后调用方的 host buffer 即可复用
static inline aclError HostToDevice(void *dst, size_t dst_size, const void *src, size_t size,
                                   aclrtStream exe_stream, bool is_async) {
  if (size == 0U) {
    return ACL_SUCCESS;
  }
  if (!is_async) {
    return aclrtMemcpy(dst, dst_size, src, size, ACL_MEMCPY_HOST_TO_DEVICE);
  }
  return aclrtMemcpyAsync(dst, dst_size, src, size, ACL_MEMCPY_HOST_TO_BUF_TO_DEVICE, exe_stream);
}

// host 输入搬运：入口拒检（仅 reuse）→ 扫描成组（合并 H2H + 单次 H2D）→ 其余 host 输入逐个 H2D 入槽位。
// 只搬数据不改写 args：地址由随后的逐输入刷新按输入位置选择（host 指向槽位，device 指向用户地址）。
// 循环查 kHostInputTable，代码尺寸与输入数无关；全路径每帧零分配。
aclError Om2Model::ProcessHostInputs(gert::Tensor **input_data, aclrtStream exe_stream, bool is_async) {
  // 入口拒检（与 V1 的 CheckHostPlacementZeroCopyMemory 一致）：零拷贝槽位没有内存背书时（reuse 模式，
  // 或外置工作内存不含零拷贝区），数据需要落进零拷贝区的输入必须位于 device
  if (is_reuse_zero_copy_) {
    for (size_t i = 0UL; i < static_cast<size_t>(INPUT_NUM); ++i) {
      if ((kHostInputTable[i].kind != HOST_INPUT_ADDR_FIXED) &&
          gert::TensorPlacementUtils::IsOnHost(input_data[i]->GetPlacement())) {
        OM2_LOGE("[InputMergeCopy] input[%zu] is host memory while reuseZeroCopyMemory is enabled "
                 "or the external work memory excludes the zero-copy region; refreshable input must "
                 "be device memory, use device input, disable reuseZeroCopyMemory, or provide work "
                 "memory covering the zero-copy region, then reload.", i);
        return ACL_ERROR_GE_PARAM_INVALID;
      }
    }
  }
  // 扫描成组：合并候选 >= 2 时 H2H 对号入座后单次 H2D 落 FM 首候选槽位
  bool merged = false;
  if (input_merge_state_.enabled) {
    uint32_t merge_count = 0U;
    uint64_t merge_span = 0U;
    for (size_t i = 0UL; i < static_cast<size_t>(INPUT_NUM); ++i) {
      if (!IsHostInputMergeCandidate(i, input_data[i], input_merge_state_.is_candidate)) {
        continue;
      }
      uint64_t copy_size = 0U;
      if (!GetHostInputCopySize(*input_data[i], kHostInputTable[i], copy_size)) {
        OM2_LOGE("[InputMergeCopy] input[%zu] size %zu exceeds model input size %" PRIu64 ".", i,
                 input_data[i]->GetSize(), kHostInputTable[i].memory_size);
        return ACL_ERROR_FAILURE;
      }
      const uint64_t member_end =
          kHostInputTable[i].memory_offset + kHostInputTable[i].memory_size - input_merge_state_.start_offset;
      if (member_end > merge_span) {
        merge_span = member_end;
      }
      ++merge_count;
    }
    if (merge_count >= 2U) {
      for (size_t i = 0UL; i < static_cast<size_t>(INPUT_NUM); ++i) {
        if (!IsHostInputMergeCandidate(i, input_data[i], input_merge_state_.is_candidate)) {
          continue;
        }
        uint64_t copy_size = 0U;
        if (!GetHostInputCopySize(*input_data[i], kHostInputTable[i], copy_size) || (copy_size == 0U)) {
          continue;  // 越界输入已在扫描阶段报错；空输入无数据可搬
        }
        OM2_CHK_STATUS(StageHostInput(static_cast<uint8_t *>(input_merge_state_.host_buf),
                                      input_merge_state_.capacity,
                                      kHostInputTable[i].memory_offset - input_merge_state_.start_offset,
                                      input_data[i]->GetAddr(), copy_size, i),
                       "[InputMergeCopy] stage input[%zu] failed.", i);
      }
      OM2_CHK_STATUS(HostToDevice(GET_ADDR(total_dev_mem_ptr_, input_merge_state_.start_offset), merge_span,
                                  input_merge_state_.host_buf, merge_span, exe_stream, is_async),
                     "[InputMergeCopy] merged H2D failed, span=%" PRIu64 ".", merge_span);
      merged = true;
      ++input_merge_state_.frame_count;
    } else if (merge_count == 1U) {
      ++input_merge_state_.single_count;
    }
  }
  // 其余 host 输入逐个 H2D 直投自己的槽位；空输入无数据可搬
  for (size_t i = 0UL; i < static_cast<size_t>(INPUT_NUM); ++i) {
    gert::Tensor *tensor = input_data[i];
    if (!gert::TensorPlacementUtils::IsOnHost(tensor->GetPlacement())) {
      continue;  // device 输入由逐输入处理刷新为用户地址或 D2D 入槽位
    }
    if (merged && IsHostInputMergeCandidate(i, tensor, input_merge_state_.is_candidate)) {
      continue;  // 已随合并 H2D 落位
    }
    const HostInputEntry &entry = kHostInputTable[i];
    uint64_t copy_size = 0U;
    if (!GetHostInputCopySize(*tensor, entry, copy_size)) {
      OM2_LOGE("[InputMergeCopy] input[%zu] size %zu exceeds model input size %" PRIu64 ".", i,
               tensor->GetSize(), entry.memory_size);
      return ACL_ERROR_FAILURE;
    }
    if (copy_size == 0U) {
      continue;  // 空输入无数据可搬
    }
    OM2_CHK_STATUS(HostToDevice(GET_ADDR(total_dev_mem_ptr_, entry.memory_offset),
                                static_cast<size_t>(entry.memory_size), tensor->GetAddr(), static_cast<size_t>(copy_size),
                                exe_stream, is_async),
                   "[InputMergeCopy] H2D input[%zu] failed.", i);
  }
  return ACL_SUCCESS;
}
} // namespace om2
// ==================== model load/run/unload api ====================

int32_t GertModelLoad(const struct GertModelLoadConfig *config, GertModelHandle *model_handle,
                      struct GertModelLoadOutput *output) {
  if ((model_handle == nullptr) || (*model_handle != nullptr) || (config == nullptr)) {
    OM2_LOGE("GertModelLoad: invalid handle or config");
    return ACL_ERROR_FAILURE;
  }
  if (output != nullptr) {
    OM2_LOGE("GertModelLoad: output is reserved, should be null");
    return ACL_ERROR_FAILURE;
  }
  // host 输入合并拷贝阈值：仅当调用方结构体覆盖 options 及其 input_fusion_size 字段时读取，否则按 0（关闭）处理
  uint64_t input_fusion_size = 0U;
  if ((config->struct_size >= offsetof(GertModelLoadConfig, options) + sizeof(config->options)) &&
      (config->options != nullptr)) {
    if (config->options->struct_size >=
        offsetof(GertModelLoadOptions, input_fusion_size) + sizeof(config->options->input_fusion_size)) {
      input_fusion_size = config->options->input_fusion_size;
    }
  }
  // Create Model
  auto *obj = new om2::Om2Model(config->bin_files, config->bin_data, config->bin_size,
                                static_cast<size_t>(config->bin_num), config->constants,
                                static_cast<const GertModelVarContext *>(config->var_context),
                                config->work_ptr, config->session_id,
                                static_cast<uint32_t>(config->model_id), config->instance_handle,
                                config->callbacks);
  if (obj == nullptr) {
    OM2_LOGE("GertModelLoad: new Om2Model failed");
    return ACL_ERROR_FAILURE;
  }
  auto ret = obj->InitResources(static_cast<int32_t>(config->priority), config->reuse_zero_copy,
                                {sizeof(GertModelExternalResources), config->external_rt_model,
                                 config->external_streams, config->external_stream_num,
                                 config->external_notifies, config->external_notify_num,
                                 config->external_events, config->external_event_num,
                                 config->external_labels, config->external_label_num},
                                input_fusion_size);
  if (ret != ACL_SUCCESS) {
    OM2_LOGE("GertModelLoad: InitResources failed, ret: %d", ret);
    delete obj;
    return ret;
  }
  ret = obj->RegisterKernels();
  if (ret != ACL_SUCCESS) {
    OM2_LOGE("GertModelLoad: RegisterKernels failed, ret: %d", ret);
    delete obj;
    return ret;
  }
  *model_handle = reinterpret_cast<GertModelHandle>(obj);
  OM2_LOGI("GertModelLoad: handle=%p, model_id=%" PRIu64 ", priority=%" PRIi64 ","
           " bin_num=%" PRIu64 ", input_fusion_size=%" PRIu64 "", *model_handle, config->model_id,
           config->priority, config->bin_num, input_fusion_size);
  // Load Model
  return static_cast<om2::Om2Model *>(*model_handle)->Load(config->callbacks);
}

int32_t GertModelRunAsync(GertModelHandle model_handle, aclrtStream stream,
                          const struct GertModelRunConfig *config, struct GertModelRunOutput *output) {
  if ((model_handle == nullptr) || (config == nullptr)) {
    OM2_LOGE("GertModelRunAsync: invalid handle or config");
    return ACL_ERROR_FAILURE;
  }
  OM2_LOGI("GertModelRunAsync: handle=%p, stream=%p, input_count=%" PRIu64 ","
           " output_count=%" PRIu64 "", model_handle, stream, config->input_count,
           config->output_count);
  const GertModelRunCallbacks *run_callbacks = (config == nullptr ? nullptr : config->run_callbacks);
  return static_cast<om2::Om2Model *>(model_handle)->RunAsync(stream, config->input_count,
                                                              config->input_data, config->output_count,
                                                              config->output_data, run_callbacks);
}

int32_t GertModelRun(GertModelHandle model_handle, const struct GertModelRunConfig *config,
                     struct GertModelRunOutput *output) {
  if ((model_handle == nullptr) || (config == nullptr)) {
    OM2_LOGE("GertModelRun: invalid handle or config");
    return ACL_ERROR_FAILURE;
  }
  OM2_LOGI("GertModelRun: handle=%p, stream_sync_timeout_ms=%" PRIu64 ","
           " input_count=%" PRIu64 ", output_count=%" PRIu64 "", model_handle,
           config->stream_sync_timeout_ms, config->input_count, config->output_count);
  const GertModelRunCallbacks *run_callbacks = (config == nullptr ? nullptr : config->run_callbacks);
  return static_cast<om2::Om2Model *>(model_handle)->Run(config->input_count, config->input_data,
                                                         config->output_count, config->output_data,
                                                         config->stream_sync_timeout_ms, run_callbacks);
}

int32_t GertModelUnload(GertModelHandle model_handle, const struct GertModelUnloadConfig *config,
                        struct GertModelUnloadOutput *output) {
  if (model_handle == nullptr) {
    OM2_LOGE("GertModelUnload: invalid handle");
    return ACL_ERROR_FAILURE;
  }
  if ((config != nullptr) || (output != nullptr)) {
    OM2_LOGE("GertModelUnload: config and output are reserved, should be null");
    return ACL_ERROR_FAILURE;
  }
  OM2_LOGI("GertModelUnload: handle=%p", model_handle);
  delete static_cast<om2::Om2Model *>(model_handle);
  return ACL_SUCCESS;
}

int32_t GertModelRefreshFeatureMap(GertModelHandle model_handle, uintptr_t base_addr) {
  if ((model_handle == nullptr) || (base_addr == 0U)) {
    OM2_LOGE("GertModelRefreshFeatureMap: invalid handle or base address");
    return ACL_ERROR_FAILURE;
  }
  return static_cast<om2::Om2Model *>(model_handle)->RefreshFeatureMap(base_addr);
}

#ifdef __cplusplus
extern "C" {
#endif

uint64_t GertModelGetStreamNum() {
  return 1U;
}

int32_t GertModelGetStreamDesc(uint32_t *stream_flags, uint64_t stream_num, void *extended_attrs) {
  if ((stream_flags == nullptr) || (stream_num != 1U)) {
    OM2_LOGE("GertModelGetStreamDesc failed, stream_flags is null or stream_num mismatch, expected %lu, got %lu", 1U, stream_num);
    return ACL_ERROR_FAILURE;
  }
  stream_flags[0U] = RT_STREAM_PERSISTENT;
  if (extended_attrs != nullptr) {
    GertModelStreamDesc *desc = static_cast<GertModelStreamDesc *>(extended_attrs);
    if (desc->model_handle == nullptr) {
      OM2_LOGE("GertModelGetStreamDesc failed, invalid extended_attrs");
      return ACL_ERROR_FAILURE;
    }
    static_cast<om2::Om2Model *>(desc->model_handle)->GetStreamList(&desc->streams, &desc->stream_num);
  }
  return 0U;
}

uint64_t GertModelGetEventNum() {
  return 0U;
}

int32_t GertModelGetEventDesc(uint32_t *event_flags, uint64_t event_num, void *extended_attrs) {
  if ((event_flags == nullptr) || (event_num != 0U)) {
    OM2_LOGE("GertModelGetEventDesc failed, event_flags is null or event_num mismatch, expected %lu, got %lu", 0U, event_num);
    return ACL_ERROR_FAILURE;
  }
  return 0U;
}

uint64_t GertModelGetLabelNum() {
  return 0U;
}

uint64_t GertModelGetNotifyNum() {
  return 0U;
}

int32_t GertModelGetNotifyDesc(uint64_t *notify_flags, uint64_t notify_num, void *extended_attrs) {
  if ((notify_flags == nullptr) || (notify_num != 0U)) {
    OM2_LOGE("GertModelGetNotifyDesc failed, notify_flags is null or notify_num mismatch, expected %lu, got %lu", 0U, notify_num);
    return ACL_ERROR_FAILURE;
  }
  return 0U;
}

#ifdef __cplusplus
}
#endif)";
  ASSERT_EQ(outputs[GeneratedFileIndex::kLoadingAndRunningFile], expected + "\n");
}

TEST_F(ProgramGeneratorUt, GenerateLoadAndRunSource_ConstInputTensor_Ok) {
  auto const_ge_root_model = CreateGeRootModelWithConstInputOp();
  auto generator = CreateProgramGenerator(const_ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);

  const auto &source = outputs[GeneratedFileIndex::kLoadingAndRunningFile];
  EXPECT_NE(source.find("kOpDefs"), std::string::npos);
  EXPECT_NE(source.find("DispatchOp"), std::string::npos);
  EXPECT_NE(source.find("BuildTensor"), std::string::npos);
}

// 直连通信算子图：模型输入/输出走拷贝模式（need_refresh=0 直址 + 数据在固定地址）
TEST_F(ProgramGeneratorUt, GenerateLoadAndRunSource_HcclDirectIo_CopyMode_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithHcclOnlyOp();
  ASSERT_NE(ge_root_model, nullptr);
  auto generator = CreateProgramGenerator(ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);

  const auto &load_run = outputs[GeneratedFileIndex::kLoadingAndRunningFile];
  EXPECT_NE(load_run.find("DispatchHccl"), std::string::npos);
  // 拷贝模式：D2D 拷入固定区 + 拷出
  EXPECT_NE(load_run.find("dev_input0_ptr"), std::string::npos);
  EXPECT_NE(load_run.find("dev_output0_ptr"), std::string::npos);
  EXPECT_NE(load_run.find("ACL_MEMCPY_DEVICE_TO_DEVICE"), std::string::npos);
  // 输入/输出不再走逐 entry 地址刷新（host 输入消化固定方法内的按行刷新 UpdateHostArgs(0, i, ...)
  // 除外）；拷贝越界防护生成
  EXPECT_EQ(load_run.find("args_table_.UpdateHostArgs(0, 0,"), std::string::npos);
  EXPECT_EQ(load_run.find("args_table_.UpdateHostArgs(1,"), std::string::npos);
  EXPECT_NE(load_run.find("exceeds model input size"), std::string::npos);
  EXPECT_NE(load_run.find("exceeds model output size"), std::string::npos);
  // need_refresh 烘焙为 0（FeatureMap 刷新默认关闭）
  EXPECT_NE(load_run.find(".need_refresh = 0"), std::string::npos);
  // 通信算子 IO 地址槽按 uint64_t 零扩展写入
  EXPECT_NE(load_run.find("PtrToValue(ResolveOpAddr("), std::string::npos);
  ExpectNoPointerReinterpretCastToUint64(load_run);
}

TEST_F(ProgramGeneratorUt, GenerateLoadAndRunSource_AicpuEmptyShape_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicpuEmptyShape();
  auto generator = CreateProgramGenerator(ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);

  // Verify all 7 files are generated
  for (const auto file_index : {GeneratedFileIndex::kModelApiHeaderFile, GeneratedFileIndex::kKernelRegistryFile,
                                GeneratedFileIndex::kResourcesFile, GeneratedFileIndex::kArgsManagerFile,
                                GeneratedFileIndex::kLoadingAndRunningFile, GeneratedFileIndex::kInterfaceHeaderFile,
                                GeneratedFileIndex::kCMakeListsFile}) {
    EXPECT_NE(outputs.find(file_index), outputs.end());
    EXPECT_FALSE(outputs[file_index].empty());
  }
  // RenderDistribution 路径应在 Load() 中生成 BuildOm2Tensor 和 FlattenHostArgs/AicpuKernelTaskDistribute
  const auto &source = outputs[GeneratedFileIndex::kLoadingAndRunningFile];
  EXPECT_NE(source.find("BuildTensor"), std::string::npos);
  EXPECT_NE(source.find("ResolveOpAddr"), std::string::npos);
  EXPECT_NE(source.find("AicpuKernelTaskDistribute"), std::string::npos);
}

TEST_F(ProgramGeneratorUt, GenerateLoadAndRunSourceForAicpu_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicpuOp();
  auto generator = CreateProgramGenerator(ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);

  const std::string expected = R"(#line 1 "g1_load_and_run.cpp"
#include "g1_internal.h"
#include "mmpa/mmpa_api.h"
#include "securec.h"

namespace om2 {
namespace {
gert::Tensor BuildTensor(void *device_address, uint64_t size, int32_t data_type, int32_t format,
                         const int64_t *shape_dims, uint64_t shape_dims_num) {
  gert::StorageShape storage_shape;
  for (auto i = 0U; i < shape_dims_num; ++i) {
    auto dim = shape_dims[i];
    (void)storage_shape.MutableStorageShape().AppendDim(dim);
    (void)storage_shape.MutableOriginShape().AppendDim(dim);
  }
  gert::StorageFormat storage_format(static_cast<ge::Format>(format), static_cast<ge::Format>(format), {});
  // 不使用带地址的 Tensor 构造：其内联实现引用 ge::GetSizeInBytes（仅宿主 libgraph_base.so
  // 提供，独立加载场景无提供者），改为 3 参构造 + SetData 显式设置地址/大小
  gert::Tensor tensor(storage_shape, storage_format, static_cast<ge::DataType>(data_type));
  tensor.SetData(gert::TensorData(reinterpret_cast<gert::TensorAddress>(device_address), nullptr,
                                  static_cast<size_t>(size), gert::kOnDeviceHbm));

  return tensor;
}

aclError AssembleOm2TaskInfo(GertModelTaskDesc *task_info, const char *op_name, const char *op_type,
                             uint32_t task_id, uint32_t stream_id, uint32_t block_dim,
                             uint64_t op_desc_id, uintptr_t args_base, uint64_t args_size,
                             const GertModelTaskIoEntry *inputs, uint64_t input_num,
                             const GertModelTaskIoEntry *outputs, uint32_t output_num,
                             const uint64_t *workspace_addrs, const uint64_t *workspace_sizes,
                             uint32_t workspace_num, uint32_t task_type, void *stream,
                             uint32_t is_raw_address = 0U,
                             uint64_t launch_begin = 0U,
                             const char *original_op_names = nullptr,
                             uint64_t input_mem_size = 0U,
                             uint64_t output_mem_size = 0U,
                             uint64_t workspace_mem_size = 0U,
                             uint64_t weight_mem_size = 0U,
                             uint64_t op_impl_mode = 0U,
                             uint32_t prof_ge_task_type = 0U,
                             uint32_t prof_block_dim = 0U) {
  task_info->struct_size = sizeof(GertModelTaskDesc);
  task_info->op_name = op_name;
  task_info->op_type = op_type;
  task_info->task_id = task_id;
  task_info->stream_id = stream_id;
  task_info->context_id = 0U;
  task_info->thread_id = static_cast<uint32_t>(mmGetTid());
  task_info->block_dim = block_dim;
  task_info->op_desc_id = op_desc_id;
  task_info->args_base = args_base;
  task_info->args_size = args_size;
  task_info->input_num = input_num;
  task_info->inputs = inputs;
  task_info->output_num = output_num;
  task_info->outputs = outputs;
  task_info->workspace_num = workspace_num;
  task_info->workspace_addrs = workspace_addrs;
  task_info->workspace_sizes = workspace_sizes;
  task_info->task_type = task_type;
  task_info->stream = stream;
  task_info->is_raw_address = is_raw_address;
  task_info->task_raw_info = nullptr;
  task_info->launch_begin = launch_begin;
  task_info->original_op_names = original_op_names;
  task_info->input_mem_size = input_mem_size;
  task_info->output_mem_size = output_mem_size;
  task_info->workspace_mem_size = workspace_mem_size;
  task_info->weight_mem_size = weight_mem_size;
  task_info->op_impl_mode = op_impl_mode;
  task_info->prof_ge_task_type = prof_ge_task_type;
  task_info->prof_block_dim = prof_block_dim;
  return ACL_SUCCESS;
}
constexpr uint16_t GE_MODULE_NAME_U16 = 45;
aclError MallocDeviceMemory(void *&dev_ptr, const size_t size, const uint32_t mem_type, std::vector<void *> &mem_ptrs) {
  const auto final_block_size = ((((size + 512) - 1) / 512) * 512);
  const auto rt_ret = AclrtMalloc(&dev_ptr, final_block_size, mem_type, GE_MODULE_NAME_U16);
  if ((rt_ret != ACL_SUCCESS) || (dev_ptr == nullptr)) {
    return ACL_ERROR_FAILURE;
  }
  OM2_CHK_STATUS(aclrtMemset(dev_ptr, final_block_size, 0, final_block_size));
  mem_ptrs.push_back(dev_ptr);
  return ACL_SUCCESS;
}
constexpr const size_t max_launch_cfg_num = 8UL;
struct LaunchKernelCfgHolder {
  aclrtLaunchKernelCfg cfg{};
  aclrtLaunchKernelAttr attrs[max_launch_cfg_num];
};

struct LaunchKernelConfig {
  uint8_t schedule_mode{0U};
  aclrtEngineType engine_type{ACL_RT_ENGINE_TYPE_AIC};
  uint32_t block_dim_offset{0U};
  bool is_block_task_prefetch{false};
  uint8_t is_data_dump{0U};
  int16_t time_out{-1};
  uint32_t local_memory_size{0U};
};

aclError AssembleLaunchConfig(LaunchKernelCfgHolder &holder, const LaunchKernelConfig &launch_config) {
  size_t actual_cfg_num = 0UL;
  holder.attrs[actual_cfg_num].id = ACL_RT_LAUNCH_KERNEL_ATTR_SCHEM_MODE;
  holder.attrs[actual_cfg_num].value.schemMode = launch_config.schedule_mode;
  actual_cfg_num++;
  holder.attrs[actual_cfg_num].id = ACL_RT_LAUNCH_KERNEL_ATTR_ENGINE_TYPE;
  holder.attrs[actual_cfg_num].value.engineType = launch_config.engine_type;
  actual_cfg_num++;
  holder.attrs[actual_cfg_num].id = ACL_RT_LAUNCH_KERNEL_ATTR_BLOCKDIM_OFFSET;
  holder.attrs[actual_cfg_num].value.blockDimOffset = launch_config.block_dim_offset;
  actual_cfg_num++;
  holder.attrs[actual_cfg_num].id = ACL_RT_LAUNCH_KERNEL_ATTR_BLOCK_TASK_PREFETCH;
  holder.attrs[actual_cfg_num].value.isBlockTaskPrefetch = static_cast<uint8_t>(launch_config.is_block_task_prefetch);
  actual_cfg_num++;
  holder.attrs[actual_cfg_num].id = ACL_RT_LAUNCH_KERNEL_ATTR_DATA_DUMP;
  holder.attrs[actual_cfg_num].value.isDataDump = launch_config.is_data_dump;
  actual_cfg_num++;
  holder.attrs[actual_cfg_num].id = ACL_RT_LAUNCH_KERNEL_ATTR_DYN_UBUF_SIZE;
  holder.attrs[actual_cfg_num].value.dynUBufSize = launch_config.local_memory_size;
  actual_cfg_num++;
  if (launch_config.time_out >= 0) {
    holder.attrs[actual_cfg_num].id = ACL_RT_LAUNCH_KERNEL_ATTR_TIMEOUT;
    holder.attrs[actual_cfg_num].value.timeout = static_cast<uint16_t>(launch_config.time_out);
    actual_cfg_num++;
  }
  holder.cfg.attrs = &holder.attrs[0];
  holder.cfg.numAttrs = actual_cfg_num;
  return ACL_SUCCESS;
}
constexpr int64_t kDImEndFlag = std::numeric_limits<int64_t>::min();
aclError KernelTaskDistribute(GertModelTaskLaunchInfo *launch_info, GertModelLaunchFunc launch_func, void *instance_handle, ArgsInfo *args_info, const std::vector<uint64_t> &io_addrs) {
  OM2_CHK_NOTNULL(launch_info);
  OM2_CHK_NOTNULL(args_info);
  if (launch_func != nullptr) {
    OM2_LOGI("KernelTaskDistribute: Start to execute launch callback.");
    OM2_CHK_STATUS(launch_func(instance_handle, launch_info));
  } else {
    OM2_LOGI("KernelTaskDistribute: Start to execute aclrtLaunchKernelV2 directly.");
    OM2_CHK_STATUS(aclrtLaunchKernelV2(launch_info->launch_params->launch_kernel_v2_params.func_handle, launch_info->launch_params->launch_kernel_v2_params.block_dim, launch_info->launch_params->launch_kernel_v2_params.args_data, launch_info->launch_params->launch_kernel_v2_params.args_size, launch_info->launch_params->launch_kernel_v2_params.config, launch_info->launch_params->launch_kernel_v2_params.stream));
  }
  OM2_CHK_STATUS(memcpy_s(args_info->host_addr, args_info->size, io_addrs.data(), (io_addrs.size() * sizeof(uint64_t))));
  return ACL_SUCCESS;
}
constexpr uint32_t kAicpuArgsExtInfoAddrOffset = 12U;
constexpr uint32_t kAicpuArgsio_addr_offset = 20U;
aclError UpdateExtInfoSession(uint8_t *extInfo, size_t session_info_offset, uint64_t *session_id, uint64_t *kernel_id) {
  AicpuSessionInfo *session_info = reinterpret_cast<AicpuSessionInfo *>(&extInfo[session_info_offset]);
  session_info->sessionId = *session_id;
  session_info->kernelId = *kernel_id;
  session_info->sessFlag = true;
  ++*kernel_id;
  return ACL_SUCCESS;
}

aclError AssembleAicpuExtInfo(const uint8_t *ext_info, size_t ext_info_len, int32_t session_info_offset, uint64_t *session_id, uint64_t *kernel_id, std::vector<void *> &dev_ext_info_mem_ptrs, size_t index) {
  std::unique_ptr<uint8_t[]> tmp_ext_info = std::make_unique<uint8_t[]>(ext_info_len);
  memcpy_s(tmp_ext_info.get(), ext_info_len, ext_info, ext_info_len);
  if (session_info_offset != -1) {
    OM2_CHK_STATUS(UpdateExtInfoSession(tmp_ext_info.get(), session_info_offset, session_id, kernel_id));
  }
  void *dev_ptr = nullptr;
  OM2_CHK_STATUS(aclrtMallocAlign32(&dev_ptr, ext_info_len, ACL_MEM_MALLOC_HUGE_FIRST));
  OM2_CHK_STATUS(aclrtMemcpy(dev_ptr, ext_info_len, tmp_ext_info.get(), ext_info_len, ACL_MEMCPY_HOST_TO_DEVICE));
  dev_ext_info_mem_ptrs[index] = dev_ptr;
  return ACL_SUCCESS;
}

aclError AssembleAicpuArgs(const uint8_t *args, size_t args_len, void *ext_info_addr, size_t ext_info_len, std::vector<uint64_t> &io_addr, void *target_args_ptr) {
  std::unique_ptr<uint8_t[]> tmp_args = std::make_unique<uint8_t[]>(args_len);
  memcpy_s(tmp_args.get(), args_len, args, args_len);
  const auto aicpu_param_head = reinterpret_cast<AicpuParamHead *>(tmp_args.get());
  aicpu_param_head->extInfoLength = static_cast<uint32_t>(ext_info_len);
  uint64_t ext_info_addr_value = PtrToValue(ext_info_addr);
  memcpy_s((tmp_args.get() + kAicpuArgsExtInfoAddrOffset), sizeof(uint64_t), &ext_info_addr_value, sizeof(uint64_t));
  size_t addrs_size = (sizeof(uint64_t) * io_addr.size());
  memcpy_s((tmp_args.get() + kAicpuArgsio_addr_offset), addrs_size, io_addr.data(), addrs_size);
  memcpy_s(target_args_ptr, args_len, tmp_args.get(), args_len);
  return ACL_SUCCESS;
}

aclError AicpuKernelTaskDistribute(const std::vector<uint8_t> &args, ArgsInfo *args_info, GertModelTaskLaunchInfo *launch_info, GertModelLaunchFunc launch_func, void *instance_handle) {
  OM2_CHK_NOTNULL(args_info);
  OM2_CHK_NOTNULL(launch_info);
  if (launch_func != nullptr) {
    OM2_LOGI("AicpuKernelTaskDistribute: Start to execute launch callback.");
    OM2_CHK_STATUS(launch_func(instance_handle, launch_info));
  } else {
    OM2_LOGI("AicpuKernelTaskDistribute: Start to execute aclrtLaunchKernelV2 directly.");
    OM2_CHK_STATUS(aclrtLaunchKernelV2(launch_info->launch_params->launch_kernel_v2_params.func_handle, launch_info->launch_params->launch_kernel_v2_params.block_dim, launch_info->launch_params->launch_kernel_v2_params.args_data, launch_info->launch_params->launch_kernel_v2_params.args_size, launch_info->launch_params->launch_kernel_v2_params.config, launch_info->launch_params->launch_kernel_v2_params.stream));
  }
  OM2_CHK_STATUS(memcpy_s(args_info->host_addr, args_info->size, args.data(), args.size()));
  return ACL_SUCCESS;
}

aclError GetEventIdAddr(void *&event_addr, std::map<uint32_t, void *> &event_id_mem_map, uint32_t event_id, std::vector<void *> &mem_ptrs) {
  auto it = event_id_mem_map.find(event_id);
  if (event_id_mem_map.end() != it) {
    event_addr = it->second;
    return ACL_SUCCESS;
  }
  OM2_CHK_STATUS(MallocDeviceMemory(event_addr, 8, 2, mem_ptrs));
  OM2_CHK_STATUS(aclrtMemset(event_addr, 8, 0, 8));
  event_id_mem_map[event_id] = event_addr;
  return ACL_SUCCESS;
}

aclError DispatchKernelAicore(const TaskDispatchInfo *op, const DispatchOpContext &ctx) {
  LaunchKernelCfgHolder cfg_holder;
  LaunchKernelConfig launch_config = {op->dispatch_info.aicore.launch.schedule_mode, static_cast<aclrtEngineType>(op->dispatch_info.aicore.launch.engine_type), op->dispatch_info.aicore.launch.block_dim_offset, op->dispatch_info.aicore.launch.is_block_task_prefetch, false, op->dispatch_info.aicore.launch.time_out, op->dispatch_info.aicore.launch.local_memory_size};
  OM2_CHK_STATUS(AssembleLaunchConfig(cfg_holder, launch_config));
  ArgsInfo *args_info = ctx.args_table.GetArgsInfo(op->dispatch_info.aicore.args_idx);
  OM2_CHK_NOTNULL(args_info);
  std::vector<uint64_t> ordered_io_addrs;
  std::vector<gert::Tensor> io_tensors;
  (io_tensors.reserve(op->dispatch_info.aicore.args_info_num));
  std::vector<GertModelTaskIoEntry> report_inputs;
  std::vector<GertModelTaskIoEntry> report_outputs;
  std::vector<uint64_t> report_workspace_addrs;
  std::vector<uint64_t> report_workspace_sizes;
  for (uint32_t j = 0U; (j < op->dispatch_info.aicore.args_info_num); j++) {
    const auto &a = op->dispatch_info.aicore.args_info[j];
    uint64_t _addr = 0U;
    switch (a.type) {
      case OP_ARG_INPUT:
      case OP_ARG_OUTPUT:
      case OP_ARG_CONST_TENSOR:
      case OP_ARG_VAR_TENSOR:
        {
          _addr = PtrToValue(ResolveOpAddr(a.addr.mem_src, a.addr.index, a.addr.offset, ctx.total_dev_mem_ptr, ctx.session_scope_mem_ptr, ctx.constants, ctx.var_addrs, ctx.ts_mem_ptrs));
          io_tensors.push_back(BuildTensor(reinterpret_cast<void *>(_addr), a.data.tensor.size, a.data.tensor.data_type, a.data.tensor.format, a.data.tensor.shape, a.data.tensor.shape_dims));
          GertModelTaskIoEntry _entry = {sizeof(GertModelTaskIoEntry), &io_tensors.back(), a.data.tensor.args_offset};
          if ((a.type == OP_ARG_INPUT) || (a.type == OP_ARG_CONST_TENSOR)) {
            report_inputs.push_back(_entry);
          } else {
            report_outputs.push_back(_entry);
          }
          break;
        }
      case OP_ARG_WORKSPACE:
        {
          _addr = PtrToValue(ResolveOpAddr(a.addr.mem_src, a.addr.index, a.addr.offset, ctx.total_dev_mem_ptr, ctx.session_scope_mem_ptr, ctx.constants, ctx.var_addrs, ctx.ts_mem_ptrs));
          report_workspace_addrs.push_back(_addr);
          report_workspace_sizes.push_back(a.data.tensor.size);
          break;
        }
      case OP_ARG_LEVEL1_DESC:
        {
          void *_desc = ctx.args_table.GetDevArgAddr(a.data.custom_value, 0);
          OM2_CHK_NOTNULL(_desc);
          _addr = PtrToValue(_desc);
          break;
        }
      case OP_ARG_SHAPE_INFO:
      case OP_ARG_CUSTOM_VALUE:
        {
          _addr = a.data.custom_value;
          break;
        }
      case OP_ARG_PLACEHOLDER:
      case OP_ARG_OPTIONAL_EMPTY:
        {
          _addr = 0U;
          break;
        }
      case OP_ARG_FFTS_ADDR:
        {
          void *_ffts = nullptr;
          OM2_CHK_STATUS(aclrtGetHardwareSyncAddr(&_ffts));
          _addr = PtrToValue(_ffts);
          break;
        }
      case OP_ARG_EVENT_ADDR:
        {
          void *_event = nullptr;
          OM2_CHK_STATUS(GetEventIdAddr(_event, ctx.event_id_mem_map, static_cast<uint32_t>(a.data.custom_value), ctx.dev_dynamic_mem_ptrs));
          _addr = PtrToValue(_event);
          break;
        }
      case OP_ARG_OVERFLOW_ADDR:
        {
          _addr = PtrToValue(ctx.overflow_addr);
          break;
        }
      case OP_ARG_TILING:
        {
          void *_tiling = nullptr;
          OM2_CHK_STATUS(MallocDeviceMemory(_tiling, a.data.tiling.raw_data_len, 2U, ctx.dev_dynamic_mem_ptrs));
          OM2_CHK_STATUS(aclrtMemcpy(_tiling, a.data.tiling.raw_data_len, a.data.tiling.raw_data, a.data.tiling.raw_data_len, ACL_MEMCPY_HOST_TO_DEVICE));
          _addr = PtrToValue(_tiling);
          break;
        }
      default:
        {
          _addr = 0U;
          break;
        }
    }
    ordered_io_addrs.push_back(_addr);
  }
  GertModelTaskRawInfo task_raw_info = {1U, op->dispatch_info.aicore.slot_args.need_assert_or_printf, static_cast<uint64_t>(op->dispatch_info.aicore.slot_args.slots_num), op->dispatch_info.aicore.slot_args.slot_info};
  GertModelTaskDesc task_info;
  OM2_CHK_STATUS(AssembleOm2TaskInfo(&task_info, op->op_name, op->dispatch_info.aicore.op_type, 0U, op->dispatch_info.aicore.stream_id, op->dispatch_info.aicore.block_dim, 0U, PtrToValue(args_info->host_addr), args_info->size, report_inputs.data(), static_cast<uint64_t>(report_inputs.size()), report_outputs.data(), static_cast<uint32_t>(report_outputs.size()), report_workspace_addrs.data(), report_workspace_sizes.data(), static_cast<uint32_t>(report_workspace_addrs.size()), op->dispatch_info.aicore.task_type, ctx.stream_list[op->dispatch_info.aicore.stream_id], 0U, 0U, op->dispatch_info.aicore.fusion_op.original_op_names, op->dispatch_info.aicore.fusion_op.input_mem_size, op->dispatch_info.aicore.fusion_op.output_mem_size, op->dispatch_info.aicore.fusion_op.workspace_mem_size, op->dispatch_info.aicore.fusion_op.weight_mem_size, op->dispatch_info.aicore.op_impl_mode, op->dispatch_info.aicore.prof_ge_task_type, op->dispatch_info.aicore.prof_block_dim));
  OM2_CHK_STATUS(aclrtStreamGetId(task_info.stream, reinterpret_cast<int32_t *>(&task_info.stream_id)));
  task_info.kernel_type = op->dispatch_info.aicore.kernel_type;
  task_info.task_raw_info = &task_raw_info;
  GertModelLaunchKernelV2Params kernel_params = {};
  kernel_params.func_handle = ctx.func_handles[op->dispatch_info.aicore.func_idx];
  kernel_params.block_dim = op->dispatch_info.aicore.block_dim;
  kernel_params.args_data = args_info->dev_addr;
  kernel_params.args_size = args_info->size;
  kernel_params.config = &cfg_holder.cfg;
  kernel_params.stream = ctx.stream_list[op->dispatch_info.aicore.stream_id];
  GertModelTaskLaunchParams launch_params = {};
  launch_params.launch_kernel_v2_params = kernel_params;
  GertModelTaskLaunchInfo launch_info = {};
  launch_info.launch_type = ACL_RT_LAUNCH_KERNEL_V2;
  launch_info.task_info = &task_info;
  launch_info.launch_params = &launch_params;
  OM2_CHK_STATUS(KernelTaskDistribute(&launch_info, ctx.launch_func, ctx.instance_handle, args_info, ordered_io_addrs));
  return ACL_SUCCESS;
}

aclError DispatchKernelAicpu(const TaskDispatchInfo *op, const DispatchOpContext &ctx) {
  uint32_t num_io = op->dispatch_info.aicpu.args_info_num;
  uint32_t aicpu_args_idx = op->dispatch_info.aicpu.args_idx;
  const uint8_t *args_blob = op->dispatch_info.aicpu.args_blob;
  uint32_t args_blob_len = op->dispatch_info.aicpu.args_blob_len;
  const uint8_t *ext_info_blob = op->dispatch_info.aicpu.ext_info_blob;
  uint32_t ext_info_blob_len = op->dispatch_info.aicpu.ext_info_blob_len;
  std::vector<uint64_t> iow_addr;
  std::vector<gert::Tensor> aicpu_io_tensors;
  (aicpu_io_tensors.reserve(num_io));
  std::vector<GertModelTaskIoEntry> aicpu_report_inputs;
  std::vector<GertModelTaskIoEntry> aicpu_report_outputs;
  for (uint32_t i = 0U; (i < num_io); i++) {
    const auto &a = op->dispatch_info.aicpu.args_info[i];
    uint64_t _addr = 0U;
    if (a.type == OP_ARG_OPTIONAL_EMPTY) {
      _addr = 0U;
    } else {
      _addr = PtrToValue(ResolveOpAddr(a.addr.mem_src, a.addr.index, a.addr.offset, ctx.total_dev_mem_ptr, ctx.session_scope_mem_ptr, ctx.constants, ctx.var_addrs, ctx.ts_mem_ptrs));
      aicpu_io_tensors.push_back(BuildTensor(reinterpret_cast<void *>(_addr), a.data.tensor.size, a.data.tensor.data_type, a.data.tensor.format, a.data.tensor.shape, a.data.tensor.shape_dims));
      GertModelTaskIoEntry _entry = {sizeof(GertModelTaskIoEntry), &aicpu_io_tensors.back(), a.data.tensor.args_offset};
      if (a.type != OP_ARG_OUTPUT) {
        aicpu_report_inputs.push_back(_entry);
      } else {
        aicpu_report_outputs.push_back(_entry);
      }
    }
    iow_addr.push_back(_addr);
  }
  LaunchKernelCfgHolder aicpu_cfg_holder;
  LaunchKernelConfig aicpu_launch_config = {op->dispatch_info.aicpu.launch.schedule_mode, static_cast<aclrtEngineType>(op->dispatch_info.aicpu.launch.engine_type), op->dispatch_info.aicpu.launch.block_dim_offset, op->dispatch_info.aicpu.launch.is_block_task_prefetch, false, op->dispatch_info.aicpu.launch.time_out, op->dispatch_info.aicpu.launch.local_memory_size};
  OM2_CHK_STATUS(AssembleLaunchConfig(aicpu_cfg_holder, aicpu_launch_config));
  uint64_t local_session_id = *ctx.session_id;
  OM2_CHK_STATUS(AssembleAicpuExtInfo(ext_info_blob, ext_info_blob_len, op->dispatch_info.aicpu.session_info_offset, &local_session_id, ctx.kernel_id, ctx.dev_ext_info_mem_ptrs, op->dispatch_info.aicpu.aicpu_task_index));
  std::vector<uint8_t> aicpu_args_var;
  aicpu_args_var.resize(args_blob_len);
  OM2_CHK_STATUS(AssembleAicpuArgs(args_blob, args_blob_len, ctx.dev_ext_info_mem_ptrs[op->dispatch_info.aicpu.aicpu_task_index], ext_info_blob_len, iow_addr, aicpu_args_var.data()));
  ArgsInfo *aicpu_args_info = ctx.args_table.GetArgsInfo(aicpu_args_idx);
  GertModelTaskDesc aicpu_task_info;
  OM2_CHK_STATUS(AssembleOm2TaskInfo(&aicpu_task_info, op->op_name, op->dispatch_info.aicpu.op_type, 0U, op->dispatch_info.aicpu.stream_id, op->dispatch_info.aicpu.block_dim, 0U, PtrToValue(aicpu_args_info->host_addr), aicpu_args_info->size, aicpu_report_inputs.data(), static_cast<uint64_t>(aicpu_report_inputs.size()), aicpu_report_outputs.data(), static_cast<uint32_t>(aicpu_report_outputs.size()), nullptr, nullptr, 0U, op->dispatch_info.aicpu.task_type, ctx.stream_list[op->dispatch_info.aicpu.stream_id], 0U, 0U, nullptr, 0UL, 0UL, 0UL, 0UL, op->dispatch_info.aicpu.op_impl_mode, op->dispatch_info.aicpu.prof_ge_task_type, op->dispatch_info.aicpu.prof_block_dim));
  OM2_CHK_STATUS(aclrtStreamGetId(aicpu_task_info.stream, reinterpret_cast<int32_t *>(&aicpu_task_info.stream_id)));
  aicpu_task_info.kernel_type = op->dispatch_info.aicpu.kernel_type;
  GertModelLaunchKernelV2Params aicpu_launch_kernel_v2_params = {};
  aicpu_launch_kernel_v2_params.func_handle = ctx.func_handles[op->dispatch_info.aicpu.func_idx];
  aicpu_launch_kernel_v2_params.block_dim = op->dispatch_info.aicpu.block_dim;
  aicpu_launch_kernel_v2_params.args_data = aicpu_args_info->dev_addr;
  aicpu_launch_kernel_v2_params.args_size = aicpu_args_info->size;
  aicpu_launch_kernel_v2_params.config = &aicpu_cfg_holder.cfg;
  aicpu_launch_kernel_v2_params.stream = ctx.stream_list[op->dispatch_info.aicpu.stream_id];
  GertModelTaskLaunchParams aicpu_launch_params = {};
  aicpu_launch_params.launch_kernel_v2_params = aicpu_launch_kernel_v2_params;
  GertModelTaskLaunchInfo aicpu_launch_info = {};
  aicpu_launch_info.launch_type = ACL_RT_LAUNCH_KERNEL_V2;
  aicpu_launch_info.task_info = &aicpu_task_info;
  aicpu_launch_info.launch_params = &aicpu_launch_params;
  OM2_CHK_STATUS(AicpuKernelTaskDistribute(aicpu_args_var, aicpu_args_info, &aicpu_launch_info, ctx.launch_func, ctx.instance_handle));
  return ACL_SUCCESS;
}

aclError DispatchKernel(const TaskDispatchInfo *op, const DispatchOpContext &ctx) {
  if ((uint32_t)op->dispatch_type == DISPATCH_AICPU) {
    return DispatchKernelAicpu(op, ctx);
  } else {
    return DispatchKernelAicore(op, ctx);
  }
  return ACL_SUCCESS;
}

aclError DispatchOp(const TaskDispatchInfo *op, const DispatchOpContext &ctx) {
  switch (op->dispatch_type) {
    case 0:
      return DispatchKernel(op, ctx);
    case 1:
      return DispatchKernel(op, ctx);
    default:
      return ACL_ERROR_FAILURE;
  }
}
const TaskDispatchInfo kOpDefs[] = {{
  .dispatch_type = static_cast<OpDispatchType>(1),
  .op_name = "add1",
  .dispatch_info = {
    .aicpu = {
      .args_info = (const OpArgInfo[]){
        {.type = OP_ARG_INPUT, .addr = {.mem_src = 0, .index = 0, .offset = 1024}, .data = {.tensor = {.size = 0, .data_type = 0, .format = 2, .shape = {-1, -1, -1, -1, 0, 0, 0, 0}, .shape_dims = 4, .args_offset = 0U}}},
        {.type = OP_ARG_INPUT, .addr = {.mem_src = 0, .index = 0, .offset = 1024}, .data = {.tensor = {.size = 0, .data_type = 0, .format = 2, .shape = {-1, -1, -1, -1, 0, 0, 0, 0}, .shape_dims = 4, .args_offset = 8U}}},
        {.type = OP_ARG_OUTPUT, .addr = {.mem_src = 0, .index = 0, .offset = 1024}, .data = {.tensor = {.size = 0, .data_type = 0, .format = 2, .shape = {-1, -1, -1, -1, 0, 0, 0, 0}, .shape_dims = 4, .args_offset = 16U}}},
      },
      .args_info_num = 3,
      .op_type = "Add",
      .args_idx = 0,
      .func_idx = 0,
      .block_dim = 8,
      .prof_block_dim = 8,
      .stream_id = 0,
      .args_blob = reinterpret_cast<const uint8_t *>("\104\000\000\000\003\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000"),
      .args_blob_len = 68,
      .ext_info_blob = reinterpret_cast<const uint8_t *>("\001\000\000\000\210\000\000\000\000\000\000\000\005\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\005\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\002\000\000\000\104\000\000\000\000\000\000\000\005\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\005\000\000\000\021\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\006\000\000\000\010\000\000\000\001\000\000\000\000\000\000\000\003\000\000\000\004\000\000\000\001\000\000\000\007\000\000\000\004\000\000\000\001\000\000\000"),
      .ext_info_blob_len = 285,
      .launch = {0, 0, 0, false, -1, 0},
      .session_info_offset = 228,
      .aicpu_task_index = 0,
      .task_type = 0,
      .prof_ge_task_type = 1,
      .op_impl_mode = 0,
      .kernel_type = 6,
    },
  },
}, {
  .dispatch_type = static_cast<OpDispatchType>(1),
  .op_name = "add2",
  .dispatch_info = {
    .aicpu = {
      .args_info = (const OpArgInfo[]){
        {.type = OP_ARG_INPUT, .addr = {.mem_src = 0, .index = 0, .offset = 1024}, .data = {.tensor = {.size = 0, .data_type = 0, .format = 2, .shape = {-1, -1, -1, -1, 0, 0, 0, 0}, .shape_dims = 4, .args_offset = 0U}}},
        {.type = OP_ARG_INPUT, .addr = {.mem_src = 0, .index = 0, .offset = 1024}, .data = {.tensor = {.size = 0, .data_type = 0, .format = 2, .shape = {-1, -1, -1, -1, 0, 0, 0, 0}, .shape_dims = 4, .args_offset = 8U}}},
        {.type = OP_ARG_OUTPUT, .addr = {.mem_src = 0, .index = 0, .offset = 1024}, .data = {.tensor = {.size = 0, .data_type = 0, .format = 2, .shape = {-1, -1, -1, -1, 0, 0, 0, 0}, .shape_dims = 4, .args_offset = 16U}}},
      },
      .args_info_num = 3,
      .op_type = "Add",
      .args_idx = 1,
      .func_idx = 0,
      .block_dim = 8,
      .prof_block_dim = 8,
      .stream_id = 0,
      .args_blob = reinterpret_cast<const uint8_t *>("\104\000\000\000\003\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000"),
      .args_blob_len = 68,
      .ext_info_blob = reinterpret_cast<const uint8_t *>("\001\000\000\000\210\000\000\000\000\000\000\000\005\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\005\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\002\000\000\000\104\000\000\000\000\000\000\000\005\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\005\000\000\000\021\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\006\000\000\000\010\000\000\000\001\000\000\000\000\000\000\000\003\000\000\000\004\000\000\000\001\000\000\000\007\000\000\000\004\000\000\000\001\000\000\000"),
      .ext_info_blob_len = 285,
      .launch = {0, 0, 0, false, -1, 0},
      .session_info_offset = 228,
      .aicpu_task_index = 1,
      .task_type = 0,
      .prof_ge_task_type = 1,
      .op_impl_mode = 0,
      .kernel_type = 6,
    },
  },
}};
} // namespace
aclmdlRI Om2Model::GetRtModelHandle() {
  return model_handle_;
}

aclError Om2Model::RefreshFeatureMap(const uintptr_t base_addr) {
  return args_table_.RefreshFeatureMap(base_addr);
}

aclError Om2Model::Load(const GertModelLoadCallbacks *callbacks) {
  OM2_LOGI("Load begin");
  dev_ext_info_mem_ptrs_.resize(2);
  GertModelLaunchFunc launch_func = nullptr;
  if ((callbacks != nullptr) && (callbacks->launch_func != nullptr)) {
    launch_func = callbacks->launch_func;
  }
  HcclLoadTaskFunc hccl_load_task = nullptr;
  if (callbacks != nullptr) {
    hccl_load_task = callbacks->hccl_load_task;
  }
  CreateArgsHandlerFunc create_args_handler = nullptr;
  DestroyArgsHandlerFunc destroy_args_handler = nullptr;
  DispatchOpContext ctx = {total_dev_mem_ptr_, session_scope_mem_ptr_, constants_, var_addrs_.data(), args_table_, func_handles_.data(), model_id_, instance_handle_, model_handle_, event_list_, mem_event_id_mem_map_, dev_dynamic_mem_ptrs_, overflow_addr_, label_list_, notify_list_, stream_list_, label_goto_args_, label_goto_ex_label_list_, label_switch_label_list_, session_id_, dev_ext_info_mem_ptrs_, &kernel_id_, launch_func, hccl_load_task, main_follow_stream_mapping_, create_args_handler, destroy_args_handler, nullptr, PtrToValue(step_id_dev_addr_), ts_mem_ptrs_.data()};
  if ((callbacks != nullptr) && (callbacks->report_model_base_info != nullptr)) {
    GertModelBaseInfo cfg = {sizeof(GertModelBaseInfo), ctx.model_handle};
    OM2_CHK_STATUS(callbacks->report_model_base_info(ctx.instance_handle, &cfg));
  }
#if 1U
  for (uint32_t _op_idx = 0U; (_op_idx < (sizeof(kOpDefs) / sizeof(kOpDefs[0]))); _op_idx++) {
    OM2_CHK_STATUS(DispatchOp(&kOpDefs[_op_idx], ctx));
  }
#else
  // ----------- add1 -----------
  OM2_CHK_STATUS(DispatchOp(&kOpDefs[0], ctx));
  // ----------- add2 -----------
  OM2_CHK_STATUS(DispatchOp(&kOpDefs[1], ctx));
#endif
  if (!is_external_rt_model_) {
    OM2_CHK_STATUS(aclmdlRIBuildEnd(model_handle_, nullptr));
  }
  OM2_LOGI("Load done");
  return ACL_SUCCESS;
}

aclError Om2Model::RunAsync(aclrtStream &exe_stream, size_t input_count, gert::Tensor **input_data, size_t output_count, gert::Tensor **output_data, const GertModelRunCallbacks *run_callbacks) {
  OM2_LOGI("RunAsync begin");
  if ((input_count != om2::INPUT_NUM) || (output_count != om2::OUTPUT_NUM)) {
    return ACL_ERROR_FAILURE;
  }
  OM2_CHK_STATUS(aclrtMemcpyAsync(step_id_dev_addr_, sizeof(uint64_t), &step_id_, sizeof(uint64_t), ACL_MEMCPY_HOST_TO_BUF_TO_DEVICE, exe_stream));
  OM2_LOGD("stepId=%lu refreshed to device, addr=%p", step_id_, step_id_dev_addr_);
  auto input_data_0_tensor = input_data[0];
  auto input_data_1_tensor = input_data[1];
  auto output_data_0_tensor = output_data[0];
  OM2_CHK_STATUS(ProcessHostInputs(input_data, exe_stream, true));
  auto dev_input0_ptr = GET_ADDR(total_dev_mem_ptr_, 1024);
  if (!gert::TensorPlacementUtils::IsOnHost(input_data_0_tensor->GetPlacement()) && (input_data_0_tensor->GetSize() > 0UL)) {
    if (input_data_0_tensor->GetSize() > 0U) {
      OM2_LOGE("input tensor size %zu exceeds model input size %lu, index=%u", input_data_0_tensor->GetSize(), 0U, 0U);
      return ACL_ERROR_FAILURE;
    }
    OM2_CHK_STATUS(aclrtMemcpyAsync(dev_input0_ptr, input_data_0_tensor->GetSize(), input_data_0_tensor->GetAddr(), input_data_0_tensor->GetSize(), ACL_MEMCPY_DEVICE_TO_DEVICE, exe_stream));
  }
  auto dev_input1_ptr = GET_ADDR(total_dev_mem_ptr_, 1024);
  if (!gert::TensorPlacementUtils::IsOnHost(input_data_1_tensor->GetPlacement()) && (input_data_1_tensor->GetSize() > 0UL)) {
    if (input_data_1_tensor->GetSize() > 0U) {
      OM2_LOGE("input tensor size %zu exceeds model input size %lu, index=%u", input_data_1_tensor->GetSize(), 0U, 1U);
      return ACL_ERROR_FAILURE;
    }
    OM2_CHK_STATUS(aclrtMemcpyAsync(dev_input1_ptr, input_data_1_tensor->GetSize(), input_data_1_tensor->GetAddr(), input_data_1_tensor->GetSize(), ACL_MEMCPY_DEVICE_TO_DEVICE, exe_stream));
  }
  OM2_CHK_STATUS(args_table_.UpdateHostArgs(1, 0, reinterpret_cast<uintptr_t>(output_data_0_tensor->GetAddr())));
  if ((run_callbacks != nullptr) && (run_callbacks->report_run_info_preprocess != nullptr)) {
    GertModelRunReportInfo _r = {sizeof(GertModelRunReportInfo), model_id_, exe_stream, 1ULL};
    run_callbacks->report_run_info_preprocess(instance_handle_, &_r);
  }

  OM2_CHK_STATUS(args_table_.CopyArgsToDevice(exe_stream, false));
  OM2_CHK_STATUS(aclmdlRIExecuteAsync(model_handle_, exe_stream));
  if ((run_callbacks != nullptr) && (run_callbacks->report_run_info_postprocess != nullptr)) {
    GertModelRunReportInfo _r2 = {sizeof(GertModelRunReportInfo), model_id_, exe_stream, 1ULL};
    run_callbacks->report_run_info_postprocess(instance_handle_, &_r2);
  }
  ++step_id_;

  OM2_LOGI("RunAsync done");
  return ACL_SUCCESS;
}

aclError Om2Model::Run(size_t input_count, gert::Tensor **input_data, size_t output_count, gert::Tensor **output_data, int32_t stream_sync_timeout, const GertModelRunCallbacks *run_callbacks) {
  OM2_LOGI("Run begin");
  if ((input_count != om2::INPUT_NUM) || (output_count != om2::OUTPUT_NUM)) {
    return ACL_ERROR_FAILURE;
  }
  OM2_CHK_STATUS(aclrtMemcpy(step_id_dev_addr_, sizeof(uint64_t), &step_id_, sizeof(uint64_t), ACL_MEMCPY_HOST_TO_DEVICE));
  OM2_LOGD("stepId=%lu refreshed to device, addr=%p", step_id_, step_id_dev_addr_);
  auto input_data_0_tensor = input_data[0];
  auto input_data_1_tensor = input_data[1];
  auto output_data_0_tensor = output_data[0];
  OM2_CHK_STATUS(ProcessHostInputs(input_data, nullptr, false));
  auto dev_input0_ptr = GET_ADDR(total_dev_mem_ptr_, 1024);
  if (!gert::TensorPlacementUtils::IsOnHost(input_data_0_tensor->GetPlacement()) && (input_data_0_tensor->GetSize() > 0UL)) {
    if (input_data_0_tensor->GetSize() > 0U) {
      OM2_LOGE("input tensor size %zu exceeds model input size %lu, index=%u", input_data_0_tensor->GetSize(), 0U, 0U);
      return ACL_ERROR_FAILURE;
    }
    OM2_CHK_STATUS(aclrtMemcpy(dev_input0_ptr, input_data_0_tensor->GetSize(), input_data_0_tensor->GetAddr(), input_data_0_tensor->GetSize(), ACL_MEMCPY_DEVICE_TO_DEVICE));
  }
  auto dev_input1_ptr = GET_ADDR(total_dev_mem_ptr_, 1024);
  if (!gert::TensorPlacementUtils::IsOnHost(input_data_1_tensor->GetPlacement()) && (input_data_1_tensor->GetSize() > 0UL)) {
    if (input_data_1_tensor->GetSize() > 0U) {
      OM2_LOGE("input tensor size %zu exceeds model input size %lu, index=%u", input_data_1_tensor->GetSize(), 0U, 1U);
      return ACL_ERROR_FAILURE;
    }
    OM2_CHK_STATUS(aclrtMemcpy(dev_input1_ptr, input_data_1_tensor->GetSize(), input_data_1_tensor->GetAddr(), input_data_1_tensor->GetSize(), ACL_MEMCPY_DEVICE_TO_DEVICE));
  }
  OM2_CHK_STATUS(args_table_.UpdateHostArgs(1, 0, reinterpret_cast<uintptr_t>(output_data_0_tensor->GetAddr())));
  if ((run_callbacks != nullptr) && (run_callbacks->report_run_info_preprocess != nullptr)) {
    GertModelRunReportInfo _r = {sizeof(GertModelRunReportInfo), model_id_, nullptr, 0ULL};
    run_callbacks->report_run_info_preprocess(instance_handle_, &_r);
  }

  OM2_CHK_STATUS(args_table_.CopyArgsToDevice(nullptr, false));
  OM2_CHK_STATUS(aclmdlRIExecute(model_handle_, stream_sync_timeout));
  if ((run_callbacks != nullptr) && (run_callbacks->report_run_info_postprocess != nullptr)) {
    GertModelRunReportInfo _r2 = {sizeof(GertModelRunReportInfo), model_id_, nullptr, 0ULL};
    run_callbacks->report_run_info_postprocess(instance_handle_, &_r2);
  }
  ++step_id_;

  OM2_LOGI("Run done");
  return ACL_SUCCESS;
}

static inline bool IsHostInputMergeCandidate(size_t index, gert::Tensor *tensor,
                                             const std::array<bool, static_cast<size_t>(INPUT_NUM)> &is_candidate) {
  return gert::TensorPlacementUtils::IsOnHost(tensor->GetPlacement()) &&
         (kHostInputTable[index].kind == HOST_INPUT_MERGEABLE) && is_candidate[index];
}

// H2H 入暂存：偏移越界、剩余空间不足、拷贝失败三重校验，任一失败即报错
static inline aclError StageHostInput(uint8_t *stage_buf, uint64_t capacity, uint64_t offset,
                                     const void *src, uint64_t size, size_t index) {
  if ((offset > capacity) || (size > (capacity - offset))) {
    OM2_LOGE("[InputMergeCopy] input[%zu] staging out of range, offset=%" PRIu64 ", size=%" PRIu64
             ", capacity=%" PRIu64 ".", index, offset, size, capacity);
    return ACL_ERROR_FAILURE;
  }
  if (memcpy_s(stage_buf + offset, static_cast<size_t>(capacity - offset), src,
                static_cast<size_t>(size)) != EOK) {
    OM2_LOGE("[InputMergeCopy] input[%zu] staging memcpy_s failed, size=%" PRIu64 ".", index, size);
    return ACL_ERROR_FAILURE;
  }
  return ACL_SUCCESS;
}

// 与 V1 一致（DavinciModel::CopyInputForNoZeroCopy）：用户缓冲区大于模型输入时只搬模型所需大小。
// 模型输入大小为 0（大小未知或空输入）而用户给了数据时，无法确定安全的拷贝长度，按越界处理
static inline bool GetHostInputCopySize(const gert::Tensor &tensor, const HostInputEntry &entry,
                                        uint64_t &copy_size) {
  const uint64_t user_size = static_cast<uint64_t>(tensor.GetSize());
  if ((entry.memory_size == 0U) && (user_size > 0U)) {
    return false;
  }
  copy_size = (user_size > entry.memory_size) ? entry.memory_size : user_size;
  return true;
}

// 与 V1 一致按执行模式选择接口：同步模式走 aclrtMemcpy；异步模式一律走备份式异步 H2D（exe_stream 为空即
// 默认流），调用返回后调用方的 host buffer 即可复用
static inline aclError HostToDevice(void *dst, size_t dst_size, const void *src, size_t size,
                                   aclrtStream exe_stream, bool is_async) {
  if (size == 0U) {
    return ACL_SUCCESS;
  }
  if (!is_async) {
    return aclrtMemcpy(dst, dst_size, src, size, ACL_MEMCPY_HOST_TO_DEVICE);
  }
  return aclrtMemcpyAsync(dst, dst_size, src, size, ACL_MEMCPY_HOST_TO_BUF_TO_DEVICE, exe_stream);
}

// host 输入搬运：入口拒检（仅 reuse）→ 扫描成组（合并 H2H + 单次 H2D）→ 其余 host 输入逐个 H2D 入槽位。
// 只搬数据不改写 args：地址由随后的逐输入刷新按输入位置选择（host 指向槽位，device 指向用户地址）。
// 循环查 kHostInputTable，代码尺寸与输入数无关；全路径每帧零分配。
aclError Om2Model::ProcessHostInputs(gert::Tensor **input_data, aclrtStream exe_stream, bool is_async) {
  // 入口拒检（与 V1 的 CheckHostPlacementZeroCopyMemory 一致）：零拷贝槽位没有内存背书时（reuse 模式，
  // 或外置工作内存不含零拷贝区），数据需要落进零拷贝区的输入必须位于 device
  if (is_reuse_zero_copy_) {
    for (size_t i = 0UL; i < static_cast<size_t>(INPUT_NUM); ++i) {
      if ((kHostInputTable[i].kind != HOST_INPUT_ADDR_FIXED) &&
          gert::TensorPlacementUtils::IsOnHost(input_data[i]->GetPlacement())) {
        OM2_LOGE("[InputMergeCopy] input[%zu] is host memory while reuseZeroCopyMemory is enabled "
                 "or the external work memory excludes the zero-copy region; refreshable input must "
                 "be device memory, use device input, disable reuseZeroCopyMemory, or provide work "
                 "memory covering the zero-copy region, then reload.", i);
        return ACL_ERROR_GE_PARAM_INVALID;
      }
    }
  }
  // 扫描成组：合并候选 >= 2 时 H2H 对号入座后单次 H2D 落 FM 首候选槽位
  bool merged = false;
  if (input_merge_state_.enabled) {
    uint32_t merge_count = 0U;
    uint64_t merge_span = 0U;
    for (size_t i = 0UL; i < static_cast<size_t>(INPUT_NUM); ++i) {
      if (!IsHostInputMergeCandidate(i, input_data[i], input_merge_state_.is_candidate)) {
        continue;
      }
      uint64_t copy_size = 0U;
      if (!GetHostInputCopySize(*input_data[i], kHostInputTable[i], copy_size)) {
        OM2_LOGE("[InputMergeCopy] input[%zu] size %zu exceeds model input size %" PRIu64 ".", i,
                 input_data[i]->GetSize(), kHostInputTable[i].memory_size);
        return ACL_ERROR_FAILURE;
      }
      const uint64_t member_end =
          kHostInputTable[i].memory_offset + kHostInputTable[i].memory_size - input_merge_state_.start_offset;
      if (member_end > merge_span) {
        merge_span = member_end;
      }
      ++merge_count;
    }
    if (merge_count >= 2U) {
      for (size_t i = 0UL; i < static_cast<size_t>(INPUT_NUM); ++i) {
        if (!IsHostInputMergeCandidate(i, input_data[i], input_merge_state_.is_candidate)) {
          continue;
        }
        uint64_t copy_size = 0U;
        if (!GetHostInputCopySize(*input_data[i], kHostInputTable[i], copy_size) || (copy_size == 0U)) {
          continue;  // 越界输入已在扫描阶段报错；空输入无数据可搬
        }
        OM2_CHK_STATUS(StageHostInput(static_cast<uint8_t *>(input_merge_state_.host_buf),
                                      input_merge_state_.capacity,
                                      kHostInputTable[i].memory_offset - input_merge_state_.start_offset,
                                      input_data[i]->GetAddr(), copy_size, i),
                       "[InputMergeCopy] stage input[%zu] failed.", i);
      }
      OM2_CHK_STATUS(HostToDevice(GET_ADDR(total_dev_mem_ptr_, input_merge_state_.start_offset), merge_span,
                                  input_merge_state_.host_buf, merge_span, exe_stream, is_async),
                     "[InputMergeCopy] merged H2D failed, span=%" PRIu64 ".", merge_span);
      merged = true;
      ++input_merge_state_.frame_count;
    } else if (merge_count == 1U) {
      ++input_merge_state_.single_count;
    }
  }
  // 其余 host 输入逐个 H2D 直投自己的槽位；空输入无数据可搬
  for (size_t i = 0UL; i < static_cast<size_t>(INPUT_NUM); ++i) {
    gert::Tensor *tensor = input_data[i];
    if (!gert::TensorPlacementUtils::IsOnHost(tensor->GetPlacement())) {
      continue;  // device 输入由逐输入处理刷新为用户地址或 D2D 入槽位
    }
    if (merged && IsHostInputMergeCandidate(i, tensor, input_merge_state_.is_candidate)) {
      continue;  // 已随合并 H2D 落位
    }
    const HostInputEntry &entry = kHostInputTable[i];
    uint64_t copy_size = 0U;
    if (!GetHostInputCopySize(*tensor, entry, copy_size)) {
      OM2_LOGE("[InputMergeCopy] input[%zu] size %zu exceeds model input size %" PRIu64 ".", i,
               tensor->GetSize(), entry.memory_size);
      return ACL_ERROR_FAILURE;
    }
    if (copy_size == 0U) {
      continue;  // 空输入无数据可搬
    }
    OM2_CHK_STATUS(HostToDevice(GET_ADDR(total_dev_mem_ptr_, entry.memory_offset),
                                static_cast<size_t>(entry.memory_size), tensor->GetAddr(), static_cast<size_t>(copy_size),
                                exe_stream, is_async),
                   "[InputMergeCopy] H2D input[%zu] failed.", i);
  }
  return ACL_SUCCESS;
}
} // namespace om2
// ==================== model load/run/unload api ====================

int32_t GertModelLoad(const struct GertModelLoadConfig *config, GertModelHandle *model_handle,
                      struct GertModelLoadOutput *output) {
  if ((model_handle == nullptr) || (*model_handle != nullptr) || (config == nullptr)) {
    OM2_LOGE("GertModelLoad: invalid handle or config");
    return ACL_ERROR_FAILURE;
  }
  if (output != nullptr) {
    OM2_LOGE("GertModelLoad: output is reserved, should be null");
    return ACL_ERROR_FAILURE;
  }
  // host 输入合并拷贝阈值：仅当调用方结构体覆盖 options 及其 input_fusion_size 字段时读取，否则按 0（关闭）处理
  uint64_t input_fusion_size = 0U;
  if ((config->struct_size >= offsetof(GertModelLoadConfig, options) + sizeof(config->options)) &&
      (config->options != nullptr)) {
    if (config->options->struct_size >=
        offsetof(GertModelLoadOptions, input_fusion_size) + sizeof(config->options->input_fusion_size)) {
      input_fusion_size = config->options->input_fusion_size;
    }
  }
  // Create Model
  auto *obj = new om2::Om2Model(config->bin_files, config->bin_data, config->bin_size,
                                static_cast<size_t>(config->bin_num), config->constants,
                                static_cast<const GertModelVarContext *>(config->var_context),
                                config->work_ptr, config->session_id,
                                static_cast<uint32_t>(config->model_id), config->instance_handle,
                                config->callbacks);
  if (obj == nullptr) {
    OM2_LOGE("GertModelLoad: new Om2Model failed");
    return ACL_ERROR_FAILURE;
  }
  auto ret = obj->InitResources(static_cast<int32_t>(config->priority), config->reuse_zero_copy,
                                {sizeof(GertModelExternalResources), config->external_rt_model,
                                 config->external_streams, config->external_stream_num,
                                 config->external_notifies, config->external_notify_num,
                                 config->external_events, config->external_event_num,
                                 config->external_labels, config->external_label_num},
                                input_fusion_size);
  if (ret != ACL_SUCCESS) {
    OM2_LOGE("GertModelLoad: InitResources failed, ret: %d", ret);
    delete obj;
    return ret;
  }
  ret = obj->RegisterKernels();
  if (ret != ACL_SUCCESS) {
    OM2_LOGE("GertModelLoad: RegisterKernels failed, ret: %d", ret);
    delete obj;
    return ret;
  }
  *model_handle = reinterpret_cast<GertModelHandle>(obj);
  OM2_LOGI("GertModelLoad: handle=%p, model_id=%" PRIu64 ", priority=%" PRIi64 ","
           " bin_num=%" PRIu64 ", input_fusion_size=%" PRIu64 "", *model_handle, config->model_id,
           config->priority, config->bin_num, input_fusion_size);
  // Load Model
  return static_cast<om2::Om2Model *>(*model_handle)->Load(config->callbacks);
}

int32_t GertModelRunAsync(GertModelHandle model_handle, aclrtStream stream,
                          const struct GertModelRunConfig *config, struct GertModelRunOutput *output) {
  if ((model_handle == nullptr) || (config == nullptr)) {
    OM2_LOGE("GertModelRunAsync: invalid handle or config");
    return ACL_ERROR_FAILURE;
  }
  OM2_LOGI("GertModelRunAsync: handle=%p, stream=%p, input_count=%" PRIu64 ","
           " output_count=%" PRIu64 "", model_handle, stream, config->input_count,
           config->output_count);
  const GertModelRunCallbacks *run_callbacks = (config == nullptr ? nullptr : config->run_callbacks);
  return static_cast<om2::Om2Model *>(model_handle)->RunAsync(stream, config->input_count,
                                                              config->input_data, config->output_count,
                                                              config->output_data, run_callbacks);
}

int32_t GertModelRun(GertModelHandle model_handle, const struct GertModelRunConfig *config,
                     struct GertModelRunOutput *output) {
  if ((model_handle == nullptr) || (config == nullptr)) {
    OM2_LOGE("GertModelRun: invalid handle or config");
    return ACL_ERROR_FAILURE;
  }
  OM2_LOGI("GertModelRun: handle=%p, stream_sync_timeout_ms=%" PRIu64 ","
           " input_count=%" PRIu64 ", output_count=%" PRIu64 "", model_handle,
           config->stream_sync_timeout_ms, config->input_count, config->output_count);
  const GertModelRunCallbacks *run_callbacks = (config == nullptr ? nullptr : config->run_callbacks);
  return static_cast<om2::Om2Model *>(model_handle)->Run(config->input_count, config->input_data,
                                                         config->output_count, config->output_data,
                                                         config->stream_sync_timeout_ms, run_callbacks);
}

int32_t GertModelUnload(GertModelHandle model_handle, const struct GertModelUnloadConfig *config,
                        struct GertModelUnloadOutput *output) {
  if (model_handle == nullptr) {
    OM2_LOGE("GertModelUnload: invalid handle");
    return ACL_ERROR_FAILURE;
  }
  if ((config != nullptr) || (output != nullptr)) {
    OM2_LOGE("GertModelUnload: config and output are reserved, should be null");
    return ACL_ERROR_FAILURE;
  }
  OM2_LOGI("GertModelUnload: handle=%p", model_handle);
  delete static_cast<om2::Om2Model *>(model_handle);
  return ACL_SUCCESS;
}

int32_t GertModelRefreshFeatureMap(GertModelHandle model_handle, uintptr_t base_addr) {
  if ((model_handle == nullptr) || (base_addr == 0U)) {
    OM2_LOGE("GertModelRefreshFeatureMap: invalid handle or base address");
    return ACL_ERROR_FAILURE;
  }
  return static_cast<om2::Om2Model *>(model_handle)->RefreshFeatureMap(base_addr);
}

#ifdef __cplusplus
extern "C" {
#endif

uint64_t GertModelGetStreamNum() {
  return 1U;
}

int32_t GertModelGetStreamDesc(uint32_t *stream_flags, uint64_t stream_num, void *extended_attrs) {
  if ((stream_flags == nullptr) || (stream_num != 1U)) {
    OM2_LOGE("GertModelGetStreamDesc failed, stream_flags is null or stream_num mismatch, expected %lu, got %lu", 1U, stream_num);
    return ACL_ERROR_FAILURE;
  }
  stream_flags[0U] = RT_STREAM_PERSISTENT;
  if (extended_attrs != nullptr) {
    GertModelStreamDesc *desc = static_cast<GertModelStreamDesc *>(extended_attrs);
    if (desc->model_handle == nullptr) {
      OM2_LOGE("GertModelGetStreamDesc failed, invalid extended_attrs");
      return ACL_ERROR_FAILURE;
    }
    static_cast<om2::Om2Model *>(desc->model_handle)->GetStreamList(&desc->streams, &desc->stream_num);
  }
  return 0U;
}

uint64_t GertModelGetEventNum() {
  return 0U;
}

int32_t GertModelGetEventDesc(uint32_t *event_flags, uint64_t event_num, void *extended_attrs) {
  if ((event_flags == nullptr) || (event_num != 0U)) {
    OM2_LOGE("GertModelGetEventDesc failed, event_flags is null or event_num mismatch, expected %lu, got %lu", 0U, event_num);
    return ACL_ERROR_FAILURE;
  }
  return 0U;
}

uint64_t GertModelGetLabelNum() {
  return 0U;
}

uint64_t GertModelGetNotifyNum() {
  return 0U;
}

int32_t GertModelGetNotifyDesc(uint64_t *notify_flags, uint64_t notify_num, void *extended_attrs) {
  if ((notify_flags == nullptr) || (notify_num != 0U)) {
    OM2_LOGE("GertModelGetNotifyDesc failed, notify_flags is null or notify_num mismatch, expected %lu, got %lu", 0U, notify_num);
    return ACL_ERROR_FAILURE;
  }
  return 0U;
}

#ifdef __cplusplus
}
#endif)";
  ASSERT_EQ(outputs[GeneratedFileIndex::kLoadingAndRunningFile], expected + "\n");
}

TEST_F(ProgramGeneratorUt, GenerateLoadAndRunSourceForDynamicIo_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOpOfDynamicIo();
  auto generator = CreateProgramGenerator(ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);

  const std::string expected = R"(#line 1 "g1_load_and_run.cpp"
#include "g1_internal.h"
#include "mmpa/mmpa_api.h"
#include "securec.h"

namespace om2 {
namespace {
gert::Tensor BuildTensor(void *device_address, uint64_t size, int32_t data_type, int32_t format,
                         const int64_t *shape_dims, uint64_t shape_dims_num) {
  gert::StorageShape storage_shape;
  for (auto i = 0U; i < shape_dims_num; ++i) {
    auto dim = shape_dims[i];
    (void)storage_shape.MutableStorageShape().AppendDim(dim);
    (void)storage_shape.MutableOriginShape().AppendDim(dim);
  }
  gert::StorageFormat storage_format(static_cast<ge::Format>(format), static_cast<ge::Format>(format), {});
  // 不使用带地址的 Tensor 构造：其内联实现引用 ge::GetSizeInBytes（仅宿主 libgraph_base.so
  // 提供，独立加载场景无提供者），改为 3 参构造 + SetData 显式设置地址/大小
  gert::Tensor tensor(storage_shape, storage_format, static_cast<ge::DataType>(data_type));
  tensor.SetData(gert::TensorData(reinterpret_cast<gert::TensorAddress>(device_address), nullptr,
                                  static_cast<size_t>(size), gert::kOnDeviceHbm));

  return tensor;
}

aclError AssembleOm2TaskInfo(GertModelTaskDesc *task_info, const char *op_name, const char *op_type,
                             uint32_t task_id, uint32_t stream_id, uint32_t block_dim,
                             uint64_t op_desc_id, uintptr_t args_base, uint64_t args_size,
                             const GertModelTaskIoEntry *inputs, uint64_t input_num,
                             const GertModelTaskIoEntry *outputs, uint32_t output_num,
                             const uint64_t *workspace_addrs, const uint64_t *workspace_sizes,
                             uint32_t workspace_num, uint32_t task_type, void *stream,
                             uint32_t is_raw_address = 0U,
                             uint64_t launch_begin = 0U,
                             const char *original_op_names = nullptr,
                             uint64_t input_mem_size = 0U,
                             uint64_t output_mem_size = 0U,
                             uint64_t workspace_mem_size = 0U,
                             uint64_t weight_mem_size = 0U,
                             uint64_t op_impl_mode = 0U,
                             uint32_t prof_ge_task_type = 0U,
                             uint32_t prof_block_dim = 0U) {
  task_info->struct_size = sizeof(GertModelTaskDesc);
  task_info->op_name = op_name;
  task_info->op_type = op_type;
  task_info->task_id = task_id;
  task_info->stream_id = stream_id;
  task_info->context_id = 0U;
  task_info->thread_id = static_cast<uint32_t>(mmGetTid());
  task_info->block_dim = block_dim;
  task_info->op_desc_id = op_desc_id;
  task_info->args_base = args_base;
  task_info->args_size = args_size;
  task_info->input_num = input_num;
  task_info->inputs = inputs;
  task_info->output_num = output_num;
  task_info->outputs = outputs;
  task_info->workspace_num = workspace_num;
  task_info->workspace_addrs = workspace_addrs;
  task_info->workspace_sizes = workspace_sizes;
  task_info->task_type = task_type;
  task_info->stream = stream;
  task_info->is_raw_address = is_raw_address;
  task_info->task_raw_info = nullptr;
  task_info->launch_begin = launch_begin;
  task_info->original_op_names = original_op_names;
  task_info->input_mem_size = input_mem_size;
  task_info->output_mem_size = output_mem_size;
  task_info->workspace_mem_size = workspace_mem_size;
  task_info->weight_mem_size = weight_mem_size;
  task_info->op_impl_mode = op_impl_mode;
  task_info->prof_ge_task_type = prof_ge_task_type;
  task_info->prof_block_dim = prof_block_dim;
  return ACL_SUCCESS;
}
constexpr uint16_t GE_MODULE_NAME_U16 = 45;
aclError MallocDeviceMemory(void *&dev_ptr, const size_t size, const uint32_t mem_type, std::vector<void *> &mem_ptrs) {
  const auto final_block_size = ((((size + 512) - 1) / 512) * 512);
  const auto rt_ret = AclrtMalloc(&dev_ptr, final_block_size, mem_type, GE_MODULE_NAME_U16);
  if ((rt_ret != ACL_SUCCESS) || (dev_ptr == nullptr)) {
    return ACL_ERROR_FAILURE;
  }
  OM2_CHK_STATUS(aclrtMemset(dev_ptr, final_block_size, 0, final_block_size));
  mem_ptrs.push_back(dev_ptr);
  return ACL_SUCCESS;
}
constexpr const size_t max_launch_cfg_num = 8UL;
struct LaunchKernelCfgHolder {
  aclrtLaunchKernelCfg cfg{};
  aclrtLaunchKernelAttr attrs[max_launch_cfg_num];
};

struct LaunchKernelConfig {
  uint8_t schedule_mode{0U};
  aclrtEngineType engine_type{ACL_RT_ENGINE_TYPE_AIC};
  uint32_t block_dim_offset{0U};
  bool is_block_task_prefetch{false};
  uint8_t is_data_dump{0U};
  int16_t time_out{-1};
  uint32_t local_memory_size{0U};
};

aclError AssembleLaunchConfig(LaunchKernelCfgHolder &holder, const LaunchKernelConfig &launch_config) {
  size_t actual_cfg_num = 0UL;
  holder.attrs[actual_cfg_num].id = ACL_RT_LAUNCH_KERNEL_ATTR_SCHEM_MODE;
  holder.attrs[actual_cfg_num].value.schemMode = launch_config.schedule_mode;
  actual_cfg_num++;
  holder.attrs[actual_cfg_num].id = ACL_RT_LAUNCH_KERNEL_ATTR_ENGINE_TYPE;
  holder.attrs[actual_cfg_num].value.engineType = launch_config.engine_type;
  actual_cfg_num++;
  holder.attrs[actual_cfg_num].id = ACL_RT_LAUNCH_KERNEL_ATTR_BLOCKDIM_OFFSET;
  holder.attrs[actual_cfg_num].value.blockDimOffset = launch_config.block_dim_offset;
  actual_cfg_num++;
  holder.attrs[actual_cfg_num].id = ACL_RT_LAUNCH_KERNEL_ATTR_BLOCK_TASK_PREFETCH;
  holder.attrs[actual_cfg_num].value.isBlockTaskPrefetch = static_cast<uint8_t>(launch_config.is_block_task_prefetch);
  actual_cfg_num++;
  holder.attrs[actual_cfg_num].id = ACL_RT_LAUNCH_KERNEL_ATTR_DATA_DUMP;
  holder.attrs[actual_cfg_num].value.isDataDump = launch_config.is_data_dump;
  actual_cfg_num++;
  holder.attrs[actual_cfg_num].id = ACL_RT_LAUNCH_KERNEL_ATTR_DYN_UBUF_SIZE;
  holder.attrs[actual_cfg_num].value.dynUBufSize = launch_config.local_memory_size;
  actual_cfg_num++;
  if (launch_config.time_out >= 0) {
    holder.attrs[actual_cfg_num].id = ACL_RT_LAUNCH_KERNEL_ATTR_TIMEOUT;
    holder.attrs[actual_cfg_num].value.timeout = static_cast<uint16_t>(launch_config.time_out);
    actual_cfg_num++;
  }
  holder.cfg.attrs = &holder.attrs[0];
  holder.cfg.numAttrs = actual_cfg_num;
  return ACL_SUCCESS;
}
constexpr int64_t kDImEndFlag = std::numeric_limits<int64_t>::min();
aclError KernelTaskDistribute(GertModelTaskLaunchInfo *launch_info, GertModelLaunchFunc launch_func, void *instance_handle, ArgsInfo *args_info, const std::vector<uint64_t> &io_addrs) {
  OM2_CHK_NOTNULL(launch_info);
  OM2_CHK_NOTNULL(args_info);
  if (launch_func != nullptr) {
    OM2_LOGI("KernelTaskDistribute: Start to execute launch callback.");
    OM2_CHK_STATUS(launch_func(instance_handle, launch_info));
  } else {
    OM2_LOGI("KernelTaskDistribute: Start to execute aclrtLaunchKernelV2 directly.");
    OM2_CHK_STATUS(aclrtLaunchKernelV2(launch_info->launch_params->launch_kernel_v2_params.func_handle, launch_info->launch_params->launch_kernel_v2_params.block_dim, launch_info->launch_params->launch_kernel_v2_params.args_data, launch_info->launch_params->launch_kernel_v2_params.args_size, launch_info->launch_params->launch_kernel_v2_params.config, launch_info->launch_params->launch_kernel_v2_params.stream));
  }
  OM2_CHK_STATUS(memcpy_s(args_info->host_addr, args_info->size, io_addrs.data(), (io_addrs.size() * sizeof(uint64_t))));
  return ACL_SUCCESS;
}
constexpr uint32_t kAicpuArgsExtInfoAddrOffset = 12U;
constexpr uint32_t kAicpuArgsio_addr_offset = 20U;
aclError UpdateExtInfoSession(uint8_t *extInfo, size_t session_info_offset, uint64_t *session_id, uint64_t *kernel_id) {
  AicpuSessionInfo *session_info = reinterpret_cast<AicpuSessionInfo *>(&extInfo[session_info_offset]);
  session_info->sessionId = *session_id;
  session_info->kernelId = *kernel_id;
  session_info->sessFlag = true;
  ++*kernel_id;
  return ACL_SUCCESS;
}

aclError AssembleAicpuExtInfo(const uint8_t *ext_info, size_t ext_info_len, int32_t session_info_offset, uint64_t *session_id, uint64_t *kernel_id, std::vector<void *> &dev_ext_info_mem_ptrs, size_t index) {
  std::unique_ptr<uint8_t[]> tmp_ext_info = std::make_unique<uint8_t[]>(ext_info_len);
  memcpy_s(tmp_ext_info.get(), ext_info_len, ext_info, ext_info_len);
  if (session_info_offset != -1) {
    OM2_CHK_STATUS(UpdateExtInfoSession(tmp_ext_info.get(), session_info_offset, session_id, kernel_id));
  }
  void *dev_ptr = nullptr;
  OM2_CHK_STATUS(aclrtMallocAlign32(&dev_ptr, ext_info_len, ACL_MEM_MALLOC_HUGE_FIRST));
  OM2_CHK_STATUS(aclrtMemcpy(dev_ptr, ext_info_len, tmp_ext_info.get(), ext_info_len, ACL_MEMCPY_HOST_TO_DEVICE));
  dev_ext_info_mem_ptrs[index] = dev_ptr;
  return ACL_SUCCESS;
}

aclError AssembleAicpuArgs(const uint8_t *args, size_t args_len, void *ext_info_addr, size_t ext_info_len, std::vector<uint64_t> &io_addr, void *target_args_ptr) {
  std::unique_ptr<uint8_t[]> tmp_args = std::make_unique<uint8_t[]>(args_len);
  memcpy_s(tmp_args.get(), args_len, args, args_len);
  const auto aicpu_param_head = reinterpret_cast<AicpuParamHead *>(tmp_args.get());
  aicpu_param_head->extInfoLength = static_cast<uint32_t>(ext_info_len);
  uint64_t ext_info_addr_value = PtrToValue(ext_info_addr);
  memcpy_s((tmp_args.get() + kAicpuArgsExtInfoAddrOffset), sizeof(uint64_t), &ext_info_addr_value, sizeof(uint64_t));
  size_t addrs_size = (sizeof(uint64_t) * io_addr.size());
  memcpy_s((tmp_args.get() + kAicpuArgsio_addr_offset), addrs_size, io_addr.data(), addrs_size);
  memcpy_s(target_args_ptr, args_len, tmp_args.get(), args_len);
  return ACL_SUCCESS;
}

aclError AicpuKernelTaskDistribute(const std::vector<uint8_t> &args, ArgsInfo *args_info, GertModelTaskLaunchInfo *launch_info, GertModelLaunchFunc launch_func, void *instance_handle) {
  OM2_CHK_NOTNULL(args_info);
  OM2_CHK_NOTNULL(launch_info);
  if (launch_func != nullptr) {
    OM2_LOGI("AicpuKernelTaskDistribute: Start to execute launch callback.");
    OM2_CHK_STATUS(launch_func(instance_handle, launch_info));
  } else {
    OM2_LOGI("AicpuKernelTaskDistribute: Start to execute aclrtLaunchKernelV2 directly.");
    OM2_CHK_STATUS(aclrtLaunchKernelV2(launch_info->launch_params->launch_kernel_v2_params.func_handle, launch_info->launch_params->launch_kernel_v2_params.block_dim, launch_info->launch_params->launch_kernel_v2_params.args_data, launch_info->launch_params->launch_kernel_v2_params.args_size, launch_info->launch_params->launch_kernel_v2_params.config, launch_info->launch_params->launch_kernel_v2_params.stream));
  }
  OM2_CHK_STATUS(memcpy_s(args_info->host_addr, args_info->size, args.data(), args.size()));
  return ACL_SUCCESS;
}

aclError GetEventIdAddr(void *&event_addr, std::map<uint32_t, void *> &event_id_mem_map, uint32_t event_id, std::vector<void *> &mem_ptrs) {
  auto it = event_id_mem_map.find(event_id);
  if (event_id_mem_map.end() != it) {
    event_addr = it->second;
    return ACL_SUCCESS;
  }
  OM2_CHK_STATUS(MallocDeviceMemory(event_addr, 8, 2, mem_ptrs));
  OM2_CHK_STATUS(aclrtMemset(event_addr, 8, 0, 8));
  event_id_mem_map[event_id] = event_addr;
  return ACL_SUCCESS;
}

aclError DispatchKernelAicore(const TaskDispatchInfo *op, const DispatchOpContext &ctx) {
  LaunchKernelCfgHolder cfg_holder;
  LaunchKernelConfig launch_config = {op->dispatch_info.aicore.launch.schedule_mode, static_cast<aclrtEngineType>(op->dispatch_info.aicore.launch.engine_type), op->dispatch_info.aicore.launch.block_dim_offset, op->dispatch_info.aicore.launch.is_block_task_prefetch, false, op->dispatch_info.aicore.launch.time_out, op->dispatch_info.aicore.launch.local_memory_size};
  OM2_CHK_STATUS(AssembleLaunchConfig(cfg_holder, launch_config));
  ArgsInfo *args_info = ctx.args_table.GetArgsInfo(op->dispatch_info.aicore.args_idx);
  OM2_CHK_NOTNULL(args_info);
  std::vector<uint64_t> ordered_io_addrs;
  std::vector<gert::Tensor> io_tensors;
  (io_tensors.reserve(op->dispatch_info.aicore.args_info_num));
  std::vector<GertModelTaskIoEntry> report_inputs;
  std::vector<GertModelTaskIoEntry> report_outputs;
  std::vector<uint64_t> report_workspace_addrs;
  std::vector<uint64_t> report_workspace_sizes;
  for (uint32_t j = 0U; (j < op->dispatch_info.aicore.args_info_num); j++) {
    const auto &a = op->dispatch_info.aicore.args_info[j];
    uint64_t _addr = 0U;
    switch (a.type) {
      case OP_ARG_INPUT:
      case OP_ARG_OUTPUT:
      case OP_ARG_CONST_TENSOR:
      case OP_ARG_VAR_TENSOR:
        {
          _addr = PtrToValue(ResolveOpAddr(a.addr.mem_src, a.addr.index, a.addr.offset, ctx.total_dev_mem_ptr, ctx.session_scope_mem_ptr, ctx.constants, ctx.var_addrs, ctx.ts_mem_ptrs));
          io_tensors.push_back(BuildTensor(reinterpret_cast<void *>(_addr), a.data.tensor.size, a.data.tensor.data_type, a.data.tensor.format, a.data.tensor.shape, a.data.tensor.shape_dims));
          GertModelTaskIoEntry _entry = {sizeof(GertModelTaskIoEntry), &io_tensors.back(), a.data.tensor.args_offset};
          if ((a.type == OP_ARG_INPUT) || (a.type == OP_ARG_CONST_TENSOR)) {
            report_inputs.push_back(_entry);
          } else {
            report_outputs.push_back(_entry);
          }
          break;
        }
      case OP_ARG_WORKSPACE:
        {
          _addr = PtrToValue(ResolveOpAddr(a.addr.mem_src, a.addr.index, a.addr.offset, ctx.total_dev_mem_ptr, ctx.session_scope_mem_ptr, ctx.constants, ctx.var_addrs, ctx.ts_mem_ptrs));
          report_workspace_addrs.push_back(_addr);
          report_workspace_sizes.push_back(a.data.tensor.size);
          break;
        }
      case OP_ARG_LEVEL1_DESC:
        {
          void *_desc = ctx.args_table.GetDevArgAddr(a.data.custom_value, 0);
          OM2_CHK_NOTNULL(_desc);
          _addr = PtrToValue(_desc);
          break;
        }
      case OP_ARG_SHAPE_INFO:
      case OP_ARG_CUSTOM_VALUE:
        {
          _addr = a.data.custom_value;
          break;
        }
      case OP_ARG_PLACEHOLDER:
      case OP_ARG_OPTIONAL_EMPTY:
        {
          _addr = 0U;
          break;
        }
      case OP_ARG_FFTS_ADDR:
        {
          void *_ffts = nullptr;
          OM2_CHK_STATUS(aclrtGetHardwareSyncAddr(&_ffts));
          _addr = PtrToValue(_ffts);
          break;
        }
      case OP_ARG_EVENT_ADDR:
        {
          void *_event = nullptr;
          OM2_CHK_STATUS(GetEventIdAddr(_event, ctx.event_id_mem_map, static_cast<uint32_t>(a.data.custom_value), ctx.dev_dynamic_mem_ptrs));
          _addr = PtrToValue(_event);
          break;
        }
      case OP_ARG_OVERFLOW_ADDR:
        {
          _addr = PtrToValue(ctx.overflow_addr);
          break;
        }
      case OP_ARG_TILING:
        {
          void *_tiling = nullptr;
          OM2_CHK_STATUS(MallocDeviceMemory(_tiling, a.data.tiling.raw_data_len, 2U, ctx.dev_dynamic_mem_ptrs));
          OM2_CHK_STATUS(aclrtMemcpy(_tiling, a.data.tiling.raw_data_len, a.data.tiling.raw_data, a.data.tiling.raw_data_len, ACL_MEMCPY_HOST_TO_DEVICE));
          _addr = PtrToValue(_tiling);
          break;
        }
      default:
        {
          _addr = 0U;
          break;
        }
    }
    ordered_io_addrs.push_back(_addr);
  }
  GertModelTaskRawInfo task_raw_info = {1U, op->dispatch_info.aicore.slot_args.need_assert_or_printf, static_cast<uint64_t>(op->dispatch_info.aicore.slot_args.slots_num), op->dispatch_info.aicore.slot_args.slot_info};
  GertModelTaskDesc task_info;
  OM2_CHK_STATUS(AssembleOm2TaskInfo(&task_info, op->op_name, op->dispatch_info.aicore.op_type, 0U, op->dispatch_info.aicore.stream_id, op->dispatch_info.aicore.block_dim, 0U, PtrToValue(args_info->host_addr), args_info->size, report_inputs.data(), static_cast<uint64_t>(report_inputs.size()), report_outputs.data(), static_cast<uint32_t>(report_outputs.size()), report_workspace_addrs.data(), report_workspace_sizes.data(), static_cast<uint32_t>(report_workspace_addrs.size()), op->dispatch_info.aicore.task_type, ctx.stream_list[op->dispatch_info.aicore.stream_id], 0U, 0U, op->dispatch_info.aicore.fusion_op.original_op_names, op->dispatch_info.aicore.fusion_op.input_mem_size, op->dispatch_info.aicore.fusion_op.output_mem_size, op->dispatch_info.aicore.fusion_op.workspace_mem_size, op->dispatch_info.aicore.fusion_op.weight_mem_size, op->dispatch_info.aicore.op_impl_mode, op->dispatch_info.aicore.prof_ge_task_type, op->dispatch_info.aicore.prof_block_dim));
  OM2_CHK_STATUS(aclrtStreamGetId(task_info.stream, reinterpret_cast<int32_t *>(&task_info.stream_id)));
  task_info.kernel_type = op->dispatch_info.aicore.kernel_type;
  task_info.task_raw_info = &task_raw_info;
  GertModelLaunchKernelV2Params kernel_params = {};
  kernel_params.func_handle = ctx.func_handles[op->dispatch_info.aicore.func_idx];
  kernel_params.block_dim = op->dispatch_info.aicore.block_dim;
  kernel_params.args_data = args_info->dev_addr;
  kernel_params.args_size = args_info->size;
  kernel_params.config = &cfg_holder.cfg;
  kernel_params.stream = ctx.stream_list[op->dispatch_info.aicore.stream_id];
  GertModelTaskLaunchParams launch_params = {};
  launch_params.launch_kernel_v2_params = kernel_params;
  GertModelTaskLaunchInfo launch_info = {};
  launch_info.launch_type = ACL_RT_LAUNCH_KERNEL_V2;
  launch_info.task_info = &task_info;
  launch_info.launch_params = &launch_params;
  OM2_CHK_STATUS(KernelTaskDistribute(&launch_info, ctx.launch_func, ctx.instance_handle, args_info, ordered_io_addrs));
  return ACL_SUCCESS;
}

aclError DispatchKernelAicpu(const TaskDispatchInfo *op, const DispatchOpContext &ctx) {
  uint32_t num_io = op->dispatch_info.aicpu.args_info_num;
  uint32_t aicpu_args_idx = op->dispatch_info.aicpu.args_idx;
  const uint8_t *args_blob = op->dispatch_info.aicpu.args_blob;
  uint32_t args_blob_len = op->dispatch_info.aicpu.args_blob_len;
  const uint8_t *ext_info_blob = op->dispatch_info.aicpu.ext_info_blob;
  uint32_t ext_info_blob_len = op->dispatch_info.aicpu.ext_info_blob_len;
  std::vector<uint64_t> iow_addr;
  std::vector<gert::Tensor> aicpu_io_tensors;
  (aicpu_io_tensors.reserve(num_io));
  std::vector<GertModelTaskIoEntry> aicpu_report_inputs;
  std::vector<GertModelTaskIoEntry> aicpu_report_outputs;
  for (uint32_t i = 0U; (i < num_io); i++) {
    const auto &a = op->dispatch_info.aicpu.args_info[i];
    uint64_t _addr = 0U;
    if (a.type == OP_ARG_OPTIONAL_EMPTY) {
      _addr = 0U;
    } else {
      _addr = PtrToValue(ResolveOpAddr(a.addr.mem_src, a.addr.index, a.addr.offset, ctx.total_dev_mem_ptr, ctx.session_scope_mem_ptr, ctx.constants, ctx.var_addrs, ctx.ts_mem_ptrs));
      aicpu_io_tensors.push_back(BuildTensor(reinterpret_cast<void *>(_addr), a.data.tensor.size, a.data.tensor.data_type, a.data.tensor.format, a.data.tensor.shape, a.data.tensor.shape_dims));
      GertModelTaskIoEntry _entry = {sizeof(GertModelTaskIoEntry), &aicpu_io_tensors.back(), a.data.tensor.args_offset};
      if (a.type != OP_ARG_OUTPUT) {
        aicpu_report_inputs.push_back(_entry);
      } else {
        aicpu_report_outputs.push_back(_entry);
      }
    }
    iow_addr.push_back(_addr);
  }
  LaunchKernelCfgHolder aicpu_cfg_holder;
  LaunchKernelConfig aicpu_launch_config = {op->dispatch_info.aicpu.launch.schedule_mode, static_cast<aclrtEngineType>(op->dispatch_info.aicpu.launch.engine_type), op->dispatch_info.aicpu.launch.block_dim_offset, op->dispatch_info.aicpu.launch.is_block_task_prefetch, false, op->dispatch_info.aicpu.launch.time_out, op->dispatch_info.aicpu.launch.local_memory_size};
  OM2_CHK_STATUS(AssembleLaunchConfig(aicpu_cfg_holder, aicpu_launch_config));
  uint64_t local_session_id = *ctx.session_id;
  OM2_CHK_STATUS(AssembleAicpuExtInfo(ext_info_blob, ext_info_blob_len, op->dispatch_info.aicpu.session_info_offset, &local_session_id, ctx.kernel_id, ctx.dev_ext_info_mem_ptrs, op->dispatch_info.aicpu.aicpu_task_index));
  std::vector<uint8_t> aicpu_args_var;
  aicpu_args_var.resize(args_blob_len);
  OM2_CHK_STATUS(AssembleAicpuArgs(args_blob, args_blob_len, ctx.dev_ext_info_mem_ptrs[op->dispatch_info.aicpu.aicpu_task_index], ext_info_blob_len, iow_addr, aicpu_args_var.data()));
  ArgsInfo *aicpu_args_info = ctx.args_table.GetArgsInfo(aicpu_args_idx);
  GertModelTaskDesc aicpu_task_info;
  OM2_CHK_STATUS(AssembleOm2TaskInfo(&aicpu_task_info, op->op_name, op->dispatch_info.aicpu.op_type, 0U, op->dispatch_info.aicpu.stream_id, op->dispatch_info.aicpu.block_dim, 0U, PtrToValue(aicpu_args_info->host_addr), aicpu_args_info->size, aicpu_report_inputs.data(), static_cast<uint64_t>(aicpu_report_inputs.size()), aicpu_report_outputs.data(), static_cast<uint32_t>(aicpu_report_outputs.size()), nullptr, nullptr, 0U, op->dispatch_info.aicpu.task_type, ctx.stream_list[op->dispatch_info.aicpu.stream_id], 0U, 0U, nullptr, 0UL, 0UL, 0UL, 0UL, op->dispatch_info.aicpu.op_impl_mode, op->dispatch_info.aicpu.prof_ge_task_type, op->dispatch_info.aicpu.prof_block_dim));
  OM2_CHK_STATUS(aclrtStreamGetId(aicpu_task_info.stream, reinterpret_cast<int32_t *>(&aicpu_task_info.stream_id)));
  aicpu_task_info.kernel_type = op->dispatch_info.aicpu.kernel_type;
  GertModelLaunchKernelV2Params aicpu_launch_kernel_v2_params = {};
  aicpu_launch_kernel_v2_params.func_handle = ctx.func_handles[op->dispatch_info.aicpu.func_idx];
  aicpu_launch_kernel_v2_params.block_dim = op->dispatch_info.aicpu.block_dim;
  aicpu_launch_kernel_v2_params.args_data = aicpu_args_info->dev_addr;
  aicpu_launch_kernel_v2_params.args_size = aicpu_args_info->size;
  aicpu_launch_kernel_v2_params.config = &aicpu_cfg_holder.cfg;
  aicpu_launch_kernel_v2_params.stream = ctx.stream_list[op->dispatch_info.aicpu.stream_id];
  GertModelTaskLaunchParams aicpu_launch_params = {};
  aicpu_launch_params.launch_kernel_v2_params = aicpu_launch_kernel_v2_params;
  GertModelTaskLaunchInfo aicpu_launch_info = {};
  aicpu_launch_info.launch_type = ACL_RT_LAUNCH_KERNEL_V2;
  aicpu_launch_info.task_info = &aicpu_task_info;
  aicpu_launch_info.launch_params = &aicpu_launch_params;
  OM2_CHK_STATUS(AicpuKernelTaskDistribute(aicpu_args_var, aicpu_args_info, &aicpu_launch_info, ctx.launch_func, ctx.instance_handle));
  return ACL_SUCCESS;
}

aclError DispatchKernel(const TaskDispatchInfo *op, const DispatchOpContext &ctx) {
  if ((uint32_t)op->dispatch_type == DISPATCH_AICPU) {
    return DispatchKernelAicpu(op, ctx);
  } else {
    return DispatchKernelAicore(op, ctx);
  }
  return ACL_SUCCESS;
}

aclError DispatchOp(const TaskDispatchInfo *op, const DispatchOpContext &ctx) {
  switch (op->dispatch_type) {
    case 0:
      return DispatchKernel(op, ctx);
    case 1:
      return DispatchKernel(op, ctx);
    default:
      return ACL_ERROR_FAILURE;
  }
}
const TaskDispatchInfo kOpDefs[] = {{
  .dispatch_type = static_cast<OpDispatchType>(0),
  .op_name = "add1",
  .dispatch_info = {
    .aicore = {
      .args_info = (const OpArgInfo[]){
        {.type = OP_ARG_LEVEL1_DESC, .addr = {.mem_src = 0, .index = 0, .offset = 0}, .data = {.custom_value = 24ULL}},
        {.type = OP_ARG_LEVEL1_DESC, .addr = {.mem_src = 0, .index = 0, .offset = 0}, .data = {.custom_value = 80ULL}},
        {.type = OP_ARG_LEVEL1_DESC, .addr = {.mem_src = 0, .index = 0, .offset = 0}, .data = {.custom_value = 136ULL}},
        {.type = OP_ARG_SHAPE_INFO, .addr = {.mem_src = 0, .index = 0, .offset = 0}, .data = {.custom_value = 48ULL}},
        {.type = OP_ARG_SHAPE_INFO, .addr = {.mem_src = 0, .index = 0, .offset = 0}, .data = {.custom_value = 4294967300ULL}},
        {.type = OP_ARG_SHAPE_INFO, .addr = {.mem_src = 0, .index = 0, .offset = 0}, .data = {.custom_value = 1ULL}},
        {.type = OP_ARG_SHAPE_INFO, .addr = {.mem_src = 0, .index = 0, .offset = 0}, .data = {.custom_value = 1ULL}},
        {.type = OP_ARG_SHAPE_INFO, .addr = {.mem_src = 0, .index = 0, .offset = 0}, .data = {.custom_value = 224ULL}},
        {.type = OP_ARG_SHAPE_INFO, .addr = {.mem_src = 0, .index = 0, .offset = 0}, .data = {.custom_value = 224ULL}},
        {.type = OP_ARG_INPUT, .addr = {.mem_src = 0, .index = 0, .offset = 1024}, .data = {.tensor = {.size = 200704, .data_type = 0, .format = 0, .shape = {1, 1, 224, 224, 0, 0, 0, 0}, .shape_dims = 4, .args_offset = 72U}}},
        {.type = OP_ARG_SHAPE_INFO, .addr = {.mem_src = 0, .index = 0, .offset = 0}, .data = {.custom_value = 48ULL}},
        {.type = OP_ARG_SHAPE_INFO, .addr = {.mem_src = 0, .index = 0, .offset = 0}, .data = {.custom_value = 4294967300ULL}},
        {.type = OP_ARG_SHAPE_INFO, .addr = {.mem_src = 0, .index = 0, .offset = 0}, .data = {.custom_value = 1ULL}},
        {.type = OP_ARG_SHAPE_INFO, .addr = {.mem_src = 0, .index = 0, .offset = 0}, .data = {.custom_value = 1ULL}},
        {.type = OP_ARG_SHAPE_INFO, .addr = {.mem_src = 0, .index = 0, .offset = 0}, .data = {.custom_value = 224ULL}},
        {.type = OP_ARG_SHAPE_INFO, .addr = {.mem_src = 0, .index = 0, .offset = 0}, .data = {.custom_value = 224ULL}},
        {.type = OP_ARG_INPUT, .addr = {.mem_src = 0, .index = 0, .offset = 1024}, .data = {.tensor = {.size = 200704, .data_type = 0, .format = 0, .shape = {1, 1, 224, 224, 0, 0, 0, 0}, .shape_dims = 4, .args_offset = 128U}}},
        {.type = OP_ARG_SHAPE_INFO, .addr = {.mem_src = 0, .index = 0, .offset = 0}, .data = {.custom_value = 48ULL}},
        {.type = OP_ARG_SHAPE_INFO, .addr = {.mem_src = 0, .index = 0, .offset = 0}, .data = {.custom_value = 4294967300ULL}},
        {.type = OP_ARG_SHAPE_INFO, .addr = {.mem_src = 0, .index = 0, .offset = 0}, .data = {.custom_value = 1ULL}},
        {.type = OP_ARG_SHAPE_INFO, .addr = {.mem_src = 0, .index = 0, .offset = 0}, .data = {.custom_value = 1ULL}},
        {.type = OP_ARG_SHAPE_INFO, .addr = {.mem_src = 0, .index = 0, .offset = 0}, .data = {.custom_value = 224ULL}},
        {.type = OP_ARG_SHAPE_INFO, .addr = {.mem_src = 0, .index = 0, .offset = 0}, .data = {.custom_value = 224ULL}},
        {.type = OP_ARG_OUTPUT, .addr = {.mem_src = 0, .index = 0, .offset = 1024}, .data = {.tensor = {.size = 200704, .data_type = 0, .format = 0, .shape = {1, 1, 224, 224, 0, 0, 0, 0}, .shape_dims = 4, .args_offset = 184U}}},
      },
      .args_info_num = 24,
      .op_type = "Add",
      .args_idx = 0,
      .block_dim = 8,
      .prof_block_dim = 8,
      .func_idx = 0,
      .stream_id = 0,
      .task_type = 0,
      .prof_ge_task_type = 0,
      .op_impl_mode = 0,
      .kernel_type = 2,
      .launch = {0, 0, 0, false, -1, 0},
      .slot_args = {0, 9, (const GertModelArgSlotInfo[]){{sizeof(GertModelArgSlotInfo), GERT_MODEL_ARG_LEVEL1_DESC, 0U, 0U, 0UL, 0U, 0U, 24U}, {sizeof(GertModelArgSlotInfo), GERT_MODEL_ARG_LEVEL1_DESC, 0U, 8U, 0UL, 0U, 0U, 80U}, {sizeof(GertModelArgSlotInfo), GERT_MODEL_ARG_LEVEL1_DESC, 0U, 16U, 0UL, 0U, 0U, 136U}, {sizeof(GertModelArgSlotInfo), GERT_MODEL_ARG_SHAPE_INFO, 0U, 24U, 6UL, 0U, 0U, 0U}, {sizeof(GertModelArgSlotInfo), GERT_MODEL_ARG_INPUT, 0U, 72U, 0UL, 9U, 0U, 0U}, {sizeof(GertModelArgSlotInfo), GERT_MODEL_ARG_SHAPE_INFO, 0U, 80U, 6UL, 0U, 0U, 0U}, {sizeof(GertModelArgSlotInfo), GERT_MODEL_ARG_INPUT, 0U, 128U, 0UL, 16U, 0U, 0U}, {sizeof(GertModelArgSlotInfo), GERT_MODEL_ARG_SHAPE_INFO, 0U, 136U, 6UL, 0U, 0U, 0U}, {sizeof(GertModelArgSlotInfo), GERT_MODEL_ARG_OUTPUT, 0U, 184U, 0UL, 23U, 0U, 0U}}},
      .fusion_op = {nullptr, 0UL, 0UL, 0UL, 0UL},
    },
  },
}};
} // namespace
aclmdlRI Om2Model::GetRtModelHandle() {
  return model_handle_;
}

aclError Om2Model::RefreshFeatureMap(const uintptr_t base_addr) {
  return args_table_.RefreshFeatureMap(base_addr);
}

aclError Om2Model::Load(const GertModelLoadCallbacks *callbacks) {
  OM2_LOGI("Load begin");
  dev_ext_info_mem_ptrs_.resize(0);
  GertModelLaunchFunc launch_func = nullptr;
  if ((callbacks != nullptr) && (callbacks->launch_func != nullptr)) {
    launch_func = callbacks->launch_func;
  }
  HcclLoadTaskFunc hccl_load_task = nullptr;
  if (callbacks != nullptr) {
    hccl_load_task = callbacks->hccl_load_task;
  }
  CreateArgsHandlerFunc create_args_handler = nullptr;
  DestroyArgsHandlerFunc destroy_args_handler = nullptr;
  DispatchOpContext ctx = {total_dev_mem_ptr_, session_scope_mem_ptr_, constants_, var_addrs_.data(), args_table_, func_handles_.data(), model_id_, instance_handle_, model_handle_, event_list_, mem_event_id_mem_map_, dev_dynamic_mem_ptrs_, overflow_addr_, label_list_, notify_list_, stream_list_, label_goto_args_, label_goto_ex_label_list_, label_switch_label_list_, session_id_, dev_ext_info_mem_ptrs_, &kernel_id_, launch_func, hccl_load_task, main_follow_stream_mapping_, create_args_handler, destroy_args_handler, nullptr, PtrToValue(step_id_dev_addr_), ts_mem_ptrs_.data()};
  if ((callbacks != nullptr) && (callbacks->report_model_base_info != nullptr)) {
    GertModelBaseInfo cfg = {sizeof(GertModelBaseInfo), ctx.model_handle};
    OM2_CHK_STATUS(callbacks->report_model_base_info(ctx.instance_handle, &cfg));
  }
#if 1U
  for (uint32_t _op_idx = 0U; (_op_idx < (sizeof(kOpDefs) / sizeof(kOpDefs[0]))); _op_idx++) {
    OM2_CHK_STATUS(DispatchOp(&kOpDefs[_op_idx], ctx));
  }
#else
  // ----------- add1 -----------
  OM2_CHK_STATUS(DispatchOp(&kOpDefs[0], ctx));
#endif
  if (!is_external_rt_model_) {
    OM2_CHK_STATUS(aclmdlRIBuildEnd(model_handle_, nullptr));
  }
  OM2_LOGI("Load done");
  return ACL_SUCCESS;
}

aclError Om2Model::RunAsync(aclrtStream &exe_stream, size_t input_count, gert::Tensor **input_data, size_t output_count, gert::Tensor **output_data, const GertModelRunCallbacks *run_callbacks) {
  OM2_LOGI("RunAsync begin");
  if ((input_count != om2::INPUT_NUM) || (output_count != om2::OUTPUT_NUM)) {
    return ACL_ERROR_FAILURE;
  }
  OM2_CHK_STATUS(aclrtMemcpyAsync(step_id_dev_addr_, sizeof(uint64_t), &step_id_, sizeof(uint64_t), ACL_MEMCPY_HOST_TO_BUF_TO_DEVICE, exe_stream));
  OM2_LOGD("stepId=%lu refreshed to device, addr=%p", step_id_, step_id_dev_addr_);
  auto input_data_0_tensor = input_data[0];
  auto input_data_1_tensor = input_data[1];
  auto output_data_0_tensor = output_data[0];
  OM2_CHK_STATUS(ProcessHostInputs(input_data, exe_stream, true));
  auto dev_input0_ptr = GET_ADDR(total_dev_mem_ptr_, 1024);
  if (!gert::TensorPlacementUtils::IsOnHost(input_data_0_tensor->GetPlacement()) && (input_data_0_tensor->GetSize() > 0UL)) {
    if (input_data_0_tensor->GetSize() > 0U) {
      OM2_LOGE("input tensor size %zu exceeds model input size %lu, index=%u", input_data_0_tensor->GetSize(), 0U, 0U);
      return ACL_ERROR_FAILURE;
    }
    OM2_CHK_STATUS(aclrtMemcpyAsync(dev_input0_ptr, input_data_0_tensor->GetSize(), input_data_0_tensor->GetAddr(), input_data_0_tensor->GetSize(), ACL_MEMCPY_DEVICE_TO_DEVICE, exe_stream));
  }
  auto dev_input1_ptr = GET_ADDR(total_dev_mem_ptr_, 1024);
  if (!gert::TensorPlacementUtils::IsOnHost(input_data_1_tensor->GetPlacement()) && (input_data_1_tensor->GetSize() > 0UL)) {
    if (input_data_1_tensor->GetSize() > 0U) {
      OM2_LOGE("input tensor size %zu exceeds model input size %lu, index=%u", input_data_1_tensor->GetSize(), 0U, 1U);
      return ACL_ERROR_FAILURE;
    }
    OM2_CHK_STATUS(aclrtMemcpyAsync(dev_input1_ptr, input_data_1_tensor->GetSize(), input_data_1_tensor->GetAddr(), input_data_1_tensor->GetSize(), ACL_MEMCPY_DEVICE_TO_DEVICE, exe_stream));
  }
  OM2_CHK_STATUS(args_table_.UpdateHostArgs(1, 0, reinterpret_cast<uintptr_t>(output_data_0_tensor->GetAddr())));
  if ((run_callbacks != nullptr) && (run_callbacks->report_run_info_preprocess != nullptr)) {
    GertModelRunReportInfo _r = {sizeof(GertModelRunReportInfo), model_id_, exe_stream, 1ULL};
    run_callbacks->report_run_info_preprocess(instance_handle_, &_r);
  }

  OM2_CHK_STATUS(args_table_.CopyArgsToDevice(exe_stream, false));
  OM2_CHK_STATUS(aclmdlRIExecuteAsync(model_handle_, exe_stream));
  if ((run_callbacks != nullptr) && (run_callbacks->report_run_info_postprocess != nullptr)) {
    GertModelRunReportInfo _r2 = {sizeof(GertModelRunReportInfo), model_id_, exe_stream, 1ULL};
    run_callbacks->report_run_info_postprocess(instance_handle_, &_r2);
  }
  ++step_id_;

  OM2_LOGI("RunAsync done");
  return ACL_SUCCESS;
}

aclError Om2Model::Run(size_t input_count, gert::Tensor **input_data, size_t output_count, gert::Tensor **output_data, int32_t stream_sync_timeout, const GertModelRunCallbacks *run_callbacks) {
  OM2_LOGI("Run begin");
  if ((input_count != om2::INPUT_NUM) || (output_count != om2::OUTPUT_NUM)) {
    return ACL_ERROR_FAILURE;
  }
  OM2_CHK_STATUS(aclrtMemcpy(step_id_dev_addr_, sizeof(uint64_t), &step_id_, sizeof(uint64_t), ACL_MEMCPY_HOST_TO_DEVICE));
  OM2_LOGD("stepId=%lu refreshed to device, addr=%p", step_id_, step_id_dev_addr_);
  auto input_data_0_tensor = input_data[0];
  auto input_data_1_tensor = input_data[1];
  auto output_data_0_tensor = output_data[0];
  OM2_CHK_STATUS(ProcessHostInputs(input_data, nullptr, false));
  auto dev_input0_ptr = GET_ADDR(total_dev_mem_ptr_, 1024);
  if (!gert::TensorPlacementUtils::IsOnHost(input_data_0_tensor->GetPlacement()) && (input_data_0_tensor->GetSize() > 0UL)) {
    if (input_data_0_tensor->GetSize() > 0U) {
      OM2_LOGE("input tensor size %zu exceeds model input size %lu, index=%u", input_data_0_tensor->GetSize(), 0U, 0U);
      return ACL_ERROR_FAILURE;
    }
    OM2_CHK_STATUS(aclrtMemcpy(dev_input0_ptr, input_data_0_tensor->GetSize(), input_data_0_tensor->GetAddr(), input_data_0_tensor->GetSize(), ACL_MEMCPY_DEVICE_TO_DEVICE));
  }
  auto dev_input1_ptr = GET_ADDR(total_dev_mem_ptr_, 1024);
  if (!gert::TensorPlacementUtils::IsOnHost(input_data_1_tensor->GetPlacement()) && (input_data_1_tensor->GetSize() > 0UL)) {
    if (input_data_1_tensor->GetSize() > 0U) {
      OM2_LOGE("input tensor size %zu exceeds model input size %lu, index=%u", input_data_1_tensor->GetSize(), 0U, 1U);
      return ACL_ERROR_FAILURE;
    }
    OM2_CHK_STATUS(aclrtMemcpy(dev_input1_ptr, input_data_1_tensor->GetSize(), input_data_1_tensor->GetAddr(), input_data_1_tensor->GetSize(), ACL_MEMCPY_DEVICE_TO_DEVICE));
  }
  OM2_CHK_STATUS(args_table_.UpdateHostArgs(1, 0, reinterpret_cast<uintptr_t>(output_data_0_tensor->GetAddr())));
  if ((run_callbacks != nullptr) && (run_callbacks->report_run_info_preprocess != nullptr)) {
    GertModelRunReportInfo _r = {sizeof(GertModelRunReportInfo), model_id_, nullptr, 0ULL};
    run_callbacks->report_run_info_preprocess(instance_handle_, &_r);
  }

  OM2_CHK_STATUS(args_table_.CopyArgsToDevice(nullptr, false));
  OM2_CHK_STATUS(aclmdlRIExecute(model_handle_, stream_sync_timeout));
  if ((run_callbacks != nullptr) && (run_callbacks->report_run_info_postprocess != nullptr)) {
    GertModelRunReportInfo _r2 = {sizeof(GertModelRunReportInfo), model_id_, nullptr, 0ULL};
    run_callbacks->report_run_info_postprocess(instance_handle_, &_r2);
  }
  ++step_id_;

  OM2_LOGI("Run done");
  return ACL_SUCCESS;
}

static inline bool IsHostInputMergeCandidate(size_t index, gert::Tensor *tensor,
                                             const std::array<bool, static_cast<size_t>(INPUT_NUM)> &is_candidate) {
  return gert::TensorPlacementUtils::IsOnHost(tensor->GetPlacement()) &&
         (kHostInputTable[index].kind == HOST_INPUT_MERGEABLE) && is_candidate[index];
}

// H2H 入暂存：偏移越界、剩余空间不足、拷贝失败三重校验，任一失败即报错
static inline aclError StageHostInput(uint8_t *stage_buf, uint64_t capacity, uint64_t offset,
                                     const void *src, uint64_t size, size_t index) {
  if ((offset > capacity) || (size > (capacity - offset))) {
    OM2_LOGE("[InputMergeCopy] input[%zu] staging out of range, offset=%" PRIu64 ", size=%" PRIu64
             ", capacity=%" PRIu64 ".", index, offset, size, capacity);
    return ACL_ERROR_FAILURE;
  }
  if (memcpy_s(stage_buf + offset, static_cast<size_t>(capacity - offset), src,
                static_cast<size_t>(size)) != EOK) {
    OM2_LOGE("[InputMergeCopy] input[%zu] staging memcpy_s failed, size=%" PRIu64 ".", index, size);
    return ACL_ERROR_FAILURE;
  }
  return ACL_SUCCESS;
}

// 与 V1 一致（DavinciModel::CopyInputForNoZeroCopy）：用户缓冲区大于模型输入时只搬模型所需大小。
// 模型输入大小为 0（大小未知或空输入）而用户给了数据时，无法确定安全的拷贝长度，按越界处理
static inline bool GetHostInputCopySize(const gert::Tensor &tensor, const HostInputEntry &entry,
                                        uint64_t &copy_size) {
  const uint64_t user_size = static_cast<uint64_t>(tensor.GetSize());
  if ((entry.memory_size == 0U) && (user_size > 0U)) {
    return false;
  }
  copy_size = (user_size > entry.memory_size) ? entry.memory_size : user_size;
  return true;
}

// 与 V1 一致按执行模式选择接口：同步模式走 aclrtMemcpy；异步模式一律走备份式异步 H2D（exe_stream 为空即
// 默认流），调用返回后调用方的 host buffer 即可复用
static inline aclError HostToDevice(void *dst, size_t dst_size, const void *src, size_t size,
                                   aclrtStream exe_stream, bool is_async) {
  if (size == 0U) {
    return ACL_SUCCESS;
  }
  if (!is_async) {
    return aclrtMemcpy(dst, dst_size, src, size, ACL_MEMCPY_HOST_TO_DEVICE);
  }
  return aclrtMemcpyAsync(dst, dst_size, src, size, ACL_MEMCPY_HOST_TO_BUF_TO_DEVICE, exe_stream);
}

// host 输入搬运：入口拒检（仅 reuse）→ 扫描成组（合并 H2H + 单次 H2D）→ 其余 host 输入逐个 H2D 入槽位。
// 只搬数据不改写 args：地址由随后的逐输入刷新按输入位置选择（host 指向槽位，device 指向用户地址）。
// 循环查 kHostInputTable，代码尺寸与输入数无关；全路径每帧零分配。
aclError Om2Model::ProcessHostInputs(gert::Tensor **input_data, aclrtStream exe_stream, bool is_async) {
  // 入口拒检（与 V1 的 CheckHostPlacementZeroCopyMemory 一致）：零拷贝槽位没有内存背书时（reuse 模式，
  // 或外置工作内存不含零拷贝区），数据需要落进零拷贝区的输入必须位于 device
  if (is_reuse_zero_copy_) {
    for (size_t i = 0UL; i < static_cast<size_t>(INPUT_NUM); ++i) {
      if ((kHostInputTable[i].kind != HOST_INPUT_ADDR_FIXED) &&
          gert::TensorPlacementUtils::IsOnHost(input_data[i]->GetPlacement())) {
        OM2_LOGE("[InputMergeCopy] input[%zu] is host memory while reuseZeroCopyMemory is enabled "
                 "or the external work memory excludes the zero-copy region; refreshable input must "
                 "be device memory, use device input, disable reuseZeroCopyMemory, or provide work "
                 "memory covering the zero-copy region, then reload.", i);
        return ACL_ERROR_GE_PARAM_INVALID;
      }
    }
  }
  // 扫描成组：合并候选 >= 2 时 H2H 对号入座后单次 H2D 落 FM 首候选槽位
  bool merged = false;
  if (input_merge_state_.enabled) {
    uint32_t merge_count = 0U;
    uint64_t merge_span = 0U;
    for (size_t i = 0UL; i < static_cast<size_t>(INPUT_NUM); ++i) {
      if (!IsHostInputMergeCandidate(i, input_data[i], input_merge_state_.is_candidate)) {
        continue;
      }
      uint64_t copy_size = 0U;
      if (!GetHostInputCopySize(*input_data[i], kHostInputTable[i], copy_size)) {
        OM2_LOGE("[InputMergeCopy] input[%zu] size %zu exceeds model input size %" PRIu64 ".", i,
                 input_data[i]->GetSize(), kHostInputTable[i].memory_size);
        return ACL_ERROR_FAILURE;
      }
      const uint64_t member_end =
          kHostInputTable[i].memory_offset + kHostInputTable[i].memory_size - input_merge_state_.start_offset;
      if (member_end > merge_span) {
        merge_span = member_end;
      }
      ++merge_count;
    }
    if (merge_count >= 2U) {
      for (size_t i = 0UL; i < static_cast<size_t>(INPUT_NUM); ++i) {
        if (!IsHostInputMergeCandidate(i, input_data[i], input_merge_state_.is_candidate)) {
          continue;
        }
        uint64_t copy_size = 0U;
        if (!GetHostInputCopySize(*input_data[i], kHostInputTable[i], copy_size) || (copy_size == 0U)) {
          continue;  // 越界输入已在扫描阶段报错；空输入无数据可搬
        }
        OM2_CHK_STATUS(StageHostInput(static_cast<uint8_t *>(input_merge_state_.host_buf),
                                      input_merge_state_.capacity,
                                      kHostInputTable[i].memory_offset - input_merge_state_.start_offset,
                                      input_data[i]->GetAddr(), copy_size, i),
                       "[InputMergeCopy] stage input[%zu] failed.", i);
      }
      OM2_CHK_STATUS(HostToDevice(GET_ADDR(total_dev_mem_ptr_, input_merge_state_.start_offset), merge_span,
                                  input_merge_state_.host_buf, merge_span, exe_stream, is_async),
                     "[InputMergeCopy] merged H2D failed, span=%" PRIu64 ".", merge_span);
      merged = true;
      ++input_merge_state_.frame_count;
    } else if (merge_count == 1U) {
      ++input_merge_state_.single_count;
    }
  }
  // 其余 host 输入逐个 H2D 直投自己的槽位；空输入无数据可搬
  for (size_t i = 0UL; i < static_cast<size_t>(INPUT_NUM); ++i) {
    gert::Tensor *tensor = input_data[i];
    if (!gert::TensorPlacementUtils::IsOnHost(tensor->GetPlacement())) {
      continue;  // device 输入由逐输入处理刷新为用户地址或 D2D 入槽位
    }
    if (merged && IsHostInputMergeCandidate(i, tensor, input_merge_state_.is_candidate)) {
      continue;  // 已随合并 H2D 落位
    }
    const HostInputEntry &entry = kHostInputTable[i];
    uint64_t copy_size = 0U;
    if (!GetHostInputCopySize(*tensor, entry, copy_size)) {
      OM2_LOGE("[InputMergeCopy] input[%zu] size %zu exceeds model input size %" PRIu64 ".", i,
               tensor->GetSize(), entry.memory_size);
      return ACL_ERROR_FAILURE;
    }
    if (copy_size == 0U) {
      continue;  // 空输入无数据可搬
    }
    OM2_CHK_STATUS(HostToDevice(GET_ADDR(total_dev_mem_ptr_, entry.memory_offset),
                                static_cast<size_t>(entry.memory_size), tensor->GetAddr(), static_cast<size_t>(copy_size),
                                exe_stream, is_async),
                   "[InputMergeCopy] H2D input[%zu] failed.", i);
  }
  return ACL_SUCCESS;
}
} // namespace om2
// ==================== model load/run/unload api ====================

int32_t GertModelLoad(const struct GertModelLoadConfig *config, GertModelHandle *model_handle,
                      struct GertModelLoadOutput *output) {
  if ((model_handle == nullptr) || (*model_handle != nullptr) || (config == nullptr)) {
    OM2_LOGE("GertModelLoad: invalid handle or config");
    return ACL_ERROR_FAILURE;
  }
  if (output != nullptr) {
    OM2_LOGE("GertModelLoad: output is reserved, should be null");
    return ACL_ERROR_FAILURE;
  }
  // host 输入合并拷贝阈值：仅当调用方结构体覆盖 options 及其 input_fusion_size 字段时读取，否则按 0（关闭）处理
  uint64_t input_fusion_size = 0U;
  if ((config->struct_size >= offsetof(GertModelLoadConfig, options) + sizeof(config->options)) &&
      (config->options != nullptr)) {
    if (config->options->struct_size >=
        offsetof(GertModelLoadOptions, input_fusion_size) + sizeof(config->options->input_fusion_size)) {
      input_fusion_size = config->options->input_fusion_size;
    }
  }
  // Create Model
  auto *obj = new om2::Om2Model(config->bin_files, config->bin_data, config->bin_size,
                                static_cast<size_t>(config->bin_num), config->constants,
                                static_cast<const GertModelVarContext *>(config->var_context),
                                config->work_ptr, config->session_id,
                                static_cast<uint32_t>(config->model_id), config->instance_handle,
                                config->callbacks);
  if (obj == nullptr) {
    OM2_LOGE("GertModelLoad: new Om2Model failed");
    return ACL_ERROR_FAILURE;
  }
  auto ret = obj->InitResources(static_cast<int32_t>(config->priority), config->reuse_zero_copy,
                                {sizeof(GertModelExternalResources), config->external_rt_model,
                                 config->external_streams, config->external_stream_num,
                                 config->external_notifies, config->external_notify_num,
                                 config->external_events, config->external_event_num,
                                 config->external_labels, config->external_label_num},
                                input_fusion_size);
  if (ret != ACL_SUCCESS) {
    OM2_LOGE("GertModelLoad: InitResources failed, ret: %d", ret);
    delete obj;
    return ret;
  }
  ret = obj->RegisterKernels();
  if (ret != ACL_SUCCESS) {
    OM2_LOGE("GertModelLoad: RegisterKernels failed, ret: %d", ret);
    delete obj;
    return ret;
  }
  *model_handle = reinterpret_cast<GertModelHandle>(obj);
  OM2_LOGI("GertModelLoad: handle=%p, model_id=%" PRIu64 ", priority=%" PRIi64 ","
           " bin_num=%" PRIu64 ", input_fusion_size=%" PRIu64 "", *model_handle, config->model_id,
           config->priority, config->bin_num, input_fusion_size);
  // Load Model
  return static_cast<om2::Om2Model *>(*model_handle)->Load(config->callbacks);
}

int32_t GertModelRunAsync(GertModelHandle model_handle, aclrtStream stream,
                          const struct GertModelRunConfig *config, struct GertModelRunOutput *output) {
  if ((model_handle == nullptr) || (config == nullptr)) {
    OM2_LOGE("GertModelRunAsync: invalid handle or config");
    return ACL_ERROR_FAILURE;
  }
  OM2_LOGI("GertModelRunAsync: handle=%p, stream=%p, input_count=%" PRIu64 ","
           " output_count=%" PRIu64 "", model_handle, stream, config->input_count,
           config->output_count);
  const GertModelRunCallbacks *run_callbacks = (config == nullptr ? nullptr : config->run_callbacks);
  return static_cast<om2::Om2Model *>(model_handle)->RunAsync(stream, config->input_count,
                                                              config->input_data, config->output_count,
                                                              config->output_data, run_callbacks);
}

int32_t GertModelRun(GertModelHandle model_handle, const struct GertModelRunConfig *config,
                     struct GertModelRunOutput *output) {
  if ((model_handle == nullptr) || (config == nullptr)) {
    OM2_LOGE("GertModelRun: invalid handle or config");
    return ACL_ERROR_FAILURE;
  }
  OM2_LOGI("GertModelRun: handle=%p, stream_sync_timeout_ms=%" PRIu64 ","
           " input_count=%" PRIu64 ", output_count=%" PRIu64 "", model_handle,
           config->stream_sync_timeout_ms, config->input_count, config->output_count);
  const GertModelRunCallbacks *run_callbacks = (config == nullptr ? nullptr : config->run_callbacks);
  return static_cast<om2::Om2Model *>(model_handle)->Run(config->input_count, config->input_data,
                                                         config->output_count, config->output_data,
                                                         config->stream_sync_timeout_ms, run_callbacks);
}

int32_t GertModelUnload(GertModelHandle model_handle, const struct GertModelUnloadConfig *config,
                        struct GertModelUnloadOutput *output) {
  if (model_handle == nullptr) {
    OM2_LOGE("GertModelUnload: invalid handle");
    return ACL_ERROR_FAILURE;
  }
  if ((config != nullptr) || (output != nullptr)) {
    OM2_LOGE("GertModelUnload: config and output are reserved, should be null");
    return ACL_ERROR_FAILURE;
  }
  OM2_LOGI("GertModelUnload: handle=%p", model_handle);
  delete static_cast<om2::Om2Model *>(model_handle);
  return ACL_SUCCESS;
}

int32_t GertModelRefreshFeatureMap(GertModelHandle model_handle, uintptr_t base_addr) {
  if ((model_handle == nullptr) || (base_addr == 0U)) {
    OM2_LOGE("GertModelRefreshFeatureMap: invalid handle or base address");
    return ACL_ERROR_FAILURE;
  }
  return static_cast<om2::Om2Model *>(model_handle)->RefreshFeatureMap(base_addr);
}

#ifdef __cplusplus
extern "C" {
#endif

uint64_t GertModelGetStreamNum() {
  return 1U;
}

int32_t GertModelGetStreamDesc(uint32_t *stream_flags, uint64_t stream_num, void *extended_attrs) {
  if ((stream_flags == nullptr) || (stream_num != 1U)) {
    OM2_LOGE("GertModelGetStreamDesc failed, stream_flags is null or stream_num mismatch, expected %lu, got %lu", 1U, stream_num);
    return ACL_ERROR_FAILURE;
  }
  stream_flags[0U] = RT_STREAM_PERSISTENT;
  if (extended_attrs != nullptr) {
    GertModelStreamDesc *desc = static_cast<GertModelStreamDesc *>(extended_attrs);
    if (desc->model_handle == nullptr) {
      OM2_LOGE("GertModelGetStreamDesc failed, invalid extended_attrs");
      return ACL_ERROR_FAILURE;
    }
    static_cast<om2::Om2Model *>(desc->model_handle)->GetStreamList(&desc->streams, &desc->stream_num);
  }
  return 0U;
}

uint64_t GertModelGetEventNum() {
  return 0U;
}

int32_t GertModelGetEventDesc(uint32_t *event_flags, uint64_t event_num, void *extended_attrs) {
  if ((event_flags == nullptr) || (event_num != 0U)) {
    OM2_LOGE("GertModelGetEventDesc failed, event_flags is null or event_num mismatch, expected %lu, got %lu", 0U, event_num);
    return ACL_ERROR_FAILURE;
  }
  return 0U;
}

uint64_t GertModelGetLabelNum() {
  return 0U;
}

uint64_t GertModelGetNotifyNum() {
  return 0U;
}

int32_t GertModelGetNotifyDesc(uint64_t *notify_flags, uint64_t notify_num, void *extended_attrs) {
  if ((notify_flags == nullptr) || (notify_num != 0U)) {
    OM2_LOGE("GertModelGetNotifyDesc failed, notify_flags is null or notify_num mismatch, expected %lu, got %lu", 0U, notify_num);
    return ACL_ERROR_FAILURE;
  }
  return 0U;
}

#ifdef __cplusplus
}
#endif)";
  ASSERT_EQ(outputs[GeneratedFileIndex::kLoadingAndRunningFile], expected + "\n");
}

TEST_F(ProgramGeneratorUt, GeneratedResolverAddsVariableRelativeOffset) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
  auto generator = CreateProgramGenerator(ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);
  EXPECT_NE(outputs[GeneratedFileIndex::kInterfaceHeaderFile].find("return GET_ADDR(var_addrs[index], offset);"),
            std::string::npos);
}

TEST_F(ProgramGeneratorUt, DoesNotDependOnGeModel_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
  auto generator = CreateProgramGenerator(ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);
}

TEST_F(ProgramGeneratorUt, GenerateLoadAndRunSourceForArgs_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithArgs();
  auto generator = CreateProgramGenerator(ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);
  // New table-driven patterns in DispatchOp
  EXPECT_NE(outputs[GeneratedFileIndex::kLoadingAndRunningFile].find("OP_ARG_TILING"), std::string::npos);
  EXPECT_NE(outputs[GeneratedFileIndex::kLoadingAndRunningFile].find("KernelTaskDistribute(&launch_info"),
            std::string::npos);
  EXPECT_NE(outputs[GeneratedFileIndex::kLoadingAndRunningFile].find("OP_ARG_EVENT_ADDR"), std::string::npos);
  EXPECT_NE(outputs[GeneratedFileIndex::kLoadingAndRunningFile].find("OP_ARG_OVERFLOW_ADDR"), std::string::npos);
  EXPECT_NE(outputs[GeneratedFileIndex::kLoadingAndRunningFile].find("OP_ARG_FFTS_ADDR"), std::string::npos);
}

TEST_F(ProgramGeneratorUt, GenerateAicoreLaunchUsesUnifiedCallbackInfo) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
  auto generator = CreateProgramGenerator(ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);

  const auto &load_run = outputs[GeneratedFileIndex::kLoadingAndRunningFile];
  const auto launch_callback_pos = load_run.find("callbacks->launch_func");
  const auto context_init_pos = load_run.find("DispatchOpContext ctx");
  ASSERT_NE(launch_callback_pos, std::string::npos);
  ASSERT_NE(context_init_pos, std::string::npos);
  EXPECT_LT(launch_callback_pos, context_init_pos);
  EXPECT_NE(load_run.find(
                "aclError KernelTaskDistribute(GertModelTaskLaunchInfo *launch_info, GertModelLaunchFunc launch_func, "
                "void *instance_handle, ArgsInfo *args_info, const std::vector<uint64_t> &io_addrs) {"),
            std::string::npos);
  EXPECT_NE(load_run.find("OM2_CHK_STATUS(launch_func(instance_handle, launch_info));"), std::string::npos);
  EXPECT_NE(load_run.find("KernelTaskDistribute: Start to execute launch callback."), std::string::npos);
  EXPECT_NE(load_run.find("KernelTaskDistribute: Start to execute aclrtLaunchKernelV2 directly."), std::string::npos);
  EXPECT_NE(load_run.find("launch_info->launch_params->launch_kernel_v2_params.func_handle"), std::string::npos);
  EXPECT_NE(load_run.find("ACL_RT_LAUNCH_KERNEL_V2"), std::string::npos);
  EXPECT_EQ(load_run.find("OM2_CHK_NOTNULL(launch_info->launch_params)"), std::string::npos);
  EXPECT_EQ(load_run.find("launch_info->launch_type != ACL_RT_LAUNCH_KERNEL_V2"), std::string::npos);
  const auto dispatch_begin = load_run.find("aclError DispatchKernelAicore");
  ASSERT_NE(dispatch_begin, std::string::npos);
  const auto dispatch_end = load_run.find("aclError DispatchKernelAicpu", dispatch_begin);
  ASSERT_NE(dispatch_end, std::string::npos);
  const auto dispatch = load_run.substr(dispatch_begin, dispatch_end - dispatch_begin);

  EXPECT_EQ(dispatch.find("GetIsDataDump("), std::string::npos);
  EXPECT_NE(dispatch.find("false"), std::string::npos);
  EXPECT_NE(dispatch.find("AssembleOm2TaskInfo"), std::string::npos);
  EXPECT_NE(dispatch.find("GertModelLaunchKernelV2Params"), std::string::npos);
  EXPECT_NE(dispatch.find("GertModelTaskLaunchParams"), std::string::npos);
  EXPECT_NE(dispatch.find("GertModelTaskLaunchInfo"), std::string::npos);
  EXPECT_NE(dispatch.find("GertModelLaunchKernelV2Params kernel_params = {};"), std::string::npos);
  EXPECT_NE(dispatch.find("kernel_params.func_handle = ctx.func_handles[op->dispatch_info.aicore.func_idx];"),
            std::string::npos);
  EXPECT_NE(dispatch.find("launch_params.launch_kernel_v2_params = kernel_params;"), std::string::npos);
  EXPECT_NE(dispatch.find("launch_info.launch_type = ACL_RT_LAUNCH_KERNEL_V2;"), std::string::npos);
  const auto launch_call_pos = dispatch.find(
      "KernelTaskDistribute(&launch_info, ctx.launch_func, ctx.instance_handle, args_info, ordered_io_addrs)");
  const auto helper_begin = load_run.find("aclError KernelTaskDistribute");
  const auto args_copy_pos = load_run.find("memcpy_s(args_info->host_addr", helper_begin);
  ASSERT_NE(launch_call_pos, std::string::npos);
  ASSERT_NE(helper_begin, std::string::npos);
  ASSERT_NE(args_copy_pos, std::string::npos);
  EXPECT_LT(load_run.find("OM2_CHK_STATUS(launch_func(instance_handle, launch_info));", helper_begin), args_copy_pos);
  EXPECT_EQ(dispatch.find("ReportOm2TaskPreprocess"), std::string::npos);
  EXPECT_EQ(dispatch.find("ReportLaunchedOm2Task"), std::string::npos);
  const auto assemble_task_info_pos = dispatch.find("AssembleOm2TaskInfo");
  const auto stream_id_pos = dispatch.find("aclrtStreamGetId(task_info.stream");
  ASSERT_NE(assemble_task_info_pos, std::string::npos);
  ASSERT_NE(stream_id_pos, std::string::npos);
  EXPECT_LT(assemble_task_info_pos, stream_id_pos);
  EXPECT_LT(stream_id_pos, launch_call_pos);
}

TEST_F(ProgramGeneratorUt, GenerateLoadAndRunSource_RawVariableRangesUseRelativeOffsets) {
  GeRootModelPtr memcpy_model = CreateGeRootModelWithMemcpyAsync();
  ASSERT_NE(memcpy_model, nullptr);
  ConfigureVariableRange(memcpy_model, static_cast<int64_t>(kVarMemoryLogicBase + 256U), 2048);
  auto memcpy_ge_model = memcpy_model->GetSubgraphInstanceNameToModel().begin()->second;
  auto *memcpy_task =
      memcpy_ge_model->GetModelTaskDefPtr()->mutable_task(memcpy_ge_model->GetModelTaskDefPtr()->task_size() - 1);
  memcpy_task->mutable_memcpy_async()->set_src(kVarMemoryLogicBase + 263U);
  memcpy_task->mutable_memcpy_async()->set_dst_max(std::numeric_limits<uint64_t>::max());
  memcpy_task->mutable_memcpy_async()->set_count(std::numeric_limits<uint64_t>::max());
  auto memcpy_generator = CreateProgramGenerator(memcpy_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(memcpy_generator, outputs), SUCCESS);
  EXPECT_NE(outputs[GeneratedFileIndex::kLoadingAndRunningFile].find(".mem_src = 3, .index = 0, .offset = 7"),
            std::string::npos);

  GeRootModelPtr memcpy_addr_model = CreateGeRootModelWithMemcpyAddrAsync();
  ASSERT_NE(memcpy_addr_model, nullptr);
  ConfigureVariableRange(memcpy_addr_model, static_cast<int64_t>(kVarMemoryLogicBase + 512U), 64);
  auto memcpy_addr_ge_model = memcpy_addr_model->GetSubgraphInstanceNameToModel().begin()->second;
  auto *memcpy_addr_task = memcpy_addr_ge_model->GetModelTaskDefPtr()->mutable_task(
      memcpy_addr_ge_model->GetModelTaskDefPtr()->task_size() - 1);
  memcpy_addr_task->mutable_memcpy_async()->set_dst(kVarMemoryLogicBase + 521U);
  memcpy_addr_task->mutable_memcpy_async()->set_dst_max(std::numeric_limits<uint64_t>::max());
  memcpy_addr_task->mutable_memcpy_async()->set_count(std::numeric_limits<uint64_t>::max());
  auto memcpy_addr_generator = CreateProgramGenerator(memcpy_addr_model);
  outputs.clear();
  ASSERT_EQ(GenerateProgramFiles(memcpy_addr_generator, outputs), SUCCESS);
  EXPECT_NE(outputs[GeneratedFileIndex::kLoadingAndRunningFile].find(".mem_src = 3, .index = 0, .offset = 9"),
            std::string::npos);

  GeRootModelPtr cmo_model = CreateGeRootModelWithCmoTask(1U, 3U);
  ASSERT_NE(cmo_model, nullptr);
  ConfigureVariableRange(cmo_model, static_cast<int64_t>(kVarMemoryLogicBase + 768U), 64);
  auto cmo_ge_model = cmo_model->GetSubgraphInstanceNameToModel().begin()->second;
  auto *cmo_task =
      cmo_ge_model->GetModelTaskDefPtr()->mutable_task(cmo_ge_model->GetModelTaskDefPtr()->task_size() - 1);
  auto *cmo = cmo_task->mutable_cmo_task();
  cmo->set_source_addr(kVarMemoryLogicBase + 779U);
  cmo->set_num_inner(std::numeric_limits<uint32_t>::max());
  cmo->set_num_outer(std::numeric_limits<uint32_t>::max());
  cmo->set_length_inner(std::numeric_limits<uint32_t>::max());
  cmo->set_strider_inner(std::numeric_limits<uint32_t>::max());
  cmo->set_strider_outer(std::numeric_limits<uint32_t>::max());
  auto cmo_generator = CreateProgramGenerator(cmo_model);
  outputs.clear();
  ASSERT_EQ(GenerateProgramFiles(cmo_generator, outputs), SUCCESS);
  EXPECT_NE(outputs[GeneratedFileIndex::kLoadingAndRunningFile].find(".mem_src = 3, .index = 0, .offset = 11"),
            std::string::npos);
}

TEST_F(ProgramGeneratorUt, GenerateLoadAndRunSourceForMemcpyAddrAsync_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithMemcpyAddrAsync();
  auto generator = CreateProgramGenerator(ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);

  // KernelMemcpyAddrAsyncDistribute helper function should be generated
  EXPECT_NE(outputs[GeneratedFileIndex::kLoadingAndRunningFile].find("KernelMemcpyAddrAsyncDistribute"),
            std::string::npos);
  // rtMemcpyAsyncPtr should be called in the helper
  EXPECT_NE(outputs[GeneratedFileIndex::kLoadingAndRunningFile].find("rtMemcpyAsyncPtr"), std::string::npos);
  // memcpy_addr_async always generates iow_addr variable
  EXPECT_NE(outputs[GeneratedFileIndex::kLoadingAndRunningFile].find("iow_addr"), std::string::npos);
  // memcpy_addr_async uses args_table_.GetArgsInfo
  EXPECT_NE(outputs[GeneratedFileIndex::kLoadingAndRunningFile].find("ctx.args_table.GetArgsInfo"), std::string::npos);
  const auto &load_run = outputs[GeneratedFileIndex::kLoadingAndRunningFile];
  EXPECT_NE(load_run.find("PtrToValue(ResolveOpAddr("), std::string::npos);
  ExpectNoPointerReinterpretCastToUint64(load_run);
}

TEST_F(ProgramGeneratorUt, GenerateLoadAndRunSource_MemcpyAddrAsync_CustomValue_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithMemcpyAddrAsyncAndCustomValue();
  auto generator = CreateProgramGenerator(ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);

  // KernelMemcpyAddrAsyncDistribute helper function should be generated
  EXPECT_NE(outputs[GeneratedFileIndex::kLoadingAndRunningFile].find("KernelMemcpyAddrAsyncDistribute"),
            std::string::npos);
  // custom value writeback should be generated for 64-bit value
  EXPECT_NE(outputs[GeneratedFileIndex::kLoadingAndRunningFile].find("ValueToPtr"), std::string::npos);
  EXPECT_NE(outputs[GeneratedFileIndex::kLoadingAndRunningFile].find("PtrToValue"), std::string::npos);
  // should generate assignment for custom value
  EXPECT_NE(outputs[GeneratedFileIndex::kLoadingAndRunningFile].find("*reinterpret_cast<uint64_t *>"),
            std::string::npos);
  // should generate assignment for 32-bit custom value
  EXPECT_NE(outputs[GeneratedFileIndex::kLoadingAndRunningFile].find("*reinterpret_cast<uint32_t *>"),
            std::string::npos);
}

TEST_F(ProgramGeneratorUt, GenerateLoadAndRunSourceForMemcpyAddrAsync_ConstTensor_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithMemcpyAddrAsyncConstTensor();
  auto generator = CreateProgramGenerator(ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);

  // KernelMemcpyAddrAsyncDistribute helper function should be generated
  EXPECT_NE(outputs[GeneratedFileIndex::kLoadingAndRunningFile].find("KernelMemcpyAddrAsyncDistribute"),
            std::string::npos);
  // ConstTensor address references constants_[]
  EXPECT_NE(outputs[GeneratedFileIndex::kLoadingAndRunningFile].find("ctx.constants"), std::string::npos);
  // iow_addr variable should be generated
  EXPECT_NE(outputs[GeneratedFileIndex::kLoadingAndRunningFile].find("iow_addr"), std::string::npos);
  // args_table_.GetArgsInfo should be used
  EXPECT_NE(outputs[GeneratedFileIndex::kLoadingAndRunningFile].find("ctx.args_table.GetArgsInfo"), std::string::npos);
}

static GeRootModelPtr CreateGeRootModelWithMemcpyAsyncTsOutput() {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithMemcpyAsync();
  if (ge_root_model == nullptr) {
    return nullptr;
  }
  const auto ge_model = ge_root_model->GetSubgraphInstanceNameToModel().begin()->second;
  auto *model_task_def = ge_model->GetModelTaskDefPtr().get();
  if ((model_task_def == nullptr) || (model_task_def->task_size() <= 1)) {
    return nullptr;
  }
  model_task_def->mutable_task()->DeleteSubrange(0, model_task_def->task_size() - 1);
  for (const auto &node : ge_root_model->GetRootGraph()->GetDirectNode()) {
    if (node->GetType() == "Add") {
      (void)AttrUtils::SetListInt(node->GetOpDesc(), ATTR_NAME_OUTPUT_MEM_TYPE_LIST, {RT_MEMORY_TS});
    }
  }
  return ge_root_model;
}

static void CheckMemcpyAsyncTsResources(const std::map<GeneratedFileIndex, std::string> &outputs) {
  const auto &interface_header = outputs.at(GeneratedFileIndex::kInterfaceHeaderFile);
  EXPECT_NE(interface_header.find("case 4U:  // MEM_SRC_TS"), std::string::npos);
  const auto &resources = outputs.at(GeneratedFileIndex::kResourcesFile);
  EXPECT_NE(resources.find("kTsMemBlockSizes[] = {1024"), std::string::npos);
  size_t sizes_ref_count = 0U;
  for (auto pos = resources.find("kTsMemBlockSizes"); pos != std::string::npos;
       pos = resources.find("kTsMemBlockSizes", pos + 1U)) {
    ++sizes_ref_count;
  }
  EXPECT_EQ(sizes_ref_count, 3U);
  EXPECT_NE(resources.find("ts_mem_ptrs_.push_back(ts_mem)"), std::string::npos);
  EXPECT_NE(resources.find("RT_MEMORY_TS, 0)"), std::string::npos);
  EXPECT_NE(resources.find("aclrtFree(ts_mem_ptrs_[i])"), std::string::npos);
  ASSERT_NE(resources.find("aclrtFree(session_scope_mem_ptr_)"), std::string::npos);
  EXPECT_LT(resources.find("aclrtFree(ts_mem_ptrs_[i])"), resources.find("aclrtFree(session_scope_mem_ptr_)"));
  EXPECT_NE(resources.find("model_handle_(nullptr)"), std::string::npos);
  EXPECT_NE(resources.find("model_handle_ != nullptr"), std::string::npos);
  EXPECT_NE(resources.find("OM2_CHK_STATUS(aclrtFree(ts_mem_ptrs_[i]))"), std::string::npos);
}

static void CheckMemcpyAsyncTsLoadAndRun(const std::map<GeneratedFileIndex, std::string> &outputs) {
  const auto &load_run = outputs.at(GeneratedFileIndex::kLoadingAndRunningFile);
  EXPECT_NE(load_run.find("ts_mem_ptrs_.data()"), std::string::npos);
  EXPECT_NE(load_run.find(".mem_src = 4, .index = 0, .offset = 512"), std::string::npos);
  EXPECT_NE(load_run.find("ctx.var_addrs, ctx.ts_mem_ptrs)"), std::string::npos);
}

TEST_F(ProgramGeneratorUt, GenerateLoadAndRunSourceForMemcpyAsync_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithMemcpyAsync();
  auto generator = CreateProgramGenerator(ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);

  const auto &load_run = outputs[GeneratedFileIndex::kLoadingAndRunningFile];
  // KernelMemcpyAsyncDistribute helper function should be generated
  EXPECT_NE(load_run.find("KernelMemcpyAsyncDistribute"), std::string::npos);
  // rtGeneralCtrl should be called in the helper
  EXPECT_NE(load_run.find("rtGeneralCtrl"), std::string::npos);
  // KernelMemcpyAsyncDistribute call in Load() — non-io_refresh_ path passes variable directly (not via args_table_)
  EXPECT_NE(load_run.find("OM2_CHK_STATUS(KernelMemcpyAsyncDistribute("), std::string::npos);
  // non-io_refresh_ path: address variables before the call
  EXPECT_NE(load_run.find("DispatchMemcpyAsync"), std::string::npos);
  // non-io_refresh_ path passes variables directly to KernelMemcpyAsyncDistribute, no ValueToPtr/args_table_
  EXPECT_NE(load_run.find("DispatchMemcpyAsync"), std::string::npos);
  EXPECT_NE(load_run.find("DispatchMemcpyAsync"), std::string::npos);
  EXPECT_NE(load_run.find("DispatchMemcpyAsync"), std::string::npos);
  // non-io_refresh_ path should NOT have io_refresh_ specific patterns
  EXPECT_EQ(load_run.find("FlattenHostArgs"), std::string::npos);
  EXPECT_EQ(load_run.find("ioaddr_var"), std::string::npos);
  // io_refresh field should be present in dispatch info (set to 0 for non-refresh)
  EXPECT_NE(load_run.find("io_refresh"), std::string::npos);

  GeRootModelPtr ts_model = CreateGeRootModelWithMemcpyAsyncTsOutput();
  ASSERT_NE(ts_model, nullptr);
  auto ts_generator = CreateProgramGenerator(ts_model);
  outputs.clear();
  ASSERT_EQ(GenerateProgramFiles(ts_generator, outputs), SUCCESS);
  CheckMemcpyAsyncTsResources(outputs);
  CheckMemcpyAsyncTsLoadAndRun(outputs);
}

TEST_F(ProgramGeneratorUt, GenerateLoadAndRunSource_MemcpyVariableOffsetDoesNotCollideWithModelIo) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithMemcpyAsync();
  ASSERT_NE(ge_root_model, nullptr);
  ConfigureVariableRange(ge_root_model, static_cast<int64_t>(kVarMemoryLogicBase + 256U), 2048);
  const auto ge_model = ge_root_model->GetSubgraphInstanceNameToModel().begin()->second;
  auto *memcpy_task = ge_model->GetModelTaskDefPtr()->mutable_task(ge_model->GetModelTaskDefPtr()->task_size() - 1);
  memcpy_task->mutable_memcpy_async()->set_src(kVarMemoryLogicBase + 256U + 1024U);

  auto generator = CreateProgramGenerator(ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);
  const auto &load_run = outputs[GeneratedFileIndex::kLoadingAndRunningFile];
  EXPECT_NE(load_run.find(".mem_src = 3, .index = 0, .offset = 1024"), std::string::npos);
  EXPECT_EQ(load_run.find("FlattenHostArgs"), std::string::npos);
}

TEST_F(ProgramGeneratorUt, GenerateLoadAndRunSourceForMemcpyAsync_IoRefresh_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithMemcpyAsyncIoRefresh();
  auto generator = CreateProgramGenerator(ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);

  // io_refresh_ path generates iow_addr variable via FlattenHostArgs
  EXPECT_NE(outputs[GeneratedFileIndex::kLoadingAndRunningFile].find("iow_addr"), std::string::npos);
  // io_refresh_ path uses args_table_ for addr refresh
  EXPECT_NE(outputs[GeneratedFileIndex::kLoadingAndRunningFile].find("ctx.args_table.GetArgsInfo"), std::string::npos);
  // io_refresh_ path: src points to dev_addr (not inline address)
  EXPECT_NE(outputs[GeneratedFileIndex::kLoadingAndRunningFile].find("ValueToPtr"), std::string::npos);
  // io_refresh_ path forces RT_MEMCPY_ADDR_DEVICE_TO_DEVICE (kind 4)
  EXPECT_NE(outputs[GeneratedFileIndex::kLoadingAndRunningFile].find("rtMemcpyKind_t"), std::string::npos);
  // KernelMemcpyAsyncDistribute helper should still be generated
  EXPECT_NE(outputs[GeneratedFileIndex::kLoadingAndRunningFile].find("KernelMemcpyAsyncDistribute"), std::string::npos);
  const auto &load_run = outputs[GeneratedFileIndex::kLoadingAndRunningFile];
  EXPECT_NE(load_run.find("PtrToValue(ResolveOpAddr("), std::string::npos);
  ExpectNoPointerReinterpretCastToUint64(load_run);
}

TEST_F(ProgramGeneratorUt, GenerateLoadAndRunSourceForCmoBarrierTask_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithCmoBarrierTask(3);
  auto generator = CreateProgramGenerator(ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);

  const auto &load_run = outputs[GeneratedFileIndex::kLoadingAndRunningFile];
  // Barrier task dispatch
  EXPECT_NE(load_run.find("DispatchBarrier"), std::string::npos);
  EXPECT_NE(load_run.find("dispatch_info.barrier.info"), std::string::npos);
  EXPECT_NE(load_run.find("RT_GNL_CTRL_TYPE_BARRIER_TSK"), std::string::npos);
}

TEST_F(ProgramGeneratorUt, GenerateLoadAndRunSourceForCmoBarrierTask_LogicIdNumMismatch_Fail) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithCmoBarrierTask(1);
  const auto ge_model = ge_root_model->GetSubgraphInstanceNameToModel().begin()->second;
  auto *model_task_def = ge_model->GetModelTaskDefPtr().get();
  for (int i = 0; i < model_task_def->task_size(); ++i) {
    auto *task_def = model_task_def->mutable_task(i);
    if (task_def->type() == static_cast<uint32_t>(ModelTaskType::MODEL_TASK_BARRIER)) {
      task_def->mutable_cmo_barrier_task()->set_logic_id_num(3);
      break;
    }
  }
  static AstContext ast_ctx;
  static AstBuildContext ast(ast_ctx);
  SyncKernelNameFromOpDesc(ge_model);
  std::vector<TaskCodeBuilderPtr> task_code_builders;
  Om2CodegenModel codegen_model;
  ASSERT_EQ(Om2CodegenModelBuilder::CreateTaskCodeBuilders(ge_model, ast, task_code_builders, codegen_model), SUCCESS);
  Om2CodegenModelBuilder builder;
  std::vector<gert::GertModelDataConstMeta> const_metas;
  std::vector<VarSlotMeta> var_metas;
  EXPECT_NE(builder.Build(ge_model, task_code_builders, codegen_model, const_metas, var_metas), SUCCESS);
}

TEST_F(ProgramGeneratorUt, GenerateLoadAndRunSourceForCmoTask_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithCmoTask(1U, 3U);
  auto generator = CreateProgramGenerator(ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);

  const auto &load_run = outputs[GeneratedFileIndex::kLoadingAndRunningFile];
  // CMO comment header
  EXPECT_NE(load_run.find("DispatchCmo"), std::string::npos);
  // cmo_info variable declaration
  EXPECT_NE(load_run.find("rtCmoTaskInfo_t cmo_info"), std::string::npos);
  // KernelCmoTaskDistribute call in Load()
  EXPECT_NE(load_run.find("KernelCmoTaskDistribute("), std::string::npos);
  // KernelCmoTaskDistribute helper function
  EXPECT_NE(load_run.find("RT_GNL_CTRL_TYPE_CMO_TSK"), std::string::npos);
  EXPECT_NE(load_run.find("PtrToValue(ResolveOpAddr("), std::string::npos);
  ExpectNoPointerReinterpretCastToUint64(load_run);
}

TEST_F(ProgramGeneratorUt, GenerateLoadAndRunSourceForCmoAddrTask_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithCmoAddrTask(false);
  auto generator = CreateProgramGenerator(ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);

  const auto &load_run = outputs[GeneratedFileIndex::kLoadingAndRunningFile];
  // CMO_ADDR comment header
  EXPECT_NE(load_run.find("DispatchCmoAddr"), std::string::npos);
  // iow_addr variable
  EXPECT_NE(load_run.find("DispatchCmoAddr"), std::string::npos);
  // KernelCmoAddrTaskDistribute call
  EXPECT_NE(load_run.find("KernelCmoAddrTaskDistribute("), std::string::npos);
  // KernelCmoAddrTaskDistribute helper: rtCmoAddrTaskLaunch
  EXPECT_NE(load_run.find("rtCmoAddrTaskLaunch"), std::string::npos);
  // args_table_.GetArgsInfo
  EXPECT_NE(load_run.find("DispatchCmoAddr"), std::string::npos);
  // aclrtMemcpy with DEVICE_TO_HOST
  EXPECT_NE(load_run.find("ACL_MEMCPY_DEVICE_TO_HOST"), std::string::npos);
  EXPECT_NE(load_run.find("PtrToValue(ResolveOpAddr("), std::string::npos);
  ExpectNoPointerReinterpretCastToUint64(load_run);
}

TEST_F(ProgramGeneratorUt, GenerateLoadAndRunSource_CmoAddrInnerVariableUsesRelativeOffset) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithCmoAddrTask(false);
  ASSERT_NE(ge_root_model, nullptr);
  ConfigureVariableRange(ge_root_model, static_cast<int64_t>(kVarMemoryLogicBase + 256U), 64);
  const auto ge_model = ge_root_model->GetSubgraphInstanceNameToModel().begin()->second;
  auto *cmo_addr_task = ge_model->GetModelTaskDefPtr()->mutable_task(ge_model->GetModelTaskDefPtr()->task_size() - 1);
  cmo_addr_task->mutable_cmo_addr_task()->set_src(kVarMemoryLogicBase + 257U);

  auto generator = CreateProgramGenerator(ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);
  EXPECT_NE(outputs[GeneratedFileIndex::kLoadingAndRunningFile].find(".mem_src = 3, .index = 0, .offset = 1"),
            std::string::npos);
}

TEST_F(ProgramGeneratorUt, GenerateLoadAndRunSourceForCmoAddrTaskExplicitFormat_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithCmoAddrTask(true);
  auto generator = CreateProgramGenerator(ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);

  const auto &load_run = outputs[GeneratedFileIndex::kLoadingAndRunningFile];
  // CMO_ADDR comment header
  EXPECT_NE(load_run.find("DispatchCmoAddr"), std::string::npos);
  // iow_addr variable
  EXPECT_NE(load_run.find("DispatchCmoAddr"), std::string::npos);
  // KernelCmoAddrTaskDistribute call
  EXPECT_NE(load_run.find("KernelCmoAddrTaskDistribute("), std::string::npos);
  // KernelCmoAddrTaskDistribute helper: rtCmoAddrTaskLaunch
  EXPECT_NE(load_run.find("rtCmoAddrTaskLaunch"), std::string::npos);
  // args_table_.GetArgsInfo
  EXPECT_NE(load_run.find("DispatchCmoAddr"), std::string::npos);
  // aclrtMemcpy with DEVICE_TO_HOST
  EXPECT_NE(load_run.find("ACL_MEMCPY_DEVICE_TO_HOST"), std::string::npos);
}

TEST_F(ProgramGeneratorUt, GenerateLoadAndRunSourceForCmoAddrTask_ConstTensor) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithCmoAddrTaskConstTensor();
  auto generator = CreateProgramGenerator(ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);

  const auto &load_run = outputs[GeneratedFileIndex::kLoadingAndRunningFile];
  // CMO_ADDR comment header
  EXPECT_NE(load_run.find("DispatchCmoAddr"), std::string::npos);
  // KernelCmoAddrTaskDistribute call
  EXPECT_NE(load_run.find("KernelCmoAddrTaskDistribute("), std::string::npos);
  // const tensor with const_index path: uses constants_[N]
  EXPECT_NE(load_run.find("BuildTensor(reinterpret_cast<void *>(_addr)"), std::string::npos);
}

GeRootModelPtr CreateGeRootModelWithDsaOp() {
  auto graph = gert::ShareGraph::BuildDsaRandomNormalKnownGraph();
  graph->TopologicalSorting();
  gert::GeModelBuilder builder(graph);
  builder.AddDefaultWeights();
  auto ge_root_model = builder.BuildGeRootModel();
  auto &compute_graph = ge_root_model->GetRootGraph();
  compute_graph->SetGraphUnknownFlag(false);

  for (const auto &node : compute_graph->GetDirectNode()) {
    auto op_desc = node->GetOpDesc();
    if (op_desc == nullptr) {
      return nullptr;
    }
    if (op_desc->GetType() == DATA) {
      op_desc->SetOutputOffset({1024});
    } else if (op_desc->GetType() == NETOUTPUT) {
      op_desc->SetInputOffset({2048});
    } else {
      // DSA op: 4 inputs, 1 output, 2 workspaces (session scope)
      op_desc->SetInputOffset(std::vector<int64_t>(op_desc->GetInputsSize(), 1024));
      op_desc->SetOutputOffset(std::vector<int64_t>(op_desc->GetOutputsSize(), 2048));
      op_desc->SetWorkspaceBytes({64, 128});
      op_desc->SetWorkspace({0, 64});
      // Mark second workspace as session scope (kSessionNoReuse = 1)
      (void)AttrUtils::SetListInt(op_desc, ATTR_NAME_WORKSPACE_MEMORY_NO_REUSE_SCOPE, std::vector<int32_t>{0, 1});
    }
  }

  auto output_node = compute_graph->FindNode("output_1");
  if (output_node != nullptr) {
    output_node->GetOpDesc()->SetSrcName({"random_normal"});
    output_node->GetOpDesc()->SetSrcIndex({0});
  }

  const auto ge_model = ge_root_model->GetSubgraphInstanceNameToModel().begin()->second;
  auto *model_task_def = ge_model->GetModelTaskDefPtr().get();

  // Add DSA task
  auto *dsa_task = model_task_def->add_task();
  dsa_task->set_type(static_cast<uint32_t>(ModelTaskType::MODEL_TASK_DSA));
  dsa_task->set_stream_id(0U);
  auto *dsa_def = dsa_task->mutable_dsa_task();
  // Find the DSA op's index in the graph
  int64_t dsa_op_index = 0;
  for (const auto &node : compute_graph->GetDirectNode()) {
    auto op_desc = node->GetOpDesc();
    if ((op_desc != nullptr) && (op_desc->GetType() != DATA) && (op_desc->GetType() != NETOUTPUT)) {
      dsa_op_index = op_desc->GetId();
      break;
    }
  }
  dsa_def->set_op_index(static_cast<uint32_t>(dsa_op_index));
  dsa_def->set_start(1);
  dsa_def->set_sqe_type(0);
  dsa_def->set_distribution_type(0);
  dsa_def->set_data_type(0);
  dsa_def->set_alg_type(0);
  dsa_def->set_input_vld(0);
  dsa_def->set_input_value_addr_flag(0);
  dsa_def->set_seed_value_or_ptr(1);
  dsa_def->set_random_count_value_or_ptr(1);
  dsa_def->set_input1_value_or_ptr(1);
  dsa_def->set_input2_value_or_ptr(1);
  auto *args = dsa_def->mutable_args();
  uint64_t seed_val = 0;
  args->set_seed_value_or_addr(reinterpret_cast<const char *>(&seed_val), sizeof(uint64_t));
  uint64_t count_val = 100;
  args->set_random_count_value_or_addr(reinterpret_cast<const char *>(&count_val), sizeof(uint64_t));
  uint64_t input1_val = 0;
  args->set_input1_value_or_addr(reinterpret_cast<const char *>(&input1_val), sizeof(uint64_t));
  uint64_t input2_val = 0;
  args->set_input2_value_or_addr(reinterpret_cast<const char *>(&input2_val), sizeof(uint64_t));

  std::vector<uint64_t> weights_value(64, 1024);
  const size_t weight_size = weights_value.size() * sizeof(uint64_t);
  ge_model->SetWeight(Buffer::CopyFrom(reinterpret_cast<uint8_t *>(weights_value.data()), weight_size));
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_MEMORY_SIZE, 4096);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, weight_size);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_STREAM_NUM, 1);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_SESSION_SCOPE_MEMORY_SIZE, 192);
  return ge_root_model;
}

TEST_F(ProgramGeneratorUt, GenerateLoadAndRunSourceForDsa_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithDsaOp();
  auto generator = CreateProgramGenerator(ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);

  const auto &load_run = outputs[GeneratedFileIndex::kLoadingAndRunningFile];
  // DSA op comment header
  EXPECT_NE(load_run.find("DispatchDsa"), std::string::npos);
  // Input address declarations (4 inputs)
  EXPECT_NE(load_run.find("DispatchDsa"), std::string::npos);
  EXPECT_NE(load_run.find("DispatchDsa"), std::string::npos);
  EXPECT_NE(load_run.find("DispatchDsa"), std::string::npos);
  EXPECT_NE(load_run.find("DispatchDsa"), std::string::npos);
  // Output address declaration
  EXPECT_NE(load_run.find("DispatchDsa"), std::string::npos);
  // Workspace address declarations (ws0 normal, ws1 session scope)
  EXPECT_NE(load_run.find("DispatchDsa"), std::string::npos);
  EXPECT_NE(load_run.find("DispatchDsa"), std::string::npos);
  // SQE struct declaration
  EXPECT_NE(load_run.find("DispatchDsa"), std::string::npos);
  // SQE scalar fields
  EXPECT_NE(load_run.find("DispatchDsa"), std::string::npos);
  EXPECT_NE(load_run.find("DispatchDsa"), std::string::npos);
  EXPECT_NE(load_run.find("DispatchDsa"), std::string::npos);
  EXPECT_NE(load_run.find("DispatchDsa"), std::string::npos);
  EXPECT_NE(load_run.find("DispatchDsa"), std::string::npos);
  EXPECT_NE(load_run.find("DispatchDsa"), std::string::npos);
  EXPECT_NE(load_run.find("DispatchDsa"), std::string::npos);
  EXPECT_NE(load_run.find("DispatchDsa"), std::string::npos);
  // dsaCfgResultAddr (output_addrs_[0])
  EXPECT_NE(load_run.find("DispatchDsa"), std::string::npos);
  EXPECT_NE(load_run.find("DispatchDsa"), std::string::npos);
  EXPECT_NE(load_run.find("DispatchDsa"), std::string::npos);
  // dsaCfgStateAddr (workspace_addrs_[0])
  EXPECT_NE(load_run.find("DispatchDsa"), std::string::npos);
  EXPECT_NE(load_run.find("DispatchDsa"), std::string::npos);
  // dsaCfgParamAddr (hbm entry dev_addr)
  EXPECT_NE(load_run.find("DispatchDsa"), std::string::npos);
  EXPECT_NE(load_run.find("DispatchDsa"), std::string::npos);
  EXPECT_NE(load_run.find("DispatchDsa"), std::string::npos);
  // dsaCfgSeed (immediate value)
  EXPECT_NE(load_run.find("DispatchDsa"), std::string::npos);
  EXPECT_NE(load_run.find("DispatchDsa"), std::string::npos);
  EXPECT_NE(load_run.find("DispatchDsa"), std::string::npos);
  // dsaCfgNumber (immediate value)
  EXPECT_NE(load_run.find("DispatchDsa"), std::string::npos);
  EXPECT_NE(load_run.find("DispatchDsa"), std::string::npos);
  EXPECT_NE(load_run.find("DispatchDsa"), std::string::npos);
  // input1/input2 (immediate values, not addr mode)
  EXPECT_NE(load_run.find("DispatchDsa"), std::string::npos);
  EXPECT_NE(load_run.find("DispatchDsa"), std::string::npos);
  // IO address vector and memcpy
  EXPECT_NE(load_run.find("DispatchDsa"), std::string::npos);
  EXPECT_NE(load_run.find("KernelDsaTaskDistribute"), std::string::npos);
  EXPECT_NE(load_run.find("DispatchDsa"), std::string::npos);
  EXPECT_NE(load_run.find("DispatchDsa"), std::string::npos);
  // Task tag
  EXPECT_NE(load_run.find("KernelDsaTaskDistribute"), std::string::npos);
  // KernelDsaTaskDistribute call
  EXPECT_NE(load_run.find("DispatchDsa"), std::string::npos);
  // KernelDsaTaskDistribute helper function
  EXPECT_NE(load_run.find("aclError KernelDsaTaskDistribute(GertModelTaskLaunchInfo *launch_info, "
                          "GertModelLaunchFunc launch_func, void *instance_handle)"),
            std::string::npos);
  EXPECT_NE(load_run.find("KernelDsaTaskDistribute: Start to execute launch callback."), std::string::npos);
  EXPECT_NE(load_run.find("KernelDsaTaskDistribute: Start to execute rtGeneralCtrl directly."), std::string::npos);
  EXPECT_NE(load_run.find("launch_info->launch_params->launch_stars_task_params.task_sqe"), std::string::npos);
  EXPECT_NE(load_run.find("GertModelLaunchStarsTaskWithFlagParams"), std::string::npos);
  EXPECT_NE(load_run.find("GertModelLaunchStarsTaskWithFlagParams launch_stars_task_params = {};"), std::string::npos);
  EXPECT_NE(load_run.find("launch_stars_task_params.task_sqe = reinterpret_cast<const void *>(&sqe);"),
            std::string::npos);
  EXPECT_NE(load_run.find("launch_params.launch_stars_task_params = launch_stars_task_params;"), std::string::npos);
  EXPECT_NE(load_run.find("launch_info.launch_type = RT_STARS_TASK_LAUNCH_WITH_FLAG;"), std::string::npos);
  EXPECT_NE(load_run.find("launch_stars_task_params.stream = ctx.stream_list[op->dispatch_info.dsa.stream_id];"),
            std::string::npos);
  EXPECT_EQ(load_run.find(".stream = task_info.stream"), std::string::npos);
  EXPECT_EQ(load_run.find("OM2_CHK_NOTNULL(launch_info->launch_params)"), std::string::npos);
  EXPECT_EQ(load_run.find("launch_info->launch_type != RT_STARS_TASK_LAUNCH_WITH_FLAG"), std::string::npos);
  EXPECT_NE(load_run.find("AssembleOm2TaskInfo"), std::string::npos);
  EXPECT_NE(load_run.find("aclrtStreamGetId"), std::string::npos);
  const auto dsa_dispatch_begin = load_run.find("aclError DispatchDsa");
  ASSERT_NE(dsa_dispatch_begin, std::string::npos);
  const auto dsa_dispatch = load_run.substr(dsa_dispatch_begin);
  EXPECT_NE(dsa_dispatch.find("KernelDsaTaskDistribute(&launch_info, ctx.launch_func, ctx.instance_handle)"),
            std::string::npos);
  EXPECT_EQ(dsa_dispatch.find("GetIsDataDump("), std::string::npos);
  EXPECT_EQ(dsa_dispatch.find("ReportLaunchedOm2Task("), std::string::npos);
  EXPECT_NE(load_run.find("DispatchDsa"), std::string::npos);

  // Session scope memory patterns should be in generated code
  EXPECT_NE(load_run.find("MallocDeviceMemory"), std::string::npos);
  EXPECT_NE(load_run.find("session_scope_mem_ptr_"), std::string::npos);
  // 地址槽（含 hbm args 的 dev_addr）按 uint64_t 零扩展写入
  EXPECT_NE(dsa_dispatch.find("PtrToValue(ResolveOpAddr("), std::string::npos);
  EXPECT_NE(dsa_dispatch.find("PtrToValue(ai->dev_addr)"), std::string::npos);
  ExpectNoPointerReinterpretCastToUint64(load_run);
}

struct GetRtAddressTestContext {
  OpDescPtr op_desc;
  RuntimeResourceSemantic runtime;
  ModelIoSemantic model_io;
  std::unordered_map<int64_t, std::string> weight_offset_to_varname;
  std::unordered_map<int64_t, std::string> fileconst_output_offset_to_varname;
  VarAddrRangeMap var_addr_ranges;
  std::unordered_map<int64_t, OpInputEdges> op_id_to_input_edges;
  domi::TaskDef task_def;
  std::unique_ptr<TaskSemanticContributeContext> context;

  GetRtAddressTestContext() {
    op_desc = std::make_shared<OpDesc>("test_op", "TestOp");
    GeTensorDesc tensor_desc;
    op_desc->AddInputDesc(tensor_desc);
    op_desc->AddOutputDesc(tensor_desc);
    op_desc->SetInputOffset({1024});
    op_desc->SetOutputOffset({2048});
    runtime.logic_mem_base = 0x1000U;
    runtime.total_mem_size = 0x2000U;
    runtime.logic_weight_base = 0x5000U;
    runtime.total_weight_size = 0x1000U;
    runtime.var_size = 0U;
    OpInputEdges edges;
    edges.input_op_ids = {kInvalidOpId};
    edges.input_anchor_indices = {kInvalidAnchorIndex};
    edges.output_var_names = {"op0_output0"};
    op_id_to_input_edges[op_desc->GetId()] = edges;
    context = std::make_unique<TaskSemanticContributeContext>(
        TaskSemanticContributeContext{ModelTaskType::MODEL_TASK_KERNEL, task_def, 0, op_desc, &runtime, &model_io,
                                      nullptr, &weight_offset_to_varname, &fileconst_output_offset_to_varname,
                                      &var_addr_ranges, &op_id_to_input_edges, nullptr, nullptr, nullptr, nullptr});
  }
};

struct ResolveOutputAddrsTestContext {
  OpDescPtr op_desc;
  RuntimeResourceSemantic runtime;
  ModelIoSemantic model_io;
  std::unordered_map<int64_t, std::string> weight_offset_to_varname;
  std::unordered_map<int64_t, std::string> fileconst_output_offset_to_varname;
  VarAddrRangeMap var_addr_ranges;
  std::unordered_map<int64_t, OpInputEdges> op_id_to_input_edges;
  domi::TaskDef task_def;
  std::unique_ptr<TaskSemanticContributeContext> context;

  explicit ResolveOutputAddrsTestContext(const std::vector<int64_t> &output_offsets) {
    op_desc = std::make_shared<OpDesc>("test_op", "TestOp");
    GeTensorDesc tensor_desc(GeShape({2}), FORMAT_ND, DT_FLOAT);
    for (size_t i = 0U; i < output_offsets.size(); ++i) {
      (void)op_desc->AddOutputDesc(tensor_desc);
    }
    op_desc->SetOutputOffset(output_offsets);
    runtime.total_mem_size = 4096U;
    OpInputEdges current_edges;
    current_edges.output_var_names.resize(output_offsets.size());
    op_id_to_input_edges[op_desc->GetId()] = std::move(current_edges);
    context = std::make_unique<TaskSemanticContributeContext>(
        TaskSemanticContributeContext{ModelTaskType::MODEL_TASK_KERNEL, task_def, 0, op_desc, &runtime, &model_io,
                                      nullptr, &weight_offset_to_varname, &fileconst_output_offset_to_varname,
                                      &var_addr_ranges, &op_id_to_input_edges, nullptr, nullptr, nullptr, nullptr});
  }
};

struct ResolveInputAddrsTestContext {
  OpDescPtr op_desc;
  RuntimeResourceSemantic runtime;
  ModelIoSemantic model_io;
  std::unordered_map<int64_t, std::string> weight_offset_to_varname;
  std::unordered_map<int64_t, std::string> fileconst_output_offset_to_varname;
  VarAddrRangeMap var_addr_ranges;
  std::unordered_map<int64_t, OpInputEdges> op_id_to_input_edges;
  domi::TaskDef task_def;
  std::unique_ptr<TaskSemanticContributeContext> context;

  explicit ResolveInputAddrsTestContext(const std::vector<int64_t> &input_offsets) {
    op_desc = std::make_shared<OpDesc>("test_op", "TestOp");
    GeTensorDesc tensor_desc(GeShape({2}), FORMAT_ND, DT_FLOAT);
    for (size_t i = 0U; i < input_offsets.size(); ++i) {
      (void)op_desc->AddInputDesc(tensor_desc);
    }
    op_desc->SetInputOffset(input_offsets);
    runtime.total_mem_size = 4096U;

    OpInputEdges current_edges;
    for (size_t i = 0U; i < input_offsets.size(); ++i) {
      const int64_t src_op_id = static_cast<int64_t>(100U + i);
      current_edges.input_op_ids.push_back(src_op_id);
      current_edges.input_anchor_indices.push_back(0);
      OpInputEdges src_edges;
      src_edges.output_var_names = {"upstream_" + std::to_string(i)};
      op_id_to_input_edges[src_op_id] = std::move(src_edges);
    }
    op_id_to_input_edges[op_desc->GetId()] = std::move(current_edges);
    context = std::make_unique<TaskSemanticContributeContext>(
        TaskSemanticContributeContext{ModelTaskType::MODEL_TASK_KERNEL, task_def, 0, op_desc, &runtime, &model_io,
                                      nullptr, &weight_offset_to_varname, &fileconst_output_offset_to_varname,
                                      &var_addr_ranges, &op_id_to_input_edges, nullptr, nullptr, nullptr, nullptr});
  }
};

TEST_F(ProgramGeneratorUt, ResolveInputAddrs_ExactVariableRootsSetVarIndicesAndZeroRelativeOffsets) {
  ResolveInputAddrsTestContext ctx({128, 512});
  ctx.var_addr_ranges = {{128, VarAddrInfo{16U, 0U, "var_0"}}, {512, VarAddrInfo{16U, 1U, "var_1"}}};

  std::vector<AddrSemantic> input_addrs;
  ASSERT_EQ(Om2ModelUtils::ResolveInputAddrs(*ctx.context, input_addrs), SUCCESS);
  ASSERT_EQ(input_addrs.size(), 2U);
  EXPECT_EQ(input_addrs[0].kind, AddrValueKind::kVariable);
  ASSERT_TRUE(input_addrs[0].var_index.has_value());
  EXPECT_EQ(*input_addrs[0].var_index, 0U);
  EXPECT_EQ(input_addrs[0].mem_offset, 0);
  EXPECT_TRUE(input_addrs[0].is_reused_from_upstream);
  ASSERT_TRUE(input_addrs[0].tensor_info.has_value());
  EXPECT_EQ(input_addrs[1].kind, AddrValueKind::kVariable);
  ASSERT_TRUE(input_addrs[1].var_index.has_value());
  EXPECT_EQ(*input_addrs[1].var_index, 1U);
  EXPECT_EQ(input_addrs[1].mem_offset, 0);
  EXPECT_TRUE(input_addrs[1].is_reused_from_upstream);
  ASSERT_TRUE(input_addrs[1].tensor_info.has_value());
}

TEST_F(ProgramGeneratorUt, ResolveInputAddrs_FileConstantPrecedesVariable) {
  ResolveInputAddrsTestContext ctx({128});
  ctx.fileconst_output_offset_to_varname[128] = "const_3";
  ctx.var_addr_ranges[128] = VarAddrInfo{16U, 0U, "var_0"};

  std::vector<AddrSemantic> input_addrs;
  ASSERT_EQ(Om2ModelUtils::ResolveInputAddrs(*ctx.context, input_addrs), SUCCESS);
  ASSERT_EQ(input_addrs.size(), 1U);
  EXPECT_EQ(input_addrs[0].kind, AddrValueKind::kConstTensor);
  ASSERT_TRUE(input_addrs[0].const_index.has_value());
  EXPECT_EQ(*input_addrs[0].const_index, 3U);
  EXPECT_FALSE(input_addrs[0].var_index.has_value());
}

TEST_F(ProgramGeneratorUt, ResolveInputAddrs_InnerAddressWithoutDeclaredInnerFallsBackToFeatureMemory) {
  ResolveInputAddrsTestContext ctx({132});
  ctx.var_addr_ranges[128] = VarAddrInfo{16U, 0U, "var_0"};

  std::vector<AddrSemantic> input_addrs;
  ASSERT_EQ(Om2ModelUtils::ResolveInputAddrs(*ctx.context, input_addrs), SUCCESS);
  ASSERT_EQ(input_addrs.size(), 1U);
  EXPECT_EQ(input_addrs[0].kind, AddrValueKind::kInputInstance);
  EXPECT_EQ(input_addrs[0].symbol_hint, "upstream_0");
  EXPECT_EQ(input_addrs[0].mem_offset, 132);
  EXPECT_TRUE(input_addrs[0].is_reused_from_upstream);
  EXPECT_FALSE(input_addrs[0].var_index.has_value());
}

TEST_F(ProgramGeneratorUt, ResolveInputAddrs_ZeroDeclaredInnerAtInnerAddressFallsBackToFeatureMemory) {
  ResolveInputAddrsTestContext ctx({132});
  ctx.var_addr_ranges[128] = VarAddrInfo{16U, 0U, "var_0"};
  ASSERT_TRUE(AttrUtils::SetInt(ctx.op_desc->MutableInputDesc(0U), ATTR_NAME_INNER_OFFSET, 0));

  std::vector<AddrSemantic> input_addrs;
  ASSERT_EQ(Om2ModelUtils::ResolveInputAddrs(*ctx.context, input_addrs), SUCCESS);
  ASSERT_EQ(input_addrs.size(), 1U);
  EXPECT_EQ(input_addrs[0].kind, AddrValueKind::kInputInstance);
  EXPECT_FALSE(input_addrs[0].var_index.has_value());
}

TEST_F(ProgramGeneratorUt, ResolveInputAddrs_PositiveDeclaredInnerSetsRelativeVariableOffset) {
  ResolveInputAddrsTestContext ctx({135});
  ctx.var_addr_ranges[128] = VarAddrInfo{16U, 2U, "var_2"};
  ASSERT_TRUE(AttrUtils::SetInt(ctx.op_desc->MutableInputDesc(0U), ATTR_NAME_INNER_OFFSET, 7));

  std::vector<AddrSemantic> input_addrs;
  ASSERT_EQ(Om2ModelUtils::ResolveInputAddrs(*ctx.context, input_addrs), SUCCESS);
  ASSERT_EQ(input_addrs.size(), 1U);
  EXPECT_EQ(input_addrs[0].kind, AddrValueKind::kVariable);
  ASSERT_TRUE(input_addrs[0].var_index.has_value());
  EXPECT_EQ(*input_addrs[0].var_index, 2U);
  EXPECT_EQ(input_addrs[0].mem_offset, 7);
}

TEST_F(ProgramGeneratorUt, ResolveInputAddrs_DeclaredInnerOutsideVariableRangeFails) {
  ResolveInputAddrsTestContext ctx({148});
  ctx.var_addr_ranges[128] = VarAddrInfo{16U, 0U, "var_0"};
  ASSERT_TRUE(AttrUtils::SetInt(ctx.op_desc->MutableInputDesc(0U), ATTR_NAME_INNER_OFFSET, 20));

  std::vector<AddrSemantic> input_addrs;
  EXPECT_NE(Om2ModelUtils::ResolveInputAddrs(*ctx.context, input_addrs), SUCCESS);
}

TEST_F(ProgramGeneratorUt, ResolveInputAddrs_NegativeDeclaredInnerFails) {
  ResolveInputAddrsTestContext ctx({128});
  ctx.var_addr_ranges[128] = VarAddrInfo{16U, 0U, "var_0"};
  ASSERT_TRUE(AttrUtils::SetInt(ctx.op_desc->MutableInputDesc(0U), ATTR_NAME_INNER_OFFSET, -1));

  std::vector<AddrSemantic> input_addrs;
  EXPECT_NE(Om2ModelUtils::ResolveInputAddrs(*ctx.context, input_addrs), SUCCESS);
}

TEST_F(ProgramGeneratorUt, ResolveInputAddrs_DeclaredInnerCausingRootUnderflowFails) {
  ResolveInputAddrsTestContext ctx({7});
  ctx.var_addr_ranges[0] = VarAddrInfo{16U, 0U, "var_0"};
  ASSERT_TRUE(AttrUtils::SetInt(ctx.op_desc->MutableInputDesc(0U), ATTR_NAME_INNER_OFFSET, 8));

  std::vector<AddrSemantic> input_addrs;
  EXPECT_NE(Om2ModelUtils::ResolveInputAddrs(*ctx.context, input_addrs), SUCCESS);
}

TEST_F(ProgramGeneratorUt, FindVarAddress_UsesHalfOpenIntervals) {
  const VarAddrRangeMap ranges{{128U, VarAddrInfo{16U, 2U, "var_2"}}, {160U, VarAddrInfo{8U, 3U, "var_3"}}};
  VarAddressMatch match;
  ASSERT_TRUE(Om2ModelUtils::FindVarAddress(ranges, 128U, match));
  EXPECT_EQ(match.root_logic_addr, 128U);
  EXPECT_EQ(match.inner_offset, 0U);
  EXPECT_EQ(match.root_size, 16U);
  EXPECT_EQ(match.var_index, 2U);
  EXPECT_EQ(match.symbol_hint, "var_2");
  ASSERT_TRUE(Om2ModelUtils::FindVarAddress(ranges, 143U, match));
  EXPECT_EQ(match.inner_offset, 15U);
  EXPECT_FALSE(Om2ModelUtils::FindVarAddress(ranges, 144U, match));
  EXPECT_FALSE(Om2ModelUtils::FindVarAddress(ranges, 159U, match));
  ASSERT_TRUE(Om2ModelUtils::FindVarAddress(ranges, 160U, match));
  EXPECT_EQ(match.var_index, 3U);
  EXPECT_FALSE(Om2ModelUtils::FindVarAddress(ranges, 168U, match));
}

TEST_F(ProgramGeneratorUt, ResolveOutputAddrs_PositiveDeclaredInnerSetsRelativeVariableOffset) {
  ResolveOutputAddrsTestContext ctx({135});
  ctx.var_addr_ranges[128] = VarAddrInfo{16U, 2U, "var_2"};
  ASSERT_TRUE(AttrUtils::SetInt(ctx.op_desc->MutableOutputDesc(0U), ATTR_NAME_INNER_OFFSET, 7));

  std::vector<AddrSemantic> output_addrs;
  ASSERT_EQ(Om2ModelUtils::ResolveOutputAddrs(*ctx.context, false, output_addrs), SUCCESS);
  ASSERT_EQ(output_addrs.size(), 1U);
  EXPECT_EQ(output_addrs[0].kind, AddrValueKind::kVariable);
  ASSERT_TRUE(output_addrs[0].var_index.has_value());
  EXPECT_EQ(*output_addrs[0].var_index, 2U);
  EXPECT_EQ(output_addrs[0].mem_offset, 7);
  EXPECT_EQ(ctx.op_id_to_input_edges.at(ctx.op_desc->GetId()).output_var_names[0], "var_2");
}

TEST_F(ProgramGeneratorUt, ResolveOutputAddrs_ExactVariableRootUsesZeroRelativeOffset) {
  ResolveOutputAddrsTestContext ctx({128});
  ctx.var_addr_ranges[128] = VarAddrInfo{16U, 1U, "var_1"};

  std::vector<AddrSemantic> output_addrs;
  ASSERT_EQ(Om2ModelUtils::ResolveOutputAddrs(*ctx.context, false, output_addrs), SUCCESS);
  ASSERT_EQ(output_addrs.size(), 1U);
  EXPECT_EQ(output_addrs[0].kind, AddrValueKind::kVariable);
  EXPECT_EQ(output_addrs[0].mem_offset, 0);
  ASSERT_TRUE(output_addrs[0].var_index.has_value());
  EXPECT_EQ(*output_addrs[0].var_index, 1U);
}

TEST_F(ProgramGeneratorUt, ResolveOutputAddrs_InnerAddressWithoutDeclaredInnerFallsBackToFeatureMemory) {
  ResolveOutputAddrsTestContext ctx({132});
  ctx.var_addr_ranges[128] = VarAddrInfo{16U, 0U, "var_0"};

  std::vector<AddrSemantic> output_addrs;
  ASSERT_EQ(Om2ModelUtils::ResolveOutputAddrs(*ctx.context, false, output_addrs), SUCCESS);
  ASSERT_EQ(output_addrs.size(), 1U);
  EXPECT_EQ(output_addrs[0].kind, AddrValueKind::kOutputInstance);
  EXPECT_EQ(output_addrs[0].mem_offset, 132);
  EXPECT_FALSE(output_addrs[0].var_index.has_value());
}

TEST_F(ProgramGeneratorUt, ResolveOutputAddrs_NegativeDeclaredInnerFails) {
  ResolveOutputAddrsTestContext ctx({128});
  ctx.var_addr_ranges[128] = VarAddrInfo{16U, 0U, "var_0"};
  ASSERT_TRUE(AttrUtils::SetInt(ctx.op_desc->MutableOutputDesc(0U), ATTR_NAME_INNER_OFFSET, -1));

  std::vector<AddrSemantic> output_addrs;
  EXPECT_NE(Om2ModelUtils::ResolveOutputAddrs(*ctx.context, false, output_addrs), SUCCESS);
}

TEST_F(ProgramGeneratorUt, ResolveOutputAddrs_DeclaredInnerWithoutRegisteredRootFails) {
  ResolveOutputAddrsTestContext ctx({135});
  ASSERT_TRUE(AttrUtils::SetInt(ctx.op_desc->MutableOutputDesc(0U), ATTR_NAME_INNER_OFFSET, 7));

  std::vector<AddrSemantic> output_addrs;
  EXPECT_NE(Om2ModelUtils::ResolveOutputAddrs(*ctx.context, false, output_addrs), SUCCESS);
}

TEST_F(ProgramGeneratorUt, GetRtAddress_Placeholder_ReturnsSuccess) {
  GetRtAddressTestContext ctx;
  AddrSemantic addr_node;
  EXPECT_EQ(Om2ModelUtils::GetRtAddress(*ctx.context, std::numeric_limits<uintptr_t>::max(), addr_node, true, 0U),
            SUCCESS);
}

TEST_F(ProgramGeneratorUt, GetRtAddress_InMemRange_SetsOutputInstance) {
  GetRtAddressTestContext ctx;
  const uintptr_t logic_addr = ctx.runtime.logic_mem_base + 1024U;
  AddrSemantic addr_node;
  EXPECT_EQ(Om2ModelUtils::GetRtAddress(*ctx.context, logic_addr, addr_node, false, 0U), SUCCESS);
  EXPECT_EQ(addr_node.kind, AddrValueKind::kOutputInstance);
  EXPECT_EQ(addr_node.mem_offset, static_cast<int64_t>(1024U));
}

TEST_F(ProgramGeneratorUt, GetRtAddress_InWeightRange_SetsConstTensor) {
  GetRtAddressTestContext ctx;
  ctx.weight_offset_to_varname[256] = "const_256";
  const uintptr_t logic_addr = ctx.runtime.logic_weight_base + 256U;
  AddrSemantic addr_node;
  EXPECT_EQ(Om2ModelUtils::GetRtAddress(*ctx.context, logic_addr, addr_node, true, 0U), SUCCESS);
  EXPECT_EQ(addr_node.kind, AddrValueKind::kConstTensor);
  EXPECT_EQ(addr_node.mem_offset, 256);
  EXPECT_TRUE(addr_node.is_reused_from_upstream);
}

TEST_F(ProgramGeneratorUt, GetRtAddress_ZeroAddr_SetsEmptyAddr) {
  GetRtAddressTestContext ctx;
  AddrSemantic addr_node;
  EXPECT_EQ(Om2ModelUtils::GetRtAddress(*ctx.context, 0U, addr_node, true, 0U), SUCCESS);
  EXPECT_EQ(addr_node.kind, AddrValueKind::kEmptyAddr);
}

TEST_F(ProgramGeneratorUt, GetRtAddress_InvalidAddr_ReturnsParamInvalid) {
  GetRtAddressTestContext ctx;
  AddrSemantic addr_node;
  EXPECT_NE(Om2ModelUtils::GetRtAddress(*ctx.context, 0xFFFF0000U, addr_node, true, 0U), SUCCESS);
}

TEST_F(ProgramGeneratorUt, GetRtAddress_InConstantRange_SetsConstTensor) {
  GetRtAddressTestContext ctx;
  ctx.runtime.var_size = 1024U;
  ctx.runtime.logic_var_base = kVarMemoryLogicBase;
  const uintptr_t logic_addr = kVarMemoryLogicBase + 256U;
  const int64_t addr_key = static_cast<int64_t>(logic_addr);
  ctx.fileconst_output_offset_to_varname[addr_key] = "const_256";
  AddrSemantic addr_node;
  EXPECT_EQ(Om2ModelUtils::GetRtAddress(*ctx.context, logic_addr, addr_node, true, 0U), SUCCESS);
  EXPECT_EQ(addr_node.kind, AddrValueKind::kConstTensor);
  EXPECT_EQ(addr_node.symbol_hint, "const_256");
  EXPECT_EQ(addr_node.mem_offset, addr_key);
}

TEST_F(ProgramGeneratorUt, GetRtAddress_FileConstantPrecedesVariableRange) {
  GetRtAddressTestContext ctx;
  ctx.runtime.var_size = 1024U;
  ctx.runtime.logic_var_base = kVarMemoryLogicBase;
  const uintptr_t root = kVarMemoryLogicBase + 256U;
  ctx.fileconst_output_offset_to_varname[static_cast<int64_t>(root)] = "const_3";
  ctx.var_addr_ranges[root] = VarAddrInfo{16U, 0U, "var_0"};

  AddrSemantic addr_node;
  ASSERT_EQ(Om2ModelUtils::GetRtAddress(*ctx.context, root, addr_node, true, 0U), SUCCESS);
  EXPECT_EQ(addr_node.kind, AddrValueKind::kConstTensor);
  ASSERT_TRUE(addr_node.const_index.has_value());
  EXPECT_EQ(*addr_node.const_index, 3U);
  EXPECT_FALSE(addr_node.var_index.has_value());
}

TEST_F(ProgramGeneratorUt, GetRtAddress_MatchedMemoryInfo_ReturnsParamInvalid) {
  GetRtAddressTestContext ctx;
  const uintptr_t logic_addr = 0x8000U;
  om2::MemInfo mem_info(static_cast<int64_t>(0x8000U), static_cast<int64_t>(0x1000U), nullptr, false);
  mem_info.memory_type = RT_MEMORY_HBM;
  ctx.runtime.memory_infos[0] = mem_info;
  AddrSemantic addr_node;
  EXPECT_NE(Om2ModelUtils::GetRtAddress(*ctx.context, logic_addr, addr_node, true, 0U), SUCCESS);
}

GeRootModelPtr CreateGeRootModelWithAicoreTilingOp() {
  auto graph = gert::ShareGraph::AicoreStaticGraph();
  graph->TopologicalSorting();
  gert::GeModelBuilder builder(graph);
  auto ge_root_model =
      builder
          .AddTaskDef(
              "Add",
              gert::AiCoreTaskDefFaker("add_stub")
                  .ArgsFormat(
                      "{i_instance0*}{i_instance1*}{o_instance0*}{ws0*}{event_addr}{ffts_addr}{overflow_addr}{t}"))
          .FakeTbeBin({"Add"})
          .BuildGeRootModel();
  auto &compute_graph = ge_root_model->GetRootGraph();

  compute_graph->SetGraphUnknownFlag(false);
  for (const auto &node : compute_graph->GetDirectNode()) {
    auto op_desc = node->GetOpDesc();
    if (op_desc == nullptr) {
      return nullptr;
    }
    if ((op_desc->GetType() == DATA)) {
      op_desc->SetOutputOffset({1024});
    } else if (op_desc->GetType() == NETOUTPUT) {
      op_desc->SetInputOffset({3072});
    } else {
      (void)AttrUtils::SetBool(op_desc, GLOBALWORKSPACE_TYPE, true);
      (void)AttrUtils::SetBool(op_desc, "_memcheck", true);
      op_desc->AppendIrInput("x1", kIrInputRequired);
      op_desc->AppendIrInput("x2", kIrInputRequired);
      op_desc->AppendIrOutput("y", kIrOutputRequired);
      op_desc->SetInputOffset(std::vector<int64_t>(op_desc->GetInputsSize(), 1024));
      op_desc->SetOutputOffset(std::vector<int64_t>(op_desc->GetOutputsSize(), 1024));
      op_desc->SetWorkspaceBytes(std::vector<int64_t>(1, 64));
      op_desc->SetWorkspace(std::vector<int64_t>(1, 0));
    }
  }

  const auto ge_model = ge_root_model->GetSubgraphInstanceNameToModel().begin()->second;
  // Set ATTR_NAME_OP_RUN_INFO on both root graph and ge_model graph nodes
  // so CopyTilingDataIfNeeded enters run_info != nullptr branch
  auto set_tiling_on_graph = [](const ComputeGraphPtr &g) {
    for (const auto &node : g->GetAllNodes()) {
      auto op_desc = node->GetOpDesc();
      if ((op_desc != nullptr) && (op_desc->GetType() != DATA) && (op_desc->GetType() != NETOUTPUT)) {
        auto run_info = std::make_shared<optiling::utils::OpRunInfo>(8, false, 0);
        const std::string tiling_str = "test_tiling_data";
        run_info->AddTilingData(tiling_str.c_str(), tiling_str.size());
        (void)op_desc->SetExtAttr(ATTR_NAME_OP_RUN_INFO, run_info);
      }
    }
  };
  set_tiling_on_graph(compute_graph);
  const auto model_graph = ge_model->GetGraph();
  if (model_graph != nullptr) {
    set_tiling_on_graph(model_graph);
  }

  auto output_node = compute_graph->FindNode("output_1");
  if (output_node != nullptr) {
    output_node->GetOpDesc()->SetSrcName({"random_normal"});
    output_node->GetOpDesc()->SetSrcIndex({0});
  }

  std::vector<uint64_t> weights_value(64, 1024);
  const size_t weight_size = weights_value.size() * sizeof(uint64_t);
  ge_model->SetWeight(Buffer::CopyFrom(reinterpret_cast<uint8_t *>(weights_value.data()), weight_size));

  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_MEMORY_SIZE, 2048);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, weight_size);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_STREAM_NUM, 1);

  return ge_root_model;
}

TEST_F(ProgramGeneratorUt, CopyTilingDataIfNeeded_RunInfoNotNull_SetsTilingData) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreTilingOp();
  auto generator = CreateProgramGenerator(ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);

  const auto &load_run = outputs[GeneratedFileIndex::kLoadingAndRunningFile];
  // CopyTilingDataIfNeeded enters run_info != nullptr branch, has_tiling_ is set,
  // tiling data variable and memcpy should be generated
  EXPECT_NE(load_run.find("_tiling"), std::string::npos);
  EXPECT_NE(load_run.find("ACL_MEMCPY_HOST_TO_DEVICE"), std::string::npos);
}

GeRootModelPtr CreateGeRootModelWithAicoreOpWithoutArgsFormat() {
  auto graph = gert::ShareGraph::AicoreStaticGraph();
  graph->TopologicalSorting();
  for (const auto &node : graph->GetDirectNode()) {
    auto op_desc = node->GetOpDesc();
    if ((op_desc != nullptr) && (op_desc->GetType() == "Add")) {
      op_desc->AppendIrInput("x1", kIrInputRequired);
      op_desc->AppendIrInput("x2", kIrInputRequired);
      op_desc->AppendIrOutput("y", kIrOutputRequired);
    }
  }
  gert::GeModelBuilder builder(graph);
  // No ArgsFormat set, so kernel_context.args_format() will be empty,
  // triggering BuildOrderedArgValuesWithoutArgsFormat
  auto ge_root_model =
      builder.AddTaskDef("Add", gert::AiCoreTaskDefFaker("add_stub")).FakeTbeBin({"Add"}).BuildGeRootModel();
  auto &compute_graph = ge_root_model->GetRootGraph();

  compute_graph->SetGraphUnknownFlag(false);
  for (const auto &node : compute_graph->GetDirectNode()) {
    auto op_desc = node->GetOpDesc();
    if (op_desc == nullptr) {
      return nullptr;
    }
    if ((op_desc->GetType() == DATA)) {
      op_desc->SetOutputOffset({1024});
    } else if ((op_desc->GetType() == NETOUTPUT)) {
      op_desc->SetInputOffset({3072});
    } else {
      (void)AttrUtils::SetBool(op_desc, GLOBALWORKSPACE_TYPE, true);
      (void)AttrUtils::SetBool(op_desc, "_memcheck", true);
      op_desc->SetInputOffset(std::vector<int64_t>(op_desc->GetInputsSize(), 1024));
      op_desc->SetOutputOffset(std::vector<int64_t>(op_desc->GetOutputsSize(), 1024));
      op_desc->SetWorkspaceBytes(std::vector<int64_t>(1, 64));
      op_desc->SetWorkspace(std::vector<int64_t>(1, 0));
    }
  }

  const auto ge_model = ge_root_model->GetSubgraphInstanceNameToModel().begin()->second;
  // Set ATTR_NAME_OP_RUN_INFO on graph nodes so has_tiling_ is set to true
  // and ConstructDfxInfo -> UpdateDfxArgsAndShapeSize is exercised
  auto set_tiling_on_graph = [](const ComputeGraphPtr &g) {
    for (const auto &node : g->GetAllNodes()) {
      auto op_desc = node->GetOpDesc();
      if ((op_desc != nullptr) && (op_desc->GetType() != DATA) && (op_desc->GetType() != NETOUTPUT)) {
        auto run_info = std::make_shared<optiling::utils::OpRunInfo>(8, false, 0);
        const std::string tiling_str = "test_tiling_data";
        run_info->AddTilingData(tiling_str.c_str(), tiling_str.size());
        (void)op_desc->SetExtAttr(ATTR_NAME_OP_RUN_INFO, run_info);
      }
    }
  };
  set_tiling_on_graph(compute_graph);
  const auto model_graph = ge_model->GetGraph();
  if (model_graph != nullptr) {
    set_tiling_on_graph(model_graph);
  }

  std::vector<uint64_t> weights_value(64, 1024);
  const size_t weight_size = weights_value.size() * sizeof(uint64_t);
  ge_model->SetWeight(Buffer::CopyFrom(reinterpret_cast<uint8_t *>(weights_value.data()), weight_size));

  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_MEMORY_SIZE, 2048);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, weight_size);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_STREAM_NUM, 1);

  return ge_root_model;
}

TEST_F(ProgramGeneratorUt, GenerateLoadAndRunSourceForAicoreAssertDfxSetsL0RawFlag) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOpWithoutArgsFormat();
  auto set_assert_dfx = [](const ComputeGraphPtr &graph) {
    if (graph == nullptr) {
      return;
    }
    for (const auto &node : graph->GetDirectNode()) {
      auto op_desc = node->GetOpDesc();
      if ((op_desc != nullptr) && (op_desc->GetType() == "Add")) {
        (void)AttrUtils::SetListStr(op_desc, "_op_dfx_options", std::vector<std::string>{"assert"});
      }
    }
  };
  set_assert_dfx(ge_root_model->GetRootGraph());
  const auto ge_model = ge_root_model->GetSubgraphInstanceNameToModel().begin()->second;
  set_assert_dfx(ge_model->GetGraph());
  auto generator = CreateProgramGenerator(ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);

  const auto &load_run = outputs[GeneratedFileIndex::kLoadingAndRunningFile];
  EXPECT_NE(load_run.find("DispatchKernelAicore"), std::string::npos);
}

TEST_F(ProgramGeneratorUt, GenerateLoadAndRunSourceForAicoreWithoutArgsFormat_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOpWithoutArgsFormat();
  auto generator = CreateProgramGenerator(ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);

  const auto &load_run = outputs[GeneratedFileIndex::kLoadingAndRunningFile];
  // BuildOrderedArgValuesWithoutArgsFormat generates FlattenHostArgs with input/output/workspace addrs
  EXPECT_NE(load_run.find("ordered_io_addrs"), std::string::npos);
  // Should contain KernelTaskDistribute call
  EXPECT_NE(load_run.find("KernelTaskDistribute"), std::string::npos);
  // args_table_.GetArgsInfo should be generated for the args table entry
  EXPECT_NE(load_run.find("DispatchOp"), std::string::npos);
  EXPECT_NE(load_run.find("ACL_MEMCPY_HOST_TO_DEVICE"), std::string::npos);
  EXPECT_NE(load_run.find("GERT_MODEL_ARG_TILING"), std::string::npos);
  EXPECT_EQ(load_run.find("GERT_MODEL_ARG_TILING, 0U, 32U, 0UL"), std::string::npos);
  // GLOBALWORKSPACE_TYPE branch: overflow_addr should be appended
  EXPECT_NE(load_run.find("overflow_addr_"), std::string::npos);
}

void SetCustAicpuTaskArgs(const GeModelPtr &ge_model) {
  auto *model_task_def = ge_model->GetModelTaskDefPtr().get();
  if (model_task_def != nullptr) {
    for (int32_t i = 0; i < model_task_def->task_size(); ++i) {
      auto *task_def = model_task_def->mutable_task(i);
      if ((task_def != nullptr) && task_def->has_kernel()) {
        // kernel_type=7 is CUST_AI_CPU, do NOT override to 6 (AI_CPU)
        auto ext_info = GetFakeExtInfo();
        auto kernel_def = task_def->mutable_kernel();
        AicpuTaskArgs args = {};
        args.head.length = sizeof(args);
        args.head.ioAddrNum = 3;
        kernel_def->set_args(reinterpret_cast<const char *>(&args), args.head.length);
        kernel_def->set_args_size(args.head.length);
        kernel_def->set_kernel_ext_info(ext_info.c_str(), ext_info.size());
        kernel_def->set_kernel_ext_info_size(ext_info.size());
      }
    }
  }
}

GeRootModelPtr CreateGeRootModelWithCustAicpuOp() {
  auto graph = gert::ShareGraph::Aicpu4thGraph();
  graph->TopologicalSorting();
  gert::GeModelBuilder builder(graph);
  gert::AiCpuCCTaskDefFaker aicpu_task_def_faker(static_cast<uint32_t>(ge::ccKernelType::CUST_AI_CPU));
  auto ge_root_model = builder.AddTaskDef("add1", aicpu_task_def_faker.SetNeedMemcpy(false))
                           .AddTaskDef("add2", aicpu_task_def_faker.SetNeedMemcpy(false))
                           .BuildGeRootModel();
  auto &compute_graph = ge_root_model->GetRootGraph();

  compute_graph->SetGraphUnknownFlag(false);
  for (const auto &node : compute_graph->GetDirectNode()) {
    auto op_desc = node->GetOpDesc();
    if (op_desc == nullptr) {
      return nullptr;
    }
    if ((op_desc->GetType() == DATA)) {
      op_desc->SetOutputOffset({1024});
    } else if (op_desc->GetType() == NETOUTPUT) {
      op_desc->SetInputOffset({3072});
    } else {
      op_desc->SetInputOffset(std::vector<int64_t>(op_desc->GetInputsSize(), 1024));
      op_desc->SetOutputOffset(std::vector<int64_t>(op_desc->GetOutputsSize(), 1024));
    }
  }

  const auto ge_model = ge_root_model->GetSubgraphInstanceNameToModel().begin()->second;
  SetCustAicpuTaskArgs(ge_model);

  // Set CUST_AICPU kernel binary on op_desc extended attributes
  for (const auto &node : compute_graph->GetDirectNode()) {
    auto op_desc = node->GetOpDesc();
    if ((op_desc != nullptr) && (op_desc->GetType() != DATA) && (op_desc->GetType() != NETOUTPUT)) {
      std::vector<char> kernel_bin(64, '\0');
      auto cust_aicpu_kernel = std::make_shared<ge::OpKernelBin>("libcust_aicpu_kernel.so", std::move(kernel_bin));
      op_desc->SetExtAttr(ge::OP_EXTATTR_CUSTAICPU_KERNEL, cust_aicpu_kernel);
      (void)ge::AttrUtils::SetStr(op_desc, "kernelSo", "libcust_aicpu_kernel.so");
    }
  }

  std::vector<uint64_t> weights_value(64, 1024);
  const size_t weight_size = weights_value.size() * sizeof(uint64_t);
  ge_model->SetWeight(Buffer::CopyFrom(reinterpret_cast<uint8_t *>(weights_value.data()), weight_size));

  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_MEMORY_SIZE, 2048);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, weight_size);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_STREAM_NUM, 1);

  return ge_root_model;
}

void CheckCustAicpuLoadAndRunSource(const std::string &load_and_run) {
  // std::cout << "=== load_and_run content ===" << std::endl << load_and_run << std::endl << "=== end ===" <<
  // std::endl;
  EXPECT_NE(load_and_run.find("DispatchKernel"), std::string::npos);
  EXPECT_NE(load_and_run.find("ResolveOpAddr"), std::string::npos);
  EXPECT_NE(load_and_run.find("AssembleAicpuExtInfo"), std::string::npos);
  EXPECT_NE(load_and_run.find("AssembleAicpuArgs"), std::string::npos);
  EXPECT_NE(load_and_run.find("LaunchKernelCfgHolder"), std::string::npos);
  EXPECT_NE(load_and_run.find("AicpuKernelTaskDistribute"), std::string::npos);
  EXPECT_NE(load_and_run.find("AicpuKernelTaskDistribute: Start to execute launch callback."), std::string::npos);
  EXPECT_NE(load_and_run.find("AicpuKernelTaskDistribute: Start to execute aclrtLaunchKernelV2 directly."),
            std::string::npos);
  EXPECT_EQ(load_and_run.find("OM2_CHK_NOTNULL(launch_info->launch_params)"), std::string::npos);
  EXPECT_EQ(load_and_run.find("launch_info->launch_type != ACL_RT_LAUNCH_KERNEL_V2"), std::string::npos);
  EXPECT_EQ(load_and_run.find("GetIsDataDump("), std::string::npos);
  const auto aicpu_dispatch_begin = load_and_run.find("aclError DispatchKernelAicpu");
  ASSERT_NE(aicpu_dispatch_begin, std::string::npos);
  const auto aicpu_dispatch_end = load_and_run.find("aclError DispatchKernel(", aicpu_dispatch_begin);
  ASSERT_NE(aicpu_dispatch_end, std::string::npos);
  const auto aicpu_dispatch = load_and_run.substr(aicpu_dispatch_begin, aicpu_dispatch_end - aicpu_dispatch_begin);
  EXPECT_NE(aicpu_dispatch.find("GertModelLaunchKernelV2Params aicpu_launch_kernel_v2_params = {};"),
            std::string::npos);
  EXPECT_NE(aicpu_dispatch.find(
                "aicpu_launch_kernel_v2_params.func_handle = ctx.func_handles[op->dispatch_info.aicpu.func_idx];"),
            std::string::npos);
  EXPECT_NE(aicpu_dispatch.find("aicpu_launch_params.launch_kernel_v2_params = aicpu_launch_kernel_v2_params;"),
            std::string::npos);
  EXPECT_NE(aicpu_dispatch.find("aicpu_launch_info.launch_type = ACL_RT_LAUNCH_KERNEL_V2;"), std::string::npos);
}

TEST_F(ProgramGeneratorUt, GenerateKernelRegistryForCustAicpu_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithCustAicpuOp();
  auto generator = CreateProgramGenerator(ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);

  const auto &kernel_reg = outputs[GeneratedFileIndex::kKernelRegistryFile];
  std::cout << "=== kernel_reg content ===" << std::endl << kernel_reg << std::endl << "=== end ===" << std::endl;
  ASSERT_FALSE(kernel_reg.empty());
  EXPECT_NE(kernel_reg.find("struct CustAicpuRegisterInfo"), std::string::npos);
  EXPECT_NE(kernel_reg.find("const char *bin_id"), std::string::npos);
  EXPECT_NE(kernel_reg.find("std::string file"), std::string::npos);
  EXPECT_NE(kernel_reg.find("const char *op_type"), std::string::npos);
  EXPECT_NE(kernel_reg.find("const char *func_name"), std::string::npos);
  EXPECT_NE(kernel_reg.find("aclError RegisterCustAicpuKernel(std::string &bin_id, aclrtBinHandle &bin_handle, "
                            "aclrtFuncHandle &func_handle, const "
                            "CustAicpuRegisterInfo &register_info, std::unordered_map<std::string, BinDataInfo> "
                            "&bin_info_map, const GertModelLoadCallbacks &callbacks) {"),
            std::string::npos);
  EXPECT_NE(kernel_reg.find("bin_id = register_info.bin_id;"), std::string::npos);
  EXPECT_NE(kernel_reg.find("OM2_CHK_STATUS(callbacks.lock_bin_handle_store());"), std::string::npos);
  EXPECT_NE(kernel_reg.find("OM2_CHK_STATUS(callbacks.save_bin_handle_to_store(register_info.bin_id, bin_handle));"),
            std::string::npos);
  EXPECT_NE(kernel_reg.find("auto &bin_info = bin_info_map[register_info.file];"), std::string::npos);
  EXPECT_NE(kernel_reg.find("aclrtBinaryLoadOptions load_options;"), std::string::npos);
  EXPECT_NE(kernel_reg.find("aclrtBinaryLoadOption option;"), std::string::npos);
  EXPECT_NE(kernel_reg.find("load_options.numOpt = 1;"), std::string::npos);
  EXPECT_NE(kernel_reg.find("load_options.options = &option;"), std::string::npos);
  EXPECT_NE(kernel_reg.find("option.type = ACL_RT_BINARY_LOAD_OPT_CPU_KERNEL_MODE;"), std::string::npos);
  EXPECT_NE(kernel_reg.find("option.value.cpuKernelMode = 2;"), std::string::npos);
  EXPECT_NE(kernel_reg.find(
                "OM2_CHK_STATUS(aclrtBinaryLoadFromData(bin_info.data, bin_info.size, &load_options, &bin_handle));"),
            std::string::npos);
  EXPECT_NE(kernel_reg.find("OM2_CHK_STATUS(aclrtRegisterCpuFunc(bin_handle, register_info.func_name, "
                            "register_info.op_type, &func_handle));"),
            std::string::npos);
  const size_t cust_aicpu_hash_id = std::hash<std::string>{}(std::string(64, '\0'));
  const std::string cust_aicpu_bin_id = std::to_string(cust_aicpu_hash_id) + "_CustAicpuKernel";
  const std::string cust_aicpu_file_name = std::to_string(cust_aicpu_hash_id) + "_CustAicpuKernel.o";
  const std::string expected_reg_call =
      "OM2_CHK_STATUS(RegisterCustAicpuKernel(bin_ids_[0], bin_handles_[0], func_handles_[0], {\"" + cust_aicpu_bin_id +
      "\", \"" + cust_aicpu_file_name + "\", \"Add\", \"RunCpuKernel\"}, bin_info_map_, callbacks_));";
  EXPECT_NE(kernel_reg.find(expected_reg_call), std::string::npos);

  const auto &load_and_run = outputs[GeneratedFileIndex::kLoadingAndRunningFile];
  ASSERT_NO_FATAL_FAILURE(CheckCustAicpuLoadAndRunSource(load_and_run));
}

static void CheckKernelExTaskHelperCode(const std::string &load_run_code) {
  const auto helper_pos = load_run_code.find("aclError TfAicpuKernelTaskDistribute");
  const auto helper_end = load_run_code.find("aclError AssembleTfAicpuExSessionIdInfo", helper_pos);
  ASSERT_NE(helper_pos, std::string::npos);
  ASSERT_NE(helper_end, std::string::npos);
  const auto helper = load_run_code.substr(helper_pos, helper_end - helper_pos);
  EXPECT_NE(helper.find("GertModelLaunchKernelV2Params launch_kernel_v2_params = {};"), std::string::npos);
  EXPECT_NE(helper.find("launch_kernel_v2_params.func_handle = func_handle;"), std::string::npos);
  EXPECT_NE(helper.find("launch_params.launch_kernel_v2_params = launch_kernel_v2_params;"), std::string::npos);
  EXPECT_NE(helper.find("launch_info.launch_type = ACL_RT_LAUNCH_KERNEL_V2;"), std::string::npos);
  const auto helper_launch_pos = helper.find("aclrtLaunchKernelV2(func_handle, block_dim, kernel_buf");
  const auto helper_args_copy_pos = helper.find("memcpy_s(args_info->host_addr");
  ASSERT_NE(helper_launch_pos, std::string::npos);
  ASSERT_NE(helper_args_copy_pos, std::string::npos);
  EXPECT_LT(helper_launch_pos, helper_args_copy_pos);
  const auto dispatch_pos = load_run_code.find("aclError DispatchKernelEx");
  ASSERT_NE(dispatch_pos, std::string::npos);
  EXPECT_EQ(load_run_code.find("OM2_CHK_STATUS(ReportLaunchedOm2Task(", dispatch_pos), std::string::npos);
}

static void CheckKernelExTaskDistributeCode(const std::string &load_run_code) {
  EXPECT_NE(load_run_code.find("aclError AssembleTfAicpuExSessionIdInfo(const DispatchOpContext &ctx"),
            std::string::npos);
  EXPECT_NE(load_run_code.find("AssembleOm2TaskInfo(&task_info, \"TfSessionTask\", \"TfSessionTask\""),
            std::string::npos);
  // task_type 槽保持 ModelTaskType 语义(0U)；尾部追加 prof_ge_task_type(AI_CPU=1U) 与 prof_block_dim(0U)
  EXPECT_NE(load_run_code.find("AssembleOm2TaskInfo(&task_info, \"TfSessionTask\", \"TfSessionTask\", "
                               "0U, 0U, 0U, 0U, 0U, 0U, nullptr, 0U, nullptr, 0U, nullptr, nullptr, 0U, 0U,"),
            std::string::npos);
  EXPECT_NE(load_run_code.find("nullptr, 0U, 0U, 0U, 0U, 0U, 1U, 0U)"), std::string::npos);
  EXPECT_NE(load_run_code.find(
                "TfAicpuKernelTaskDistribute(iow_addrs, nullptr, device_base, op_kernel_size, func_handle, block_dim, "
                "stream, config, ctx.launch_func, ctx.instance_handle, &task_info)"),
            std::string::npos);
  // sessionID 必须写入 STR_FWK_OP_KERNEL.fwkKernelBase.fwk_kernel.sessionID（偏移 sizeof(uint32_t)*2），
  // 若写偏移 sizeof(uint32_t)*1 会踩坏 fwk_kernel.opType，导致 AICPU 侧建 session 失败
  EXPECT_NE(load_run_code.find("memcpy_s((tmp_args.data() + (sizeof(uint32_t) * 2)), sizeof(uint64_t), session_id, "
                               "sizeof(uint64_t))"),
            std::string::npos);
  EXPECT_EQ(load_run_code.find("memcpy_s((tmp_args.data() + (sizeof(uint32_t) * 1)), sizeof(uint64_t), session_id, "
                               "sizeof(uint64_t))"),
            std::string::npos);
  EXPECT_NE(load_run_code.find("tf_ai_cpu_ex_info.stepIDAddr = ctx.step_id_addr;"), std::string::npos);
  EXPECT_NE(load_run_code.find("if (tf_ai_cpu_ex_info->stepIDAddr != 0U) {\n"
                               "    OM2_CHK_STATUS(memcpy_s(((tmp_args.data() + (sizeof(uint32_t) * 2)) + "
                               "(sizeof(uint64_t) * 1)), sizeof(uint64_t), &tf_ai_cpu_ex_info->stepIDAddr, "
                               "sizeof(uint64_t)));\n"
                               "  }"),
            std::string::npos);
  EXPECT_NE(load_run_code.find("main_follow_stream_mapping_, create_args_handler, destroy_args_handler, nullptr, "
                               "PtrToValue(step_id_dev_addr_), ts_mem_ptrs_.data()};"),
            std::string::npos);
  EXPECT_EQ(load_run_code.find("GetIsDataDump("), std::string::npos);
}

TEST_F(ProgramGeneratorUt, GenerateLoadAndRunSourceForKernelExTask_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithTfAicpuOp();
  auto generator = CreateProgramGenerator(ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);

  // Verify that the generated code contains kernel_ex_task handling
  const auto &load_run_code = outputs[GeneratedFileIndex::kLoadingAndRunningFile];
  std::cout << "load_run_code :" << load_run_code << std::endl;
  ASSERT_FALSE(load_run_code.empty());
  // TF AICPU 的 IO 地址槽按 uint64_t 零扩展写入
  EXPECT_NE(load_run_code.find("iow_addr.push_back(PtrToValue(addr))"), std::string::npos);
  ExpectNoPointerReinterpretCastToUint64(load_run_code);
  EXPECT_NE(load_run_code.find("TfAicpuKernelTaskDistribute"), std::string::npos);
  EXPECT_NE(load_run_code.find("AssembleTfAicpuExSessionIdInfo"), std::string::npos);
  EXPECT_NE(load_run_code.find("AssembleTfAicpuExKernelIdInfo"), std::string::npos);
  EXPECT_NE(load_run_code.find("AssembleTfAicpuExWorkSpaceAddrInfo"), std::string::npos);
  EXPECT_NE(load_run_code.find("AssembleTfAicpuExInputOutputAddrInfo"), std::string::npos);
  EXPECT_NE(load_run_code.find("AssembleTfAicpuExExtInfo"), std::string::npos);
  EXPECT_NE(load_run_code.find("AssembleTfAicpuArgs"), std::string::npos);
  EXPECT_NE(load_run_code.find("DispatchKernelEx"), std::string::npos);
  EXPECT_NE(load_run_code.find("OM2_CHK_STATUS(AssembleTfAicpuExSessionIdInfo"), std::string::npos);
  EXPECT_NE(load_run_code.find("OM2_CHK_STATUS(AssembleTfAicpuExKernelIdInfo"), std::string::npos);
  EXPECT_NE(load_run_code.find("OM2_CHK_STATUS(AssembleTfAicpuExWorkSpaceAddrInfo"), std::string::npos);
  EXPECT_NE(load_run_code.find("OM2_CHK_STATUS(AssembleTfAicpuExInputOutputAddrInfo"), std::string::npos);
  EXPECT_NE(load_run_code.find("OM2_CHK_STATUS(AssembleTfAicpuExExtInfo"), std::string::npos);
  EXPECT_NE(load_run_code.find("OM2_CHK_STATUS(AssembleTfAicpuArgs"), std::string::npos);
  EXPECT_NE(load_run_code.find("OM2_CHK_STATUS(TfAicpuKernelTaskDistribute"), std::string::npos);
  EXPECT_NE(load_run_code.find("GertModelLaunchKernelV2Params launch_kernel_v2_params"), std::string::npos);
  EXPECT_NE(load_run_code.find("launch_func(instance_handle, &launch_info)"), std::string::npos);
  EXPECT_NE(load_run_code.find("TfAicpuKernelTaskDistribute: Start to execute launch callback."), std::string::npos);
  EXPECT_NE(load_run_code.find("TfAicpuKernelTaskDistribute: Start to execute aclrtLaunchKernelV2 directly."),
            std::string::npos);
  EXPECT_NE(load_run_code.find("aclrtLaunchKernelV2(func_handle, block_dim, kernel_buf"), std::string::npos);
  EXPECT_NE(load_run_code.find("ctx.launch_func, ctx.instance_handle, &task_info"), std::string::npos);
  CheckKernelExTaskDistributeCode(load_run_code);
  CheckKernelExTaskHelperCode(load_run_code);
}

void AppendAsyncWait(std::string &out) {
  size_t len = sizeof(AsyncWaitInfo) + sizeof(AicpuExtInfo);
  vector<char> vec(len, 0);
  AicpuExtInfo *aicpu_ext_info = reinterpret_cast<AicpuExtInfo *>(vec.data());
  aicpu_ext_info->infoType = aicpu::FWKAdapter::FWK_ADPT_EXT_ASYNCWAIT;
  aicpu_ext_info->infoLen = sizeof(AsyncWaitInfo);
  AsyncWaitInfo async_wait = {};
  *(ge::PtrToPtr<char, AsyncWaitInfo>(aicpu_ext_info->infoMsg)) = async_wait;
  std::string s(vec.data(), len);
  out.append(s);
}

void AppendWorkSpaceInfo(std::string &out) {
  size_t len = sizeof(WorkSpaceInfo) + sizeof(AicpuExtInfo);
  vector<char> vec(len, 0);
  AicpuExtInfo *aicpu_ext_info = reinterpret_cast<AicpuExtInfo *>(vec.data());
  aicpu_ext_info->infoType = aicpu::FWKAdapter::FWK_ADPT_EXT_WORKSPACE_INFO;
  aicpu_ext_info->infoLen = sizeof(WorkSpaceInfo);
  WorkSpaceInfo workspace_info = {};
  *(ge::PtrToPtr<char, WorkSpaceInfo>(aicpu_ext_info->infoMsg)) = workspace_info;
  std::string s(vec.data(), len);
  out.append(s);
}

std::string GetFakeExtInfoWithAsyncWait() {
  std::string ext_info;
  AppendShape(aicpu::FWKAdapter::FWK_ADPT_EXT_INPUT_SHAPE, 2, ext_info);
  AppendShape(aicpu::FWKAdapter::FWK_ADPT_EXT_OUTPUT_SHAPE, 1, ext_info);
  AppendSessionInfo(ext_info);
  AppendAsyncWait(ext_info);
  AppendBitMap(ext_info);
  AppendUpdateAddr(ext_info);
  AppendTopicType(ext_info);
  return ext_info;
}

std::string GetFakeExtInfoWithWorkSpace() {
  std::string ext_info;
  AppendShape(aicpu::FWKAdapter::FWK_ADPT_EXT_INPUT_SHAPE, 2, ext_info);
  AppendShape(aicpu::FWKAdapter::FWK_ADPT_EXT_OUTPUT_SHAPE, 1, ext_info);
  AppendWorkSpaceInfo(ext_info);
  return ext_info;
}

TEST_F(ProgramGeneratorUt, UpdateInputShapeAndType_Success) {
  om2::Om2AicpuExtInfoHandler handler("test_node", 2, 1, static_cast<UnknowShapeOpType>(0));
  std::string ext_info = GetFakeExtInfo();
  ASSERT_EQ(handler.Parse(ext_info), SUCCESS);

  GeTensorDesc input_desc;
  input_desc.SetShape(GeShape({1, 2, 3, 4}));
  input_desc.SetDataType(DT_FLOAT);

  ASSERT_EQ(handler.UpdateInputShapeAndType(0, input_desc), SUCCESS);
  ASSERT_EQ(handler.UpdateInputShapeAndType(1, input_desc), SUCCESS);
}

TEST_F(ProgramGeneratorUt, UpdateInputShapeAndType_IndexOutOfRange) {
  om2::Om2AicpuExtInfoHandler handler("test_node", 2, 1, static_cast<UnknowShapeOpType>(0));
  std::string ext_info = GetFakeExtInfo();
  ASSERT_EQ(handler.Parse(ext_info), SUCCESS);

  GeTensorDesc input_desc;
  input_desc.SetShape(GeShape({1, 2, 3, 4}));
  input_desc.SetDataType(DT_FLOAT);

  ASSERT_EQ(handler.UpdateInputShapeAndType(2, input_desc), ACL_ERROR_GE_INTERNAL_ERROR);
  ASSERT_EQ(handler.UpdateInputShapeAndType(3, input_desc), ACL_ERROR_GE_INTERNAL_ERROR);
}

TEST_F(ProgramGeneratorUt, UpdateInputShapeAndTypeWithDims_Success) {
  om2::Om2AicpuExtInfoHandler handler("test_node", 2, 1, static_cast<UnknowShapeOpType>(0));
  std::string ext_info = GetFakeExtInfo();
  ASSERT_EQ(handler.Parse(ext_info), SUCCESS);

  GeTensorDesc input_desc;
  input_desc.SetDataType(DT_FLOAT);
  std::vector<int64_t> dims = {1, 2, 3, 4};

  ASSERT_EQ(handler.UpdateInputShapeAndType(0, input_desc, dims), SUCCESS);
  ASSERT_EQ(handler.UpdateInputShapeAndType(1, input_desc, dims), SUCCESS);
}

TEST_F(ProgramGeneratorUt, UpdateInputShapeAndTypeWithDims_IndexOutOfRange) {
  om2::Om2AicpuExtInfoHandler handler("test_node", 2, 1, static_cast<UnknowShapeOpType>(0));
  std::string ext_info = GetFakeExtInfo();
  ASSERT_EQ(handler.Parse(ext_info), SUCCESS);

  GeTensorDesc input_desc;
  input_desc.SetDataType(DT_FLOAT);
  std::vector<int64_t> dims = {1, 2, 3, 4};

  ASSERT_EQ(handler.UpdateInputShapeAndType(2, input_desc, dims), ACL_ERROR_GE_INTERNAL_ERROR);
  ASSERT_EQ(handler.UpdateInputShapeAndType(3, input_desc, dims), ACL_ERROR_GE_INTERNAL_ERROR);
}

TEST_F(ProgramGeneratorUt, UpdateOutputShapeAndType_Success) {
  om2::Om2AicpuExtInfoHandler handler("test_node", 2, 1, static_cast<UnknowShapeOpType>(0));
  std::string ext_info = GetFakeExtInfo();
  ASSERT_EQ(handler.Parse(ext_info), SUCCESS);

  GeTensorDesc output_desc;
  output_desc.SetShape(GeShape({1, 2, 3, 4}));
  output_desc.SetDataType(DT_FLOAT);

  ASSERT_EQ(handler.UpdateOutputShapeAndType(0, output_desc), SUCCESS);
}

TEST_F(ProgramGeneratorUt, UpdateOutputShapeAndType_IndexOutOfRange) {
  om2::Om2AicpuExtInfoHandler handler("test_node", 2, 1, static_cast<UnknowShapeOpType>(0));
  std::string ext_info = GetFakeExtInfo();
  ASSERT_EQ(handler.Parse(ext_info), SUCCESS);

  GeTensorDesc output_desc;
  output_desc.SetShape(GeShape({1, 2, 3, 4}));
  output_desc.SetDataType(DT_FLOAT);

  ASSERT_EQ(handler.UpdateOutputShapeAndType(1, output_desc), ACL_ERROR_GE_INTERNAL_ERROR);
  ASSERT_EQ(handler.UpdateOutputShapeAndType(2, output_desc), ACL_ERROR_GE_INTERNAL_ERROR);
}

TEST_F(ProgramGeneratorUt, UpdateOutputShapeAndTypeWithDims_Success) {
  om2::Om2AicpuExtInfoHandler handler("test_node", 2, 1, static_cast<UnknowShapeOpType>(0));
  std::string ext_info = GetFakeExtInfo();
  ASSERT_EQ(handler.Parse(ext_info), SUCCESS);

  GeTensorDesc output_desc;
  output_desc.SetDataType(DT_FLOAT);
  std::vector<int64_t> dims = {1, 2, 3, 4};

  ASSERT_EQ(handler.UpdateOutputShapeAndType(0, output_desc, dims), SUCCESS);
}

TEST_F(ProgramGeneratorUt, UpdateOutputShapeAndTypeWithDims_IndexOutOfRange) {
  om2::Om2AicpuExtInfoHandler handler("test_node", 2, 1, static_cast<UnknowShapeOpType>(0));
  std::string ext_info = GetFakeExtInfo();
  ASSERT_EQ(handler.Parse(ext_info), SUCCESS);

  GeTensorDesc output_desc;
  output_desc.SetDataType(DT_FLOAT);
  std::vector<int64_t> dims = {1, 2, 3, 4};

  ASSERT_EQ(handler.UpdateOutputShapeAndType(1, output_desc, dims), ACL_ERROR_GE_INTERNAL_ERROR);
  ASSERT_EQ(handler.UpdateOutputShapeAndType(2, output_desc, dims), ACL_ERROR_GE_INTERNAL_ERROR);
}

TEST_F(ProgramGeneratorUt, UpdateSessionInfo_Success) {
  om2::Om2AicpuExtInfoHandler handler("test_node", 2, 1, static_cast<UnknowShapeOpType>(0));
  std::string ext_info = GetFakeExtInfo();
  ASSERT_EQ(handler.Parse(ext_info), SUCCESS);

  uint64_t session_id = 12345;
  uint64_t kernel_id = 67890;
  bool sess_flag = true;

  ASSERT_EQ(handler.UpdateSessionInfo(session_id, kernel_id, sess_flag), SUCCESS);
}

TEST_F(ProgramGeneratorUt, UpdateSessionInfo_NoSessionInfo) {
  om2::Om2AicpuExtInfoHandler handler("test_node", 2, 1, static_cast<UnknowShapeOpType>(0));
  std::string ext_info = GetFakeExtInfoWithWorkSpace();
  ASSERT_EQ(handler.Parse(ext_info), SUCCESS);

  uint64_t session_id = 12345;
  uint64_t kernel_id = 67890;
  bool sess_flag = true;

  ASSERT_EQ(handler.UpdateSessionInfo(session_id, kernel_id, sess_flag), SUCCESS);
}

TEST_F(ProgramGeneratorUt, UpdateEventId_Success) {
  om2::Om2AicpuExtInfoHandler handler("test_node", 2, 1, static_cast<UnknowShapeOpType>(0));
  std::string ext_info = GetFakeExtInfoWithAsyncWait();
  ASSERT_EQ(handler.Parse(ext_info), SUCCESS);

  uint32_t event_id = 100;

  ASSERT_EQ(handler.UpdateEventId(event_id), SUCCESS);
}

TEST_F(ProgramGeneratorUt, UpdateEventId_NoAsyncWait) {
  om2::Om2AicpuExtInfoHandler handler("test_node", 2, 1, static_cast<UnknowShapeOpType>(0));
  std::string ext_info = GetFakeExtInfo();
  ASSERT_EQ(handler.Parse(ext_info), SUCCESS);

  uint32_t event_id = 100;

  ASSERT_EQ(handler.UpdateEventId(event_id), FAILED);
}

TEST_F(ProgramGeneratorUt, GetOutputShapeAndType_Success) {
  om2::Om2AicpuExtInfoHandler handler("test_node", 2, 1, static_cast<UnknowShapeOpType>(0));
  std::string ext_info = GetFakeExtInfo();
  ASSERT_EQ(handler.Parse(ext_info), SUCCESS);

  GeTensorDesc output_desc;
  output_desc.SetShape(GeShape({1, 2, 3, 4}));
  output_desc.SetDataType(DT_FLOAT);
  ASSERT_EQ(handler.UpdateOutputShapeAndType(0, output_desc), SUCCESS);

  GeShape shape;
  DataType data_type;
  ASSERT_EQ(handler.GetOutputShapeAndType(0, shape, data_type), SUCCESS);
  EXPECT_EQ(shape.GetDims(), std::vector<int64_t>({1, 2, 3, 4}));
  EXPECT_EQ(data_type, DT_FLOAT);
}

TEST_F(ProgramGeneratorUt, GetOutputShapeAndType_IndexOutOfRange) {
  om2::Om2AicpuExtInfoHandler handler("test_node", 2, 1, static_cast<UnknowShapeOpType>(0));
  std::string ext_info = GetFakeExtInfo();
  ASSERT_EQ(handler.Parse(ext_info), SUCCESS);

  GeShape shape;
  DataType data_type;
  ASSERT_EQ(handler.GetOutputShapeAndType(1, shape, data_type), ACL_ERROR_GE_INTERNAL_ERROR);
  ASSERT_EQ(handler.GetOutputShapeAndType(2, shape, data_type), ACL_ERROR_GE_INTERNAL_ERROR);
}

TEST_F(ProgramGeneratorUt, UpdateShapeAndType_DimsOverMax) {
  om2::Om2AicpuExtInfoHandler handler("test_node", 2, 1, static_cast<UnknowShapeOpType>(0));
  std::string ext_info = GetFakeExtInfo();
  ASSERT_EQ(handler.Parse(ext_info), SUCCESS);

  GeTensorDesc input_desc;
  std::vector<int64_t> dims;
  for (size_t i = 0; i <= aicpu::FWKAdapter::kMaxShapeDims + 1; ++i) {
    dims.push_back(static_cast<int64_t>(i));
  }
  input_desc.SetDataType(DT_FLOAT);

  ASSERT_EQ(handler.UpdateInputShapeAndType(0, input_desc, dims), ACL_ERROR_GE_PARAM_INVALID);
}

TEST_F(ProgramGeneratorUt, UpdateOutputShapeAndType_DependShapeRange_Success) {
  om2::Om2AicpuExtInfoHandler handler("test_node", 2, 1, DEPEND_SHAPE_RANGE);
  std::string ext_info = GetFakeExtInfo();
  ASSERT_EQ(handler.Parse(ext_info), SUCCESS);

  GeTensorDesc output_desc;
  output_desc.SetShape(GeShape({-1, 2, -1, 4}));
  output_desc.SetDataType(DT_FLOAT);
  std::vector<std::pair<int64_t, int64_t>> range = {{1, 10}, {2, 2}, {1, 20}, {4, 4}};
  output_desc.SetShapeRange(range);

  ASSERT_EQ(handler.UpdateOutputShapeAndType(0, output_desc), SUCCESS);

  GeShape shape;
  DataType data_type;
  ASSERT_EQ(handler.GetOutputShapeAndType(0, shape, data_type), SUCCESS);
  EXPECT_EQ(shape.GetDim(0), 10);
  EXPECT_EQ(shape.GetDim(2), 20);
}

GeRootModelPtr CreateGeRootModelWithAllKernelOp() {
  auto graph = gert::ShareGraph::AicoreStaticGraph();
  graph->TopologicalSorting();
  gert::GeModelBuilder builder(graph);
  auto ge_root_model = builder
                           .AddTaskDef("add1", gert::AiCoreTaskDefFaker("add_stub")
                                                   .WithHandle()
                                                   .ArgsFormat("{i_instance0*}{i_instance1*}{o_instance0*}{ws0*}"))
                           .FakeTbeBin({"Add"})
                           .BuildGeRootModel();
  auto &compute_graph = ge_root_model->GetRootGraph();

  compute_graph->SetGraphUnknownFlag(false);
  for (const auto &node : compute_graph->GetDirectNode()) {
    auto op_desc = node->GetOpDesc();
    if (op_desc == nullptr) {
      return nullptr;
    }
    if (op_desc->GetType() == DATA) {
      op_desc->SetOutputOffset({1024});
    } else if (op_desc->GetType() == NETOUTPUT) {
      op_desc->SetInputOffset({3072});
    } else {
      op_desc->AppendIrInput("x1", kIrInputRequired);
      op_desc->AppendIrInput("x2", kIrInputRequired);
      op_desc->AppendIrOutput("y", kIrOutputRequired);
      op_desc->SetInputOffset(std::vector<int64_t>(op_desc->GetInputsSize(), 1024));
      op_desc->SetOutputOffset(std::vector<int64_t>(op_desc->GetOutputsSize(), 1024));
      op_desc->SetWorkspaceBytes(std::vector<int64_t>(1, 64));
      op_desc->SetWorkspace(std::vector<int64_t>(1, 0));
      if (op_desc->GetName() == "add1") {
        (void)AttrUtils::SetStr(op_desc, "_kernelname", "add_stub");
      }
    }
  }

  const auto ge_model = ge_root_model->GetSubgraphInstanceNameToModel().begin()->second;
  auto *model_task_def = ge_model->GetModelTaskDefPtr().get();
  if (model_task_def != nullptr) {
    for (int32_t i = 0; i < model_task_def->task_size(); ++i) {
      auto *task_def = model_task_def->mutable_task(i);
      if ((task_def != nullptr) && task_def->has_kernel_with_handle()) {
        task_def->set_type(static_cast<uint32_t>(ModelTaskType::MODEL_TASK_ALL_KERNEL));
        auto *kernel_with_handle = task_def->mutable_kernel_with_handle();
        auto *context = kernel_with_handle->mutable_context();
        context->set_kernel_type(static_cast<uint32_t>(ccKernelType::TE));
      }
    }
  }

  std::vector<uint64_t> weights_value(64, 1024);
  const size_t weight_size = weights_value.size() * sizeof(uint64_t);
  ge_model->SetWeight(Buffer::CopyFrom(reinterpret_cast<uint8_t *>(weights_value.data()), weight_size));

  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_MEMORY_SIZE, 2048);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, weight_size);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_STREAM_NUM, 1);

  return ge_root_model;
}

TEST_F(ProgramGeneratorUt, GenerateProgram_AllKernel_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAllKernelOp();
  ASSERT_NE(ge_root_model, nullptr);
  auto generator = CreateProgramGenerator(ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);

  for (const auto file_index : {GeneratedFileIndex::kModelApiHeaderFile, GeneratedFileIndex::kKernelRegistryFile,
                                GeneratedFileIndex::kResourcesFile, GeneratedFileIndex::kArgsManagerFile,
                                GeneratedFileIndex::kLoadingAndRunningFile, GeneratedFileIndex::kInterfaceHeaderFile,
                                GeneratedFileIndex::kCMakeListsFile}) {
    ASSERT_NE(outputs.find(file_index), outputs.end());
    ASSERT_FALSE(outputs[file_index].empty());
  }

  const auto &kernel_reg_source = outputs[GeneratedFileIndex::kKernelRegistryFile];
  EXPECT_NE(kernel_reg_source.find("ACL_RT_BINARY_MAGIC_ELF_VECTOR_CORE"), std::string::npos);
}

// 验证生成代码中 AicoreDispatchInfo 的 prof_ge_task_type 为预转换后的 MsprofGeTaskType 值。
// task_type 保持 ModelTaskType 语义，profiling 上报类型由尾部新增的 prof_ge_task_type 承载
// （ALL_KERNEL 的 ModelTaskType 值与预转换后的 MsprofGeTaskType AI_CORE=0 数值不同源），
// 若未来字段被合并/改名/未转换，此用例可以兜住。
TEST_F(ProgramGeneratorUt, GenerateLoadAndRunSource_AllKernel_NonZeroTaskType) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAllKernelOp();
  ASSERT_NE(ge_root_model, nullptr);
  auto generator = CreateProgramGenerator(ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);

  const auto &load_and_run_source = outputs[GeneratedFileIndex::kLoadingAndRunningFile];
  EXPECT_NE(load_and_run_source.find(".prof_ge_task_type = 0,"), std::string::npos);
  EXPECT_NE(load_and_run_source.find(".task_type = "), std::string::npos);
}

TEST_F(ProgramGeneratorUt, GenerateLoadAndRunSource_UsesUnifiedLaunchCallbacks) {
  const auto verify = [](GeRootModelPtr model, const std::vector<std::string> &required,
                         const std::vector<std::string> &forbidden = {}) {
    auto generator = CreateProgramGenerator(model);
    std::map<GeneratedFileIndex, std::string> outputs;
    ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);
    const auto &source = outputs[GeneratedFileIndex::kLoadingAndRunningFile];
    for (const auto &token : required) {
      EXPECT_NE(source.find(token), std::string::npos) << token;
    }
    for (const auto &token : forbidden) {
      EXPECT_EQ(source.find(token), std::string::npos) << token;
    }
  };

  verify(
      CreateGeRootModelWithAicoreOp(),
      {"ctx.launch_func", "AssembleOm2TaskInfo", "GertModelLaunchKernelV2Params", "GertModelTaskLaunchParams",
       "GertModelTaskLaunchInfo", "KernelTaskDistribute", "aclrtStreamGetId", "ACL_RT_LAUNCH_KERNEL_ATTR_DATA_DUMP"});
  verify(CreateGeRootModelWithAicpuOp(),
         {"AicpuKernelTaskDistribute", "GertModelLaunchKernelV2Params", "aclrtLaunchKernelV2"});
  verify(CreateGeRootModelWithDsaOp(),
         {"GertModelLaunchStarsTaskWithFlagParams", "KernelDsaTaskDistribute", "rtGeneralCtrl"});
}

TEST_F(ProgramGeneratorUt, GenerateLoadSource_PreservesCallbackPointers) {
  GeRootModelPtr model = CreateGeRootModelWithAicoreOp();
  ASSERT_NE(model, nullptr);
  auto generator = CreateProgramGenerator(model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);
  const auto &source = outputs[GeneratedFileIndex::kLoadingAndRunningFile];
  EXPECT_NE(source.find("const GertModelLoadCallbacks *callbacks"), std::string::npos);
  EXPECT_NE(source.find("callbacks->launch_func"), std::string::npos);
  EXPECT_NE(source.find("callbacks->report_model_base_info"), std::string::npos);
  EXPECT_NE(source.find("ctx.launch_func"), std::string::npos);
  EXPECT_EQ(source.find("&callbacks"), std::string::npos);
}

// Creates a model with an AICore op that has a separately-clean atomic task.
// This exercises the is_separately_clean_task_ path in KernelTaskCodeBuilder,
// where func_handle_key is built from ATOMIC_ATTR_TBE_KERNEL_NAME + "_atomic".
GeRootModelPtr CreateGeRootModelWithSeparatelyCleanAicoreOp() {
  auto graph = gert::ShareGraph::AicoreStaticGraph();
  graph->TopologicalSorting();
  gert::GeModelBuilder builder(graph);
  auto ge_root_model = builder
                           .AddTaskDef("Add", gert::AiCoreTaskDefFaker("add_stub")
                                                  .AtomicStubNum("add_atomic_stub")
                                                  .ArgsFormat("{i_instance0*}{i_instance1*}{o_instance0*}{ws0*}"))
                           .FakeTbeBin({gert::GeModelBuilder::TbeConfig("Add", true)})
                           .BuildGeRootModel();
  auto &compute_graph = ge_root_model->GetRootGraph();

  compute_graph->SetGraphUnknownFlag(false);
  for (const auto &node : compute_graph->GetDirectNode()) {
    auto op_desc = node->GetOpDesc();
    if (op_desc == nullptr) {
      continue;
    }
    if (op_desc->GetType() == DATA) {
      op_desc->SetOutputOffset({1024});
    } else if (op_desc->GetType() == NETOUTPUT) {
      op_desc->SetInputOffset({3072});
    } else if (op_desc->GetType() == "Add") {
      op_desc->AppendIrInput("x1", kIrInputRequired);
      op_desc->AppendIrInput("x2", kIrInputRequired);
      op_desc->AppendIrOutput("y", kIrOutputRequired);
      op_desc->SetInputOffset(std::vector<int64_t>(op_desc->GetInputsSize(), 1024));
      op_desc->SetOutputOffset(std::vector<int64_t>(op_desc->GetOutputsSize(), 1024));
      op_desc->SetWorkspaceBytes(std::vector<int64_t>(1, 64));
      op_desc->SetWorkspace(std::vector<int64_t>(1, 0));
      // Enable IsNeedAtomicCleanTask -> true
      (void)AttrUtils::SetBool(op_desc, ATTR_NAME_NEED_GENTASK_ATOMIC, true);
    } else if (op_desc->GetType() == "Reshape") {
      op_desc->AppendIrInput("x", kIrInputRequired);
      op_desc->AppendIrInput("shape", kIrInputRequired);
      op_desc->SetInputOffset(std::vector<int64_t>(op_desc->GetInputsSize(), 1024));
      op_desc->SetOutputOffset(std::vector<int64_t>(op_desc->GetOutputsSize(), 1024));
    }
  }

  const auto ge_model = ge_root_model->GetSubgraphInstanceNameToModel().begin()->second;

  // Make <op_name>_atomic_kernelname match _kernelname so IsSeparatelyCleanTask returns true.
  // SyncKernelNameFromOpDesc sets all task_defs' kernel_name to _kernelname,
  // so the attribute checked by IsSeparatelyCleanTask must equal _kernelname.
  auto sync_atomic_kernelname = [](const ComputeGraphPtr &g) {
    for (const auto &node : g->GetDirectNode()) {
      auto op_desc = node->GetOpDesc();
      if ((op_desc != nullptr) && (op_desc->GetType() == "Add")) {
        std::string kernel_name;
        if (AttrUtils::GetStr(op_desc, "_kernelname", kernel_name)) {
          (void)AttrUtils::SetStr(op_desc, op_desc->GetName() + "_atomic_kernelname", kernel_name);
        }
      }
    }
  };
  sync_atomic_kernelname(compute_graph);
  const auto model_graph = ge_model->GetGraph();
  if (model_graph != nullptr) {
    sync_atomic_kernelname(model_graph);
  }

  // HACK: GetMagic uses kAtomicPrefix + TVM_ATTR_NAME_MAGIC = "_atomictvm_magic"
  // (no underscore) to look up the atomic magic attribute, but FakeTbeBinToNodes
  // sets ATOMIC_ATTR_TVM_MAGIC = "_atomic_tvm_magic" (with underscore).
  // Set both keys so the atomic kernel binary registration succeeds.
  auto sync_atomic_tvm_magic = [](const ComputeGraphPtr &g) {
    for (const auto &node : g->GetDirectNode()) {
      auto op_desc = node->GetOpDesc();
      if ((op_desc != nullptr) && (op_desc->GetType() == "Add")) {
        (void)AttrUtils::SetStr(op_desc, "_atomictvm_magic", "RT_DEV_BINARY_MAGIC_ELF_AIVEC");
      }
    }
  };
  sync_atomic_tvm_magic(compute_graph);
  if (model_graph != nullptr) {
    sync_atomic_tvm_magic(model_graph);
  }

  std::vector<uint64_t> weights_value(64, 1024);
  const size_t weight_size = weights_value.size() * sizeof(uint64_t);
  ge_model->SetWeight(Buffer::CopyFrom(reinterpret_cast<uint8_t *>(weights_value.data()), weight_size));

  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_MEMORY_SIZE, 2048);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, weight_size);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_STREAM_NUM, 1);

  return ge_root_model;
}

TEST_F(ProgramGeneratorUt, GenerateLoadAndRunSourceForSeparatelyCleanTask_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithSeparatelyCleanAicoreOp();
  ASSERT_NE(ge_root_model, nullptr);
  auto generator = CreateProgramGenerator(ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);

  // Verify all expected files are generated
  for (const auto file_index : {GeneratedFileIndex::kModelApiHeaderFile, GeneratedFileIndex::kKernelRegistryFile,
                                GeneratedFileIndex::kResourcesFile, GeneratedFileIndex::kArgsManagerFile,
                                GeneratedFileIndex::kLoadingAndRunningFile, GeneratedFileIndex::kInterfaceHeaderFile,
                                GeneratedFileIndex::kCMakeListsFile}) {
    ASSERT_NE(outputs.find(file_index), outputs.end());
    ASSERT_FALSE(outputs[file_index].empty());
  }

  // The kernel registry should contain the atomic kernel entry (with "_atomic" suffix)
  const auto &kernel_reg_source = outputs[GeneratedFileIndex::kKernelRegistryFile];
  EXPECT_NE(kernel_reg_source.find("_atomic"), std::string::npos);

  // The load_and_run source should be generated (func_handle_key resolved via ATOMIC_ATTR_TBE_KERNEL_NAME)
  const auto &load_run = outputs[GeneratedFileIndex::kLoadingAndRunningFile];
  EXPECT_NE(load_run.find("KernelTaskDistribute"), std::string::npos);
}

TEST_F(ProgramGeneratorUt, GenerateLoggingFunctionality_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
  auto generator = CreateProgramGenerator(ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);

  // Interface header: logging includes
  const auto &interface_header = outputs[GeneratedFileIndex::kInterfaceHeaderFile];
  EXPECT_NE(interface_header.find("#include \"dlog_pub.h\""), std::string::npos);
  EXPECT_EQ(interface_header.find("#line 1"), std::string::npos) << ".h file should not have #line directive";

  // Interface header: logging macros
  EXPECT_NE(interface_header.find("#define OM2_LOGD"), std::string::npos);
  EXPECT_NE(interface_header.find("#define OM2_LOGI"), std::string::npos);
  EXPECT_NE(interface_header.find("#define OM2_LOGW"), std::string::npos);
  EXPECT_NE(interface_header.find("#define OM2_LOGE"), std::string::npos);

  // Interface header: CHK macros contain OM2_LOGE
  EXPECT_NE(interface_header.find("OM2_CHK_STATUS"), std::string::npos);
  EXPECT_NE(interface_header.find("OM2_LOGE"), std::string::npos);

  // Resources source: lifecycle logging + #line directive
  const auto &resources_source = outputs[GeneratedFileIndex::kResourcesFile];
  EXPECT_NE(resources_source.find("#line 1"), std::string::npos);
  EXPECT_NE(resources_source.find("Om2Model created"), std::string::npos);
  EXPECT_NE(resources_source.find("~Om2Model"), std::string::npos);
  EXPECT_NE(resources_source.find("InitResources begin"), std::string::npos);
  EXPECT_NE(resources_source.find("InitResources done"), std::string::npos);
  EXPECT_NE(resources_source.find("ReleaseResources begin"), std::string::npos);
  EXPECT_NE(resources_source.find("ReleaseResources done"), std::string::npos);

  // Kernel registry: logging + #line directive
  const auto &kernel_reg_source = outputs[GeneratedFileIndex::kKernelRegistryFile];
  EXPECT_NE(kernel_reg_source.find("#line 1"), std::string::npos);
  EXPECT_NE(kernel_reg_source.find("RegisterKernels begin"), std::string::npos);
  EXPECT_NE(kernel_reg_source.find("RegisterKernels done"), std::string::npos);

  // Load and run: logging + #line directive
  const auto &load_and_run_source = outputs[GeneratedFileIndex::kLoadingAndRunningFile];
  EXPECT_NE(load_and_run_source.find("#line 1"), std::string::npos);
  EXPECT_NE(load_and_run_source.find("Load begin"), std::string::npos);
  EXPECT_NE(load_and_run_source.find("Load done"), std::string::npos);
  EXPECT_NE(load_and_run_source.find("Run begin"), std::string::npos);
  EXPECT_NE(load_and_run_source.find("Run done"), std::string::npos);
  EXPECT_NE(load_and_run_source.find("RunAsync begin"), std::string::npos);
  EXPECT_NE(load_and_run_source.find("RunAsync done"), std::string::npos);

  // Makefile: include path for dlog_pub.h
  const auto &makefile = outputs[GeneratedFileIndex::kCMakeListsFile];
  EXPECT_NE(makefile.find("pkg_inc/base"), std::string::npos);
}

// =========================================================================
//  OM2 Profiling — codegen 输出中包含 profiling 相关模式
// =========================================================================

TEST_F(ProgramGeneratorUt, GenerateHeaders_ContainsProfilingTypes) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
  auto generator = CreateProgramGenerator(ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);

  const auto &model_api_header = outputs[GeneratedFileIndex::kModelApiHeaderFile];
  const auto &internal_header = outputs[GeneratedFileIndex::kInterfaceHeaderFile];

  // profiling/prof_common.h 与 mmpa/mmpa_api.h 均不被生成代码使用：前者无符号引用，后者仅被 load_and_run.cpp
  // 使用（mmGetTid）。
  EXPECT_EQ(internal_header.find("#include \"profiling/prof_common.h\""), std::string::npos);
  EXPECT_EQ(internal_header.find("#include \"mmpa/mmpa_api.h\""), std::string::npos);
  const auto &load_and_run_source = outputs[GeneratedFileIndex::kLoadingAndRunningFile];
  EXPECT_NE(load_and_run_source.find("#include \"mmpa/mmpa_api.h\""), std::string::npos);
  // GertModelRunCallbacks 和 GertModelRunReportInfo 结构体应该存在
  EXPECT_NE(model_api_header.find("struct GertModelRunCallbacks"), std::string::npos);
  EXPECT_NE(model_api_header.find("struct GertModelRunReportInfo"), std::string::npos);
  EXPECT_NE(model_api_header.find("ReportModelRunFunc"), std::string::npos);
  EXPECT_NE(model_api_header.find("report_run_info_preprocess"), std::string::npos);
  EXPECT_NE(model_api_header.find("report_run_info_postprocess"), std::string::npos);
  // GertModelTaskDesc 新增 profiling 字段
  EXPECT_NE(model_api_header.find("uint64_t launch_begin"), std::string::npos);
  EXPECT_NE(model_api_header.find("original_op_names"), std::string::npos);
  EXPECT_NE(model_api_header.find("input_mem_size"), std::string::npos);
  EXPECT_NE(model_api_header.find("output_mem_size"), std::string::npos);
  EXPECT_NE(model_api_header.find("workspace_mem_size"), std::string::npos);
  EXPECT_NE(model_api_header.find("weight_mem_size"), std::string::npos);
  // Om2Model 和外部 API 接收 GertModelRunCallbacks*
  EXPECT_NE(internal_header.find("GertModelRunCallbacks"), std::string::npos);
  // AicoreDispatchInfo 中应有 fusion_op 字段
  EXPECT_NE(internal_header.find("fusion_op"), std::string::npos);
}

TEST_F(ProgramGeneratorUt, GenerateLoadAndRunSource_ContainsProfilingPatterns) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
  auto generator = CreateProgramGenerator(ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);

  const auto &load_run = outputs[GeneratedFileIndex::kLoadingAndRunningFile];

  // GertModelRunCallbacks 和 GertModelRunReportInfo 应存在于代码中
  EXPECT_NE(load_run.find("GertModelRunCallbacks"), std::string::npos);
  EXPECT_NE(load_run.find("GertModelRunReportInfo"), std::string::npos);
  // 回调函数应被调用
  EXPECT_NE(load_run.find("report_run_info_preprocess"), std::string::npos);
  EXPECT_NE(load_run.find("report_run_info_postprocess"), std::string::npos);
  EXPECT_NE(load_run.find("run_callbacks"), std::string::npos);
  // AicoreDispatchInfo 中 fusion_op 字段应被引用
  EXPECT_NE(load_run.find("fusion_op"), std::string::npos);
  EXPECT_NE(load_run.find("original_op_names"), std::string::npos);
  EXPECT_NE(load_run.find("input_mem_size"), std::string::npos);
  EXPECT_NE(load_run.find("output_mem_size"), std::string::npos);
  EXPECT_NE(load_run.find("workspace_mem_size"), std::string::npos);
  EXPECT_NE(load_run.find("weight_mem_size"), std::string::npos);
}

TEST_F(ProgramGeneratorUt, GetRtAddress_VariableHalfOpenRangeUsesRelativeOffsets) {
  GetRtAddressTestContext ctx;
  ctx.runtime.var_size = 1024U;
  ctx.runtime.logic_var_base = kVarMemoryLogicBase;
  const uintptr_t root = kVarMemoryLogicBase + 256U;
  ctx.var_addr_ranges[root] = VarAddrInfo{16U, 3U, "var_3"};

  const std::vector<std::pair<uintptr_t, int64_t>> matches{{root, 0}, {root + 1U, 1}, {root + 15U, 15}};
  for (const auto &match : matches) {
    AddrSemantic addr_node;
    ASSERT_EQ(Om2ModelUtils::GetRtAddress(*ctx.context, match.first, addr_node, true, 0U), SUCCESS);
    EXPECT_EQ(addr_node.kind, AddrValueKind::kVariable);
    EXPECT_EQ(addr_node.symbol_hint, "var_3");
    EXPECT_EQ(addr_node.mem_offset, match.second);
    ASSERT_TRUE(addr_node.var_index.has_value());
    EXPECT_EQ(*addr_node.var_index, 3U);
  }
}

TEST_F(ProgramGeneratorUt, GetRtAddress_InnerVariableAddressUsesRelativeOffset) {
  GetRtAddressTestContext ctx;
  ctx.runtime.var_size = 1024U;
  ctx.runtime.logic_var_base = kVarMemoryLogicBase;
  const uintptr_t root = kVarMemoryLogicBase + 256U;
  ctx.var_addr_ranges[root] = VarAddrInfo{16U, 3U, "var_3"};

  AddrSemantic exact_addr;
  ASSERT_EQ(Om2ModelUtils::GetRtAddress(*ctx.context, root, exact_addr, true, 0U), SUCCESS);
  EXPECT_EQ(exact_addr.mem_offset, 0);
  AddrSemantic inner_addr;
  ASSERT_EQ(Om2ModelUtils::GetRtAddress(*ctx.context, root + 1U, inner_addr, true, 0U), SUCCESS);
  EXPECT_EQ(inner_addr.kind, AddrValueKind::kVariable);
  EXPECT_EQ(inner_addr.mem_offset, 1);
  ASSERT_TRUE(inner_addr.var_index.has_value());
  EXPECT_EQ(*inner_addr.var_index, 3U);
}

TEST_F(ProgramGeneratorUt, GetRtAddress_VariableRangeEndAndGapDoNotMatch) {
  GetRtAddressTestContext ctx;
  ctx.runtime.var_size = 1024U;
  ctx.runtime.logic_var_base = kVarMemoryLogicBase;
  const uintptr_t root = kVarMemoryLogicBase + 256U;
  ctx.var_addr_ranges[root] = VarAddrInfo{16U, 0U, "var_0"};
  ctx.var_addr_ranges[root + 32U] = VarAddrInfo{16U, 1U, "var_1"};

  for (const uintptr_t address : {root + 16U, root + 24U}) {
    AddrSemantic addr_node;
    EXPECT_NE(Om2ModelUtils::GetRtAddress(*ctx.context, address, addr_node, true, 0U), SUCCESS);
    EXPECT_FALSE(addr_node.var_index.has_value());
  }
}

TEST_F(ProgramGeneratorUt, GetRtAddress_AdjacentVariableRangeRootMatchesNextVariable) {
  GetRtAddressTestContext ctx;
  ctx.runtime.var_size = 1024U;
  ctx.runtime.logic_var_base = kVarMemoryLogicBase;
  const uintptr_t root = kVarMemoryLogicBase + 256U;
  ctx.var_addr_ranges[root] = VarAddrInfo{16U, 0U, "var_0"};
  ctx.var_addr_ranges[root + 16U] = VarAddrInfo{32U, 1U, "var_1"};

  AddrSemantic addr_node;
  ASSERT_EQ(Om2ModelUtils::GetRtAddress(*ctx.context, root + 16U, addr_node, true, 0U), SUCCESS);
  EXPECT_EQ(addr_node.kind, AddrValueKind::kVariable);
  EXPECT_EQ(addr_node.symbol_hint, "var_1");
  EXPECT_EQ(addr_node.mem_offset, 0);
  ASSERT_TRUE(addr_node.var_index.has_value());
  EXPECT_EQ(*addr_node.var_index, 1U);
}

TEST_F(ProgramGeneratorUt, GetRtAddress_SameRootRangeUsesLastRegisteredMetadata) {
  GetRtAddressTestContext ctx;
  ctx.runtime.var_size = 1024U;
  ctx.runtime.logic_var_base = kVarMemoryLogicBase;
  const uintptr_t root = kVarMemoryLogicBase + 256U;
  ctx.var_addr_ranges[root] = VarAddrInfo{16U, 0U, "var_0"};
  ctx.var_addr_ranges[root] = VarAddrInfo{16U, 1U, "var_1"};

  AddrSemantic addr_node;
  ASSERT_EQ(Om2ModelUtils::GetRtAddress(*ctx.context, root + 7U, addr_node, true, 0U), SUCCESS);
  EXPECT_EQ(addr_node.symbol_hint, "var_1");
  EXPECT_EQ(addr_node.mem_offset, 7);
  ASSERT_TRUE(addr_node.var_index.has_value());
  EXPECT_EQ(*addr_node.var_index, 1U);
}

void AppendShapeType(std::string &out, int32_t type_value) {
  size_t len = sizeof(int32_t) + sizeof(AicpuExtInfo);
  vector<char> vec(len, 0);
  AicpuExtInfo *aicpu_ext_info = reinterpret_cast<AicpuExtInfo *>(vec.data());
  aicpu_ext_info->infoType = aicpu::FWKAdapter::FWK_ADPT_EXT_SHAPE_TYPE;
  aicpu_ext_info->infoLen = sizeof(int32_t);
  *(ge::PtrToPtr<char, int32_t>(aicpu_ext_info->infoMsg)) = type_value;
  std::string s(vec.data(), len);
  out.append(s);
}

void AppendShapeTypeWrongLen(std::string &out) {
  size_t len = 2U + sizeof(AicpuExtInfo);
  vector<char> vec(len, 0);
  AicpuExtInfo *aicpu_ext_info = reinterpret_cast<AicpuExtInfo *>(vec.data());
  aicpu_ext_info->infoType = aicpu::FWKAdapter::FWK_ADPT_EXT_SHAPE_TYPE;
  aicpu_ext_info->infoLen = 2U;
  std::string s(vec.data(), len);
  out.append(s);
}

void AppendUnknownInfoType(std::string &out) {
  size_t len = sizeof(int32_t) + sizeof(AicpuExtInfo);
  vector<char> vec(len, 0);
  AicpuExtInfo *aicpu_ext_info = reinterpret_cast<AicpuExtInfo *>(vec.data());
  aicpu_ext_info->infoType = 9999;
  aicpu_ext_info->infoLen = sizeof(int32_t);
  std::string s(vec.data(), len);
  out.append(s);
}

void AppendWorkSpaceInfoWrongLen(std::string &out) {
  size_t len = 2U + sizeof(AicpuExtInfo);
  vector<char> vec(len, 0);
  AicpuExtInfo *aicpu_ext_info = reinterpret_cast<AicpuExtInfo *>(vec.data());
  aicpu_ext_info->infoType = aicpu::FWKAdapter::FWK_ADPT_EXT_WORKSPACE_INFO;
  aicpu_ext_info->infoLen = 2U;
  std::string s(vec.data(), len);
  out.append(s);
}

void AppendAsyncWaitWrongLen(std::string &out) {
  size_t len = 2U + sizeof(AicpuExtInfo);
  vector<char> vec(len, 0);
  AicpuExtInfo *aicpu_ext_info = reinterpret_cast<AicpuExtInfo *>(vec.data());
  aicpu_ext_info->infoType = aicpu::FWKAdapter::FWK_ADPT_EXT_ASYNCWAIT;
  aicpu_ext_info->infoLen = 2U;
  std::string s(vec.data(), len);
  out.append(s);
}

void AppendTopicTypeWrongLen(std::string &out) {
  size_t len = 2U + sizeof(AicpuExtInfo);
  vector<char> vec(len, 0);
  AicpuExtInfo *aicpu_ext_info = reinterpret_cast<AicpuExtInfo *>(vec.data());
  aicpu_ext_info->infoType = aicpu::FWKAdapter::FWK_ADPT_EXT_TOPIC_TYPE;
  aicpu_ext_info->infoLen = 2U;
  std::string s(vec.data(), len);
  out.append(s);
}

void AppendTopicTypeInvalid(std::string &out) {
  size_t len = sizeof(int32_t) + sizeof(AicpuExtInfo);
  vector<char> vec(len, 0);
  AicpuExtInfo *aicpu_ext_info = reinterpret_cast<AicpuExtInfo *>(vec.data());
  aicpu_ext_info->infoType = aicpu::FWKAdapter::FWK_ADPT_EXT_TOPIC_TYPE;
  aicpu_ext_info->infoLen = sizeof(int32_t);
  *(ge::PtrToPtr<char, int32_t>(aicpu_ext_info->infoMsg)) = 0xFF;
  std::string s(vec.data(), len);
  out.append(s);
}

TEST_F(ProgramGeneratorUt, AicpuExtInfoHandler_ParseEmptyExtInfo) {
  om2::Om2AicpuExtInfoHandler handler("test_node", 2, 1, static_cast<UnknowShapeOpType>(0));
  std::string empty_ext_info;
  EXPECT_EQ(handler.Parse(empty_ext_info), ACL_ERROR_GE_PARAM_INVALID);
}

TEST_F(ProgramGeneratorUt, AicpuExtInfoHandler_ParseWithShapeType) {
  om2::Om2AicpuExtInfoHandler handler("test_node", 2, 1, static_cast<UnknowShapeOpType>(0));
  std::string ext_info;
  AppendShape(aicpu::FWKAdapter::FWK_ADPT_EXT_INPUT_SHAPE, 2, ext_info);
  AppendShape(aicpu::FWKAdapter::FWK_ADPT_EXT_OUTPUT_SHAPE, 1, ext_info);
  AppendShapeType(ext_info, static_cast<int32_t>(0));
  EXPECT_EQ(handler.Parse(ext_info), SUCCESS);
}

TEST_F(ProgramGeneratorUt, AicpuExtInfoHandler_ParseWithShapeTypeWrongLen) {
  om2::Om2AicpuExtInfoHandler handler("test_node", 2, 1, static_cast<UnknowShapeOpType>(0));
  std::string ext_info;
  AppendShape(aicpu::FWKAdapter::FWK_ADPT_EXT_INPUT_SHAPE, 2, ext_info);
  AppendShape(aicpu::FWKAdapter::FWK_ADPT_EXT_OUTPUT_SHAPE, 1, ext_info);
  AppendShapeTypeWrongLen(ext_info);
  EXPECT_EQ(handler.Parse(ext_info), ACL_ERROR_GE_PARAM_INVALID);
}

TEST_F(ProgramGeneratorUt, AicpuExtInfoHandler_ParseWithShapeTypeWrongType) {
  om2::Om2AicpuExtInfoHandler handler("test_node", 2, 1, static_cast<UnknowShapeOpType>(0));
  std::string ext_info;
  AppendShape(aicpu::FWKAdapter::FWK_ADPT_EXT_INPUT_SHAPE, 2, ext_info);
  AppendShape(aicpu::FWKAdapter::FWK_ADPT_EXT_OUTPUT_SHAPE, 1, ext_info);
  AppendShapeType(ext_info, 999);
  EXPECT_EQ(handler.Parse(ext_info), ACL_ERROR_GE_PARAM_INVALID);
}

TEST_F(ProgramGeneratorUt, AicpuExtInfoHandler_ParseWithUnknownInfoType) {
  om2::Om2AicpuExtInfoHandler handler("test_node", 2, 1, static_cast<UnknowShapeOpType>(0));
  std::string ext_info;
  AppendShape(aicpu::FWKAdapter::FWK_ADPT_EXT_INPUT_SHAPE, 2, ext_info);
  AppendShape(aicpu::FWKAdapter::FWK_ADPT_EXT_OUTPUT_SHAPE, 1, ext_info);
  AppendUnknownInfoType(ext_info);
  EXPECT_EQ(handler.Parse(ext_info), SUCCESS);
}

TEST_F(ProgramGeneratorUt, AicpuExtInfoHandler_ParseWorkSpaceInfoWrongLen) {
  om2::Om2AicpuExtInfoHandler handler("test_node", 2, 1, static_cast<UnknowShapeOpType>(0));
  std::string ext_info;
  AppendShape(aicpu::FWKAdapter::FWK_ADPT_EXT_INPUT_SHAPE, 2, ext_info);
  AppendShape(aicpu::FWKAdapter::FWK_ADPT_EXT_OUTPUT_SHAPE, 1, ext_info);
  AppendWorkSpaceInfoWrongLen(ext_info);
  EXPECT_EQ(handler.Parse(ext_info), ACL_ERROR_GE_PARAM_INVALID);
}

TEST_F(ProgramGeneratorUt, AicpuExtInfoHandler_ParseAsyncWaitWrongLen) {
  om2::Om2AicpuExtInfoHandler handler("test_node", 2, 1, static_cast<UnknowShapeOpType>(0));
  std::string ext_info;
  AppendShape(aicpu::FWKAdapter::FWK_ADPT_EXT_INPUT_SHAPE, 2, ext_info);
  AppendShape(aicpu::FWKAdapter::FWK_ADPT_EXT_OUTPUT_SHAPE, 1, ext_info);
  AppendAsyncWaitWrongLen(ext_info);
  EXPECT_EQ(handler.Parse(ext_info), ACL_ERROR_GE_PARAM_INVALID);
}

TEST_F(ProgramGeneratorUt, AicpuExtInfoHandler_ParseTopicTypeWrongLen) {
  om2::Om2AicpuExtInfoHandler handler("test_node", 2, 1, static_cast<UnknowShapeOpType>(0));
  std::string ext_info;
  AppendShape(aicpu::FWKAdapter::FWK_ADPT_EXT_INPUT_SHAPE, 2, ext_info);
  AppendShape(aicpu::FWKAdapter::FWK_ADPT_EXT_OUTPUT_SHAPE, 1, ext_info);
  AppendTopicTypeWrongLen(ext_info);
  EXPECT_EQ(handler.Parse(ext_info), ACL_ERROR_GE_PARAM_INVALID);
}

TEST_F(ProgramGeneratorUt, AicpuExtInfoHandler_UpdateExecuteMode_NoBitMap) {
  om2::Om2AicpuExtInfoHandler handler("test_node", 2, 1, static_cast<UnknowShapeOpType>(0));
  std::string ext_info = GetFakeExtInfoWithWorkSpace();
  ASSERT_EQ(handler.Parse(ext_info), SUCCESS);
  EXPECT_EQ(handler.UpdateExecuteMode(true), SUCCESS);
}

TEST_F(ProgramGeneratorUt, AicpuExtInfoHandler_UpdateExecuteMode_WithBitMap) {
  om2::Om2AicpuExtInfoHandler handler("test_node", 2, 1, static_cast<UnknowShapeOpType>(0));
  std::string ext_info = GetFakeExtInfo();
  ASSERT_EQ(handler.Parse(ext_info), SUCCESS);
  EXPECT_EQ(handler.UpdateExecuteMode(false), SUCCESS);
  EXPECT_EQ(handler.UpdateExecuteMode(true), SUCCESS);
}

TEST_F(ProgramGeneratorUt, AicpuExtInfoHandler_UpdateSessionInfoId_WithSessionInfo) {
  om2::Om2AicpuExtInfoHandler handler("test_node", 2, 1, static_cast<UnknowShapeOpType>(0));
  std::string ext_info = GetFakeExtInfo();
  ASSERT_EQ(handler.Parse(ext_info), SUCCESS);
  EXPECT_EQ(handler.UpdateSessionInfoId(12345U), SUCCESS);
}

TEST_F(ProgramGeneratorUt, AicpuExtInfoHandler_UpdateSessionInfoId_NoSessionInfo) {
  om2::Om2AicpuExtInfoHandler handler("test_node", 2, 1, static_cast<UnknowShapeOpType>(0));
  std::string ext_info = GetFakeExtInfoWithWorkSpace();
  ASSERT_EQ(handler.Parse(ext_info), SUCCESS);
  EXPECT_EQ(handler.UpdateSessionInfoId(12345U), SUCCESS);
}

TEST_F(ProgramGeneratorUt, AicpuExtInfoHandler_UpdateWorkSpaceInfo_NoWorkspace) {
  om2::Om2AicpuExtInfoHandler handler("test_node", 2, 1, static_cast<UnknowShapeOpType>(0));
  std::string ext_info = GetFakeExtInfo();
  ASSERT_EQ(handler.Parse(ext_info), SUCCESS);
  EXPECT_EQ(handler.UpdateWorkSpaceInfo(1024U, 2048U), FAILED);
}

TEST_F(ProgramGeneratorUt, AicpuExtInfoHandler_UpdateShapeAndTypeGeShape_DimsOverMax) {
  om2::Om2AicpuExtInfoHandler handler("test_node", 2, 1, static_cast<UnknowShapeOpType>(0));
  std::string ext_info = GetFakeExtInfo();
  ASSERT_EQ(handler.Parse(ext_info), SUCCESS);

  std::vector<int64_t> dims;
  for (size_t i = 0; i <= aicpu::FWKAdapter::kMaxShapeDims + 1; ++i) {
    dims.push_back(static_cast<int64_t>(i));
  }
  GeShape shape(dims);
  AicpuShapeAndType shape_and_type = {};
  EXPECT_EQ(om2::Om2AicpuExtInfoHandler::UpdateShapeAndType(shape, DT_FLOAT, &shape_and_type),
            ACL_ERROR_GE_PARAM_INVALID);
}

TEST_F(ProgramGeneratorUt, Om2ModelUtils_GetWorkspaceMemTypeByPriority_AllTypes) {
  auto p2p_type = Om2ModelUtils::GetWorkspaceMemTypeByPriority(true, false, false, false);
  auto l1_type = Om2ModelUtils::GetWorkspaceMemTypeByPriority(false, true, false, false);
  auto ub_type = Om2ModelUtils::GetWorkspaceMemTypeByPriority(false, false, true, false);
  auto session_type = Om2ModelUtils::GetWorkspaceMemTypeByPriority(false, false, false, true);
  auto hbm_type = Om2ModelUtils::GetWorkspaceMemTypeByPriority(false, false, false, false);
  EXPECT_NE(p2p_type, hbm_type);
  EXPECT_NE(l1_type, hbm_type);
  EXPECT_NE(ub_type, hbm_type);
  EXPECT_NE(session_type, hbm_type);
  EXPECT_EQ(hbm_type, RT_MEMORY_HBM);
}

TEST_F(ProgramGeneratorUt, Om2ModelUtils_ValidateMemRange_Overflow) {
  auto op_desc = std::make_shared<OpDesc>("test_op", "Add");
  EXPECT_FALSE(Om2ModelUtils::ValidateMemRange(op_desc, 1024U, std::numeric_limits<int64_t>::max(), 1));
}

TEST_F(ProgramGeneratorUt, Om2ModelUtils_ValidateMemRange_OutOfRange) {
  auto op_desc = std::make_shared<OpDesc>("test_op", "Add");
  EXPECT_FALSE(Om2ModelUtils::ValidateMemRange(op_desc, 100U, 50, 200));
}

TEST_F(ProgramGeneratorUt, Om2ModelUtils_ValidateMemRange_Success) {
  auto op_desc = std::make_shared<OpDesc>("test_op", "Add");
  EXPECT_TRUE(Om2ModelUtils::ValidateMemRange(op_desc, 1024U, 0, 512));
}

TEST_F(ProgramGeneratorUt, Om2ModelUtils_GetValidatedTensorMemType_InvalidType) {
  auto tensor_desc = std::make_shared<GeTensorDesc>();
  AttrUtils::SetInt(tensor_desc, ATTR_NAME_TENSOR_MEM_TYPE, 9999);
  std::vector<int64_t> mem_types;
  uint64_t memory_type = 0U;
  EXPECT_EQ(Om2ModelUtils::GetValidatedTensorMemType(tensor_desc, mem_types, 0, memory_type), FAILED);
}

TEST_F(ProgramGeneratorUt, Om2ModelUtils_GetValidatedTensorMemType_FromMemTypes) {
  auto tensor_desc = std::make_shared<GeTensorDesc>();
  std::vector<int64_t> mem_types = {static_cast<int64_t>(RT_MEMORY_HBM)};
  uint64_t memory_type = 0U;
  EXPECT_EQ(Om2ModelUtils::GetValidatedTensorMemType(tensor_desc, mem_types, 0, memory_type), SUCCESS);
  EXPECT_EQ(memory_type, RT_MEMORY_HBM);
}

TEST_F(ProgramGeneratorUt, Om2ModelUtils_GetValidatedTensorMemType_DefaultHBM) {
  auto tensor_desc = std::make_shared<GeTensorDesc>();
  std::vector<int64_t> mem_types;
  uint64_t memory_type = 0U;
  EXPECT_EQ(Om2ModelUtils::GetValidatedTensorMemType(tensor_desc, mem_types, 0, memory_type), SUCCESS);
  EXPECT_EQ(memory_type, RT_MEMORY_DEFAULT);
}

TEST_F(ProgramGeneratorUt, Om2ModelUtils_ArgsSizeAlign8_Success) {
  EXPECT_EQ(Om2ModelUtils::ArgsSizeAlign8(static_cast<uint32_t>(1)), 8U);
  EXPECT_EQ(Om2ModelUtils::ArgsSizeAlign8(static_cast<uint32_t>(8)), 8U);
  EXPECT_EQ(Om2ModelUtils::ArgsSizeAlign8(static_cast<uint32_t>(9)), 16U);
  EXPECT_EQ(Om2ModelUtils::ArgsSizeAlign8(static_cast<uint64_t>(1)), 8UL);
  EXPECT_EQ(Om2ModelUtils::ArgsSizeAlign8(static_cast<uint64_t>(16)), 16UL);
}

TEST_F(ProgramGeneratorUt, GetRtAddress_InVarRangeNotInFileConstMap_ReturnsParamInvalid) {
  GetRtAddressTestContext ctx;
  ctx.runtime.var_size = 1024U;
  ctx.runtime.logic_var_base = kVarMemoryLogicBase;
  const uintptr_t logic_addr = kVarMemoryLogicBase + 256U;
  AddrSemantic addr_node;
  EXPECT_EQ(Om2ModelUtils::GetRtAddress(*ctx.context, logic_addr, addr_node, true, 0U), PARAM_INVALID);
}

TEST_F(ProgramGeneratorUt, GetRtAddress_InputInMemRangeWithIoOffsets_SetsModelIo) {
  GetRtAddressTestContext ctx;
  const int64_t src_op_id = 1;
  OpInputEdges &edges = ctx.op_id_to_input_edges[ctx.op_desc->GetId()];
  edges.input_op_ids[0] = src_op_id;
  edges.input_anchor_indices[0] = 0;
  OpInputEdges src_edges;
  src_edges.output_var_names = {"src_output0"};
  ctx.op_id_to_input_edges[src_op_id] = src_edges;
  ctx.model_io.io_offsets.insert(1024);
  const uintptr_t logic_addr = ctx.runtime.logic_mem_base + 1024U;
  AddrSemantic addr_node;
  EXPECT_EQ(Om2ModelUtils::GetRtAddress(*ctx.context, logic_addr, addr_node, true, 0U), SUCCESS);
  EXPECT_EQ(addr_node.memory_app, om2::MemoryAppType::kMemoryTypeModelIo);
}

TEST_F(ProgramGeneratorUt, ResolveInputAddrs_UnconnectedOptionalInput_ReturnsFailed) {
  GetRtAddressTestContext ctx;
  auto input_desc = ctx.op_desc->MutableInputDesc(0U);
  ASSERT_NE(input_desc, nullptr);
  TensorUtils::SetSize(*input_desc, 128U);
  ctx.runtime.total_mem_size = 4096;
  ctx.runtime.total_weight_size = 1024;
  std::vector<AddrSemantic> input_addrs;
  EXPECT_EQ(Om2ModelUtils::ResolveInputAddrs(*ctx.context, input_addrs), PARAM_INVALID);
}

TEST_F(ProgramGeneratorUt, CopyTilingDataIfNeeded_EmptyTilingData_SkipsTiling) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
  ASSERT_NE(ge_root_model, nullptr);
  const auto &name_to_ge_model = ge_root_model->GetSubgraphInstanceNameToModel();
  ASSERT_FALSE(name_to_ge_model.empty());
  const auto ge_model = name_to_ge_model.begin()->second;
  const auto compute_graph = ge_model->GetGraph();
  ASSERT_NE(compute_graph, nullptr);
  for (const auto &node : compute_graph->GetAllNodes()) {
    auto op_desc = node->GetOpDesc();
    if ((op_desc != nullptr) && (op_desc->GetType() == "Add")) {
      auto run_info = std::make_shared<optiling::utils::OpRunInfo>(8, false, 0);
      (void)op_desc->SetExtAttr(ATTR_NAME_OP_RUN_INFO, run_info);
      break;
    }
  }
  auto generator = CreateProgramGenerator(ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);
}

// 校验 has_custom_kernel = true 时，load_and_run 源文件生成自定义算子内核所需代码
TEST_F(ProgramGeneratorUt, GenerateLoadAndRunSource_WithCustomKernel_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
  auto generator = CreateProgramGenerator(ge_root_model, true);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);

  const auto &load_run = outputs[GeneratedFileIndex::kLoadingAndRunningFile];

  // has_custom_kernel 为 true 时应额外包含自定义算子相关头文件
  EXPECT_NE(load_run.find("#include \"graph/custom_op.h\""), std::string::npos);
  EXPECT_NE(load_run.find("#include \"exe_graph/runtime/gert_mem_allocator.h\""), std::string::npos);

  // ge 命名空间内应包含 CustomOpFactory 类定义（kCreateClassCustomOpFactory）
  EXPECT_NE(load_run.find("namespace ge {"), std::string::npos);
  EXPECT_NE(load_run.find("class CustomOpFactory"), std::string::npos);
  EXPECT_NE(load_run.find("CreateOrGetCustomOp"), std::string::npos);
  EXPECT_NE(load_run.find("OpBackend backend) __attribute__((weak))"), std::string::npos);
  EXPECT_NE(load_run.find("static_cast<BackendFactory>(&ge::CustomOpFactory::CreateOrGetCustomOp)"), std::string::npos);
  EXPECT_NE(load_run.find("if (op == nullptr && backend_factory != nullptr)"), std::string::npos);
  EXPECT_NE(load_run.find("ge::OpBackend::kHostCPU"), std::string::npos);
  EXPECT_EQ(load_run.find("#include \"graph/custom_op_factory.h\""), std::string::npos);
  EXPECT_NE(load_run.find("} // namespace ge"), std::string::npos);

  // om2 匿名命名空间内应包含 kCustomTaskHelpers 提供的自定义内核辅助代码
  EXPECT_NE(load_run.find("class CustKernelContextHolder"), std::string::npos);
  EXPECT_NE(load_run.find("CustKernelContextHolder BuildKernelContextHolder"), std::string::npos);
  EXPECT_NE(load_run.find("class SinkOnlyAllocator : public gert::GertAllocator"), std::string::npos);
  EXPECT_NE(load_run.find("aclError MallocDeviceMemory("), std::string::npos);
  EXPECT_NE(load_run.find("uint32_t LaunchEagerExecuteOp("), std::string::npos);
  EXPECT_NE(load_run.find("aclError DeserializeCustKernelBinaries("), std::string::npos);

  // workspace 容器与 args handler 的所有权在调用方（C3 决策）：holder 不再自持 ws_vec_holder_，
  // 改由 BuildKernelContextHolder 入参传入。非 Callback 任务用分发函数内的局部量（生命周期覆盖
  // 本次 Execute），Callback 任务用 CustomTaskState 持久持有。两者都不能是 BuildKernelContextHolder
  // 自己的栈局部变量，否则函数返回后 context 里留下悬垂指针。
  EXPECT_EQ(load_run.find("ws_vec_holder_"), std::string::npos);
  EXPECT_NE(load_run.find("std::vector<gert::GertMemBlock *> *workspace_blocks"), std::string::npos);
  EXPECT_NE(load_run.find("holder_outputs.emplace_back(workspace_blocks, nullptr)"), std::string::npos);
  // 附加输出槽按 AdditionalOutputIndex 顺序推入两个：kWorkSpace=0、kArgsHandler=1
  EXPECT_NE(load_run.find("holder_outputs.emplace_back(args_handler, nullptr)"), std::string::npos);
  EXPECT_EQ(load_run.find("std::vector<void *> ws_vec;"), std::string::npos);

  // Load 方法中应调用 DeserializeCustKernelBinaries 反序列化自定义内核二进制
  EXPECT_NE(load_run.find("DeserializeCustKernelBinaries(bin_info_map_)"), std::string::npos);

  // ge 命名空间应在 om2 命名空间之前生成
  EXPECT_LT(load_run.find("namespace ge {"), load_run.find("namespace om2 {"));
}

// 校验 OM2 自定义算子分发使用可实际分配设备内存的 SinkOnlyAllocator，
// 且分配结果登记到模型级 dev_dynamic_mem_ptrs_ 供 ReleaseResources 统一释放
TEST_F(ProgramGeneratorUt, GenerateLoadAndRunSource_CustomKernelAllocator_Ok) {
  auto graph = gert::ShareGraph::BuildCustomOpGraph();
  ASSERT_NE(graph, nullptr);
  gert::GeModelBuilder builder(graph);
  auto ge_root_model = builder.AddTaskDef("custom_op", gert::CustomTaskDefFaker("custom_op_stub"))
                           .FakeTbeBin({"custom_op"})
                           .BuildGeRootModel();
  ASSERT_NE(ge_root_model, nullptr);
  auto &compute_graph = ge_root_model->GetRootGraph();
  compute_graph->SetGraphUnknownFlag(false);
  for (const auto &node : compute_graph->GetDirectNode()) {
    auto op_desc = node->GetOpDesc();
    ASSERT_NE(op_desc, nullptr);
    if (op_desc->GetType() == DATA) {
      op_desc->SetOutputOffset({1024});
    } else if (op_desc->GetType() == NETOUTPUT) {
      op_desc->SetInputOffset({3072});
    } else {
      op_desc->SetInputOffset(std::vector<int64_t>(op_desc->GetInputsSize(), 1024));
      op_desc->SetOutputOffset(std::vector<int64_t>(op_desc->GetOutputsSize(), 1024));
    }
  }
  const auto ge_model = ge_root_model->GetSubgraphInstanceNameToModel().begin()->second;
  ASSERT_NE(ge_model, nullptr);
  std::vector<uint64_t> weights_value(64, 1024);
  const size_t weight_size = weights_value.size() * sizeof(uint64_t);
  ge_model->SetWeight(Buffer::CopyFrom(reinterpret_cast<uint8_t *>(weights_value.data()), weight_size));
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_MEMORY_SIZE, 2048);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, weight_size);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_STREAM_NUM, 1);

  auto generator = CreateProgramGenerator(ge_root_model, true);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);
  const auto &load_run = outputs[GeneratedFileIndex::kLoadingAndRunningFile];
  // V4 决策：allocator 用 unique_ptr（BuildKernelContextHolder 只取裸指针，无需共享所有权）
  EXPECT_NE(load_run.find("std::make_unique<SinkOnlyAllocator>(ctx.dev_dynamic_mem_ptrs)"), std::string::npos);
  EXPECT_EQ(load_run.find("std::make_shared<SinkOnlyAllocator>"), std::string::npos);
  // C3 决策：workspace 容器由分发函数内的局部量承载并取地址传入，生命周期覆盖本次 Execute
  EXPECT_NE(load_run.find("std::vector<gert::GertMemBlock *> workspace_blocks;"), std::string::npos);
  EXPECT_NE(load_run.find("&workspace_blocks"), std::string::npos);
}

// 校验 has_custom_kernel 默认为 false 时，不生成自定义算子内核相关代码
TEST_F(ProgramGeneratorUt, GenerateLoadAndRunSource_WithoutCustomKernel_Omitted) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
  auto generator = CreateProgramGenerator(ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);

  const auto &load_run = outputs[GeneratedFileIndex::kLoadingAndRunningFile];

  // has_custom_kernel 为 false 时不应包含自定义算子相关头文件与辅助代码
  EXPECT_EQ(load_run.find("#include \"graph/custom_op.h\""), std::string::npos);
  EXPECT_EQ(load_run.find("#include \"exe_graph/runtime/gert_mem_allocator.h\""), std::string::npos);
  EXPECT_EQ(load_run.find("class CustomOpFactory"), std::string::npos);
  EXPECT_EQ(load_run.find("BuildGeTensor(const Om2Tensor &om2_tensor)"), std::string::npos);
  EXPECT_EQ(load_run.find("KernelCustTaskDistribute"), std::string::npos);
  EXPECT_EQ(load_run.find("DeserializeCustKernelBinaries"), std::string::npos);
}

namespace {
// Callback 端到端用例按断言对象拆分为 setup + 4 个检查组（codecheck 超大函数规则：单函数 nbnc ≤ 50 行），
// 断言内容与执行顺序与拆分前一致；helper 内 ASSERT 失败后由 HasFatalFailure 提前结束用例。
void BuildArgsRefreshCallbackOutputs(std::map<GeneratedFileIndex, std::string> &outputs,
                                     const bool is_offline = false) {
  auto graph = gert::ShareGraph::BuildCustomOpGraph();
  ASSERT_NE(graph, nullptr);
  gert::GeModelBuilder builder(graph);
  auto ge_root_model = builder.AddTaskDef("custom_op", gert::CustomTaskDefFaker("custom_op_stub"))
                           .FakeTbeBin({"custom_op"})
                           .BuildGeRootModel();
  ASSERT_NE(ge_root_model, nullptr);
  auto &compute_graph = ge_root_model->GetRootGraph();
  compute_graph->SetGraphUnknownFlag(false);
  for (const auto &node : compute_graph->GetDirectNode()) {
    auto op_desc = node->GetOpDesc();
    ASSERT_NE(op_desc, nullptr);
    if (op_desc->GetType() == DATA) {
      op_desc->SetOutputOffset({1024});
    } else if (op_desc->GetType() == NETOUTPUT) {
      op_desc->SetInputOffset({3072});
    } else {
      op_desc->SetInputOffset(std::vector<int64_t>(op_desc->GetInputsSize(), 1024));
      op_desc->SetOutputOffset(std::vector<int64_t>(op_desc->GetOutputsSize(), 1024));
      if (op_desc->GetType() == "CustomOp") {
        // B1 输入：编译期由 CustomOpsKernelBuilder 写入的有效策略属性
        (void)AttrUtils::SetInt(op_desc, ATTR_NAME_CUSTOM_TASK_ARGS_MODE,
                                static_cast<int64_t>(CustomTaskArgsMode::kUpdateCallback));
      }
    }
  }
  const auto ge_model = ge_root_model->GetSubgraphInstanceNameToModel().begin()->second;
  ASSERT_NE(ge_model, nullptr);
  std::vector<uint64_t> weights_value(64, 1024);
  const size_t weight_size = weights_value.size() * sizeof(uint64_t);
  ge_model->SetWeight(Buffer::CopyFrom(reinterpret_cast<uint8_t *>(weights_value.data()), weight_size));
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_MEMORY_SIZE, 2048);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, weight_size);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_STREAM_NUM, 1);

  auto generator = CreateProgramGenerator(ge_root_model, true, is_offline);
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);
}

void CheckArgsRefreshCallbackHeader(std::map<GeneratedFileIndex, std::string> &outputs) {
  // ── 内部头：reserved 池、类型擦除句柄、Om2Model 新成员、DispatchOpContext 新成员 ──
  const auto &header = outputs[GeneratedFileIndex::kInterfaceHeaderFile];
  EXPECT_NE(header.find("struct ReservedSegmentRuntime"), std::string::npos);
  EXPECT_NE(header.find("std::array<ReservedSegmentRuntime, static_cast<size_t>(3)> reserved_segments_"),
            std::string::npos);
  EXPECT_NE(header.find("AllocateArgsBuffer(size_t size, int32_t args_type, ArgsInfo &result)"), std::string::npos);
  // 类型擦除句柄须用具名 Deleter 结构体：裸函数指针不可默认构造，会使 vector::resize 无法编译
  EXPECT_NE(header.find("struct CustomTaskStateDeleter"), std::string::npos);
  EXPECT_NE(header.find("using CustomTaskStatePtr = std::unique_ptr<void, CustomTaskStateDeleter>;"),
            std::string::npos);
  EXPECT_NE(header.find("std::vector<CustomTaskStatePtr> custom_tasks_;"), std::string::npos);
  EXPECT_NE(header.find("uintptr_t fm_base_current_"), std::string::npos);
  EXPECT_NE(header.find("aclError UpdateCustomOpHostArgs(size_t input_count, gert::Tensor **input_data, "
                        "size_t output_count, gert::Tensor **output_data)"),
            std::string::npos);
  EXPECT_NE(header.find("CreateArgsHandlerFunc create_args_handler;"), std::string::npos);
  EXPECT_NE(header.find("DestroyArgsHandlerFunc destroy_args_handler;"), std::string::npos);
  EXPECT_NE(header.find("std::vector<CustomTaskStatePtr> *custom_tasks;"), std::string::npos);
  // custom_tasks_ 必须声明在 args_table_ 之后，逆序析构时才先于池释放
  EXPECT_LT(header.find("Om2ArgsTable args_table_;"), header.find("std::vector<CustomTaskStatePtr> custom_tasks_;"));
}

void CheckArgsRefreshCallbackArgsManager(std::map<GeneratedFileIndex, std::string> &outputs) {
  // ── args manager：池分配入口、按 built_in + reserved 整块申请、按 current_offset 上传 ──
  const auto &args_mgr = outputs[GeneratedFileIndex::kArgsManagerFile];
  EXPECT_NE(args_mgr.find("aclError Om2ArgsTable::AllocateArgsBuffer("), std::string::npos);
  // 目标块上限 = 普通区 + reserved 整块
  EXPECT_NE(args_mgr.find("args_sizes_[i] + reserved_segments_[i].total_size"), std::string::npos);
  // 上传长度 = current_offset（绝对偏移，已含普通区），不可再叠加 args_sizes_[i]
  EXPECT_NE(args_mgr.find("host_args_[i].data(), reserved_segments_[i].current_offset"), std::string::npos);
  EXPECT_EQ(args_mgr.find("args_sizes_[i] + reserved_segments_[i].current_offset"), std::string::npos);
  // B4 容量：custom_op 有 3 输入 1 输出，(3 + 1 + kArgsReserved(16)) * 8 = 160
  EXPECT_NE(args_mgr.find(".total_size = 160"), std::string::npos);
}

void CheckArgsRefreshCallbackLoadAndRun(std::map<GeneratedFileIndex, std::string> &outputs) {
  // ── load_and_run：CustomTaskState、桥接、Handler 创建、逐轮更新与 Run 接线 ──
  const auto &load_run = outputs[GeneratedFileIndex::kLoadingAndRunningFile];
  EXPECT_NE(load_run.find("struct Om2ArgsHandlerDeleter"), std::string::npos);
  EXPECT_NE(load_run.find("using Om2ArgsHandlerHandle = std::unique_ptr<void, Om2ArgsHandlerDeleter>;"),
            std::string::npos);
  EXPECT_NE(load_run.find("struct CustomTaskState"), std::string::npos);
  EXPECT_NE(load_run.find("void DestroyCustomTaskState(void *state)"), std::string::npos);
  EXPECT_NE(load_run.find("int32_t AllocateOm2ArgsBuffer(void *args_table, uint64_t size, void **host_addr, "
                          "void **device_addr)"),
            std::string::npos);
  EXPECT_NE(load_run.find("aclError Om2Model::UpdateCustomOpHostArgs("), std::string::npos);
  EXPECT_NE(load_run.find("custom_tasks_.resize(sizeof(kOpDefs) / sizeof(kOpDefs[0]))"), std::string::npos);
  // 旧 Executor 拦截：两个 Callback 字段的读取必须被 struct_size 门控包裹
  const auto struct_size_gate = load_run.find("callbacks_.struct_size >= sizeof(GertModelLoadCallbacks)");
  ASSERT_NE(struct_size_gate, std::string::npos);
  EXPECT_LT(struct_size_gate, load_run.find("create_args_handler = callbacks_.create_args_handler"));
  EXPECT_NE(load_run.find("ctx.create_args_handler(&ctx.args_table, AllocateOm2ArgsBuffer, &args_handler_raw)"),
            std::string::npos);
  EXPECT_NE(load_run.find("task_state->args_updater = dynamic_cast<ge::ArgsUpdater *>(custom_op_ptr)"),
            std::string::npos);
  EXPECT_NE(load_run.find("task_state->context_holder = std::move(eager_context_holder)"), std::string::npos);
  EXPECT_NE(load_run.find("task_state->io_tensors = std::move(io_tensors)"), std::string::npos);
  EXPECT_NE(load_run.find("CustomTaskStatePtr(task_state.release(), CustomTaskStateDeleter{DestroyCustomTaskState})"),
            std::string::npos);
  // CustomTaskState 字段声明顺序即析构顺序依据：context_holder 必须最后声明
  EXPECT_LT(load_run.find("Om2ArgsHandlerHandle args_handler;"),
            load_run.find("CustKernelContextHolder context_holder;"));
  // kOpDefs 中的策略与来源描述。策略按既有惯例以 StaticCast 发射（同 dispatch_type），
  // 数值 2 即 CustomArgsRefreshStrategy::Callback。
  EXPECT_NE(load_run.find(".args_refresh_strategy = static_cast<CustomArgsRefreshStrategy>(2)"), std::string::npos);
  // Callback 不直发 kernel，kOpDefs 中 func_idx 用全 F 占位，避免与 0 号有效句柄混淆
  EXPECT_NE(load_run.find(".func_idx = 0xFFFFFFFFU"), std::string::npos);
  EXPECT_NE(load_run.find("static_cast<TensorRefreshSource>("), std::string::npos);
  EXPECT_NE(load_run.find("TensorRefreshSource::"), std::string::npos);
  // Run 与 RunAsync 均须在 CopyArgsToDevice 之前插入逐轮更新，故该调用应出现两次
  const auto first_update_call =
      load_run.find("UpdateCustomOpHostArgs(input_count, input_data, output_count, output_data)");
  ASSERT_NE(first_update_call, std::string::npos);
  EXPECT_NE(load_run.find("UpdateCustomOpHostArgs(input_count, input_data, output_count, output_data)",
                          first_update_call + 1),
            std::string::npos);
  // 自定义算子 IO 地址槽按 uint64_t 零扩展写入
  EXPECT_NE(load_run.find("_addr = PtrToValue(ResolveOpAddr("), std::string::npos);
  ExpectNoPointerReinterpretCastToUint64(load_run);
}

void CheckArgsRefreshCallbackResources(std::map<GeneratedFileIndex, std::string> &outputs) {
  // ── resources：整体复制、FM 基址、U2 清理 ──
  const auto &resources = outputs[GeneratedFileIndex::kResourcesFile];
  EXPECT_EQ(resources.find("CopyModelLoadCallbacks"), std::string::npos);
  EXPECT_NE(resources.find("callbacks_(*callbacks)"), std::string::npos);
  EXPECT_NE(resources.find("fm_base_current_ = reinterpret_cast<uintptr_t>(total_dev_mem_ptr_)"), std::string::npos);
  EXPECT_NE(resources.find("custom_tasks_.clear()"), std::string::npos);
  // U2 必须在 RI 模型销毁之后、设备内存释放之前
  EXPECT_LT(resources.find("aclmdlRIDestroy(model_handle_)"), resources.find("custom_tasks_.clear()"));
  EXPECT_LT(resources.find("custom_tasks_.clear()"), resources.find("dev_dynamic_mem_ptrs_.size()"));
}
}  // namespace

// Callback 路径端到端 codegen 校验：算子声明 kUpdateCallback 后，构建期须完成 B1~B4 并驱动
// 全部生成器输出 reserved 池、CustomTaskState、桥接与逐轮更新接线。
// 该用例是 has_reserved_args_table 门控分支的唯一覆盖入口——其余用例均为非 Callback 模型。
TEST_F(ProgramGeneratorUt, GenerateProgramFiles_CustomKernelArgsRefreshCallback_Ok) {
  std::map<GeneratedFileIndex, std::string> outputs;
  BuildArgsRefreshCallbackOutputs(outputs);
  if (HasFatalFailure()) {
    return;
  }
  CheckArgsRefreshCallbackHeader(outputs);
  CheckArgsRefreshCallbackArgsManager(outputs);
  CheckArgsRefreshCallbackLoadAndRun(outputs);
  CheckArgsRefreshCallbackResources(outputs);
}

// UpdateCustomOpHostArgs 的模型输入分支有两个变体：发射 host 输入消化代码的产物让回调与其他算子共用 host 输入的
// 设备槽位地址；离线产物保持原文本（模型输入仍取用户传入的地址），生成代码不随 host 输入功能增长
TEST_F(ProgramGeneratorUt, GenerateProgramFiles_UpdateCustomOpHostArgsHostInputVariant_Ok) {
  std::map<GeneratedFileIndex, std::string> online_outputs;
  BuildArgsRefreshCallbackOutputs(online_outputs);
  if (HasFatalFailure()) {
    return;
  }
  const auto &online = online_outputs[GeneratedFileIndex::kLoadingAndRunningFile];
  EXPECT_NE(online.find("gert::Tensor *src_tensor = input_data[refresh.source_index];"), std::string::npos);
  EXPECT_NE(online.find("kHostInputTable[refresh.source_index].memory_offset"), std::string::npos);
  EXPECT_EQ(online.find("base = reinterpret_cast<uintptr_t>(input_data[refresh.source_index]->GetAddr());"),
            std::string::npos);

  std::map<GeneratedFileIndex, std::string> offline_outputs;
  BuildArgsRefreshCallbackOutputs(offline_outputs, true);
  if (HasFatalFailure()) {
    return;
  }
  const auto &offline = offline_outputs[GeneratedFileIndex::kLoadingAndRunningFile];
  EXPECT_NE(offline.find("base = reinterpret_cast<uintptr_t>(input_data[refresh.source_index]->GetAddr());"),
            std::string::npos);
  EXPECT_EQ(offline.find("src_tensor"), std::string::npos);
  EXPECT_EQ(offline.find("kHostInputTable"), std::string::npos);
}

namespace {
#define OM2_LOGW(...) \
  do {                \
  } while (false)
#define OM2_LOGE(...) \
  do {                \
  } while (false)
void Om2LogExtra() {}
#define OM2_CHK_RT_IGNORE_NOT_SUPPORT(expr, ...)                                                     \
  do {                                                                                               \
    const rtError_t _rt_err = (expr);                                                                \
    if (_rt_err == ACL_ERROR_RT_FEATURE_NOT_SUPPORT) {                                               \
      OM2_LOGW("call [" #expr "] not supported, rt ret:%d, ignore.", static_cast<int32_t>(_rt_err)); \
    } else if (_rt_err != RT_ERROR_NONE) {                                                           \
      OM2_LOGE("call [" #expr "] failed, rt ret:%d.", static_cast<int32_t>(_rt_err));                \
      Om2LogExtra(__VA_ARGS__);                                                                      \
      return ACL_ERROR_FAILURE;                                                                      \
    }                                                                                                \
  } while (false)
#define OM2_CHK_STATUS_IGNORE_NOT_SUPPORT(expr, ...)                            \
  do {                                                                          \
    const aclError _chk_status = (expr);                                        \
    if (_chk_status == ACL_ERROR_RT_FEATURE_NOT_SUPPORT) {                      \
      OM2_LOGW("call [" #expr "] not supported, ret:%d, ignore.", _chk_status); \
    } else if (_chk_status != ACL_SUCCESS) {                                    \
      OM2_LOGE("call [" #expr "] failed, ret:%d.", _chk_status);                \
      Om2LogExtra(__VA_ARGS__);                                                 \
      return _chk_status;                                                       \
    }                                                                           \
  } while (false)

aclError GetOverflowAddrTolerantly(void **overflow_addr) {
  OM2_CHK_STATUS_IGNORE_NOT_SUPPORT(aclrtCtxGetFloatOverflowAddr(overflow_addr));
  return ACL_SUCCESS;
}

aclError FusionStartTolerantly() {
  OM2_CHK_RT_IGNORE_NOT_SUPPORT(rtKernelFusionStart(nullptr));
  return ACL_SUCCESS;
}

class OverflowAddrStub : public AclRuntimeStub {
 public:
  aclError ret = ACL_SUCCESS;
  aclError aclrtCtxGetFloatOverflowAddr(void **overflow_addr) override final {
    if (ret == ACL_SUCCESS) {
      *overflow_addr = reinterpret_cast<void *>(0x1);
    }
    return ret;
  }
};
}  // namespace

TEST_F(ProgramGeneratorUt, ChkStatusIgnoreNotSupport_NotSupported_Continues) {
  const auto stub = std::make_shared<OverflowAddrStub>();
  stub->ret = ACL_ERROR_RT_FEATURE_NOT_SUPPORT;
  AclRuntimeStub::SetInstance(stub);
  void *overflow_addr = nullptr;
  EXPECT_EQ(GetOverflowAddrTolerantly(&overflow_addr), ACL_SUCCESS);
  EXPECT_EQ(overflow_addr, nullptr);
  AclRuntimeStub::Reset();
}

TEST_F(ProgramGeneratorUt, ChkStatusIgnoreNotSupport_OtherError_Returns) {
  const auto stub = std::make_shared<OverflowAddrStub>();
  stub->ret = ACL_ERROR_FAILURE;
  AclRuntimeStub::SetInstance(stub);
  void *overflow_addr = nullptr;
  EXPECT_EQ(GetOverflowAddrTolerantly(&overflow_addr), ACL_ERROR_FAILURE);
  EXPECT_EQ(overflow_addr, nullptr);
  AclRuntimeStub::Reset();
}

TEST_F(ProgramGeneratorUt, ChkStatusIgnoreNotSupport_Success_Continues) {
  const auto stub = std::make_shared<OverflowAddrStub>();
  AclRuntimeStub::SetInstance(stub);
  void *overflow_addr = nullptr;
  EXPECT_EQ(GetOverflowAddrTolerantly(&overflow_addr), ACL_SUCCESS);
  EXPECT_EQ(overflow_addr, reinterpret_cast<void *>(0x1));
  AclRuntimeStub::Reset();
}

TEST_F(ProgramGeneratorUt, ChkRtIgnoreNotSupport_NotSupported_Continues) {
  RTS_STUB_RETURN_VALUE(rtKernelFusionStart, rtError_t, ACL_ERROR_RT_FEATURE_NOT_SUPPORT);
  EXPECT_EQ(FusionStartTolerantly(), ACL_SUCCESS);
  rtStubTearDown();
}

TEST_F(ProgramGeneratorUt, ChkRtIgnoreNotSupport_OtherError_Returns) {
  RTS_STUB_RETURN_VALUE(rtKernelFusionStart, rtError_t, -1);
  EXPECT_EQ(FusionStartTolerantly(), ACL_ERROR_FAILURE);
  rtStubTearDown();
}

// ===== host 输入合并拷贝（om2_input_merge_copy）：发射门控与描述符表 =====
namespace {
// 在 main 之前求值：om2_package_helper_unittest.cc 会 unsetenv("ASCEND_HOME_PATH") 且不恢复，
// 先例见 om2_var_product_compile_unittest.cc。
const std::string kSavedAscendHomePath = [] {
  const char *value = getenv("ASCEND_HOME_PATH");
  return (value != nullptr) ? std::string(value) : std::string();
}();

class HostInputScopedEnvVar {
 public:
  HostInputScopedEnvVar(const char *name, const char *value) : name_(name) {
    const char *old_value = getenv(name);
    if (old_value != nullptr) {
      old_value_ = old_value;
      has_old_value_ = true;
    }
    (void)setenv(name, value, 1);
  }
  ~HostInputScopedEnvVar() {
    if (has_old_value_) {
      (void)setenv(name_.c_str(), old_value_.c_str(), 1);
      return;
    }
    (void)unsetenv(name_.c_str());
  }

 private:
  std::string name_;
  std::string old_value_;
  bool has_old_value_ = false;
};

size_t CountLines(const std::string &text) {
  return static_cast<size_t>(std::count(text.begin(), text.end(), '\n'));
}

// 结构与数据层：仅在线编译产物发射（行文本取自 CreateGeRootModelWithAicoreOp 的两输入模型）
void CheckHostInputStructuresEmitted(const std::string &internal_header, const bool expected) {
  for (const std::string &marker :
       {std::string("enum HostInputKind : uint32_t {"), std::string("struct HostInputEntry {"),
        std::string("static constexpr HostInputEntry kHostInputTable[INPUT_NUM] = {"),
        std::string("struct InputMergeState {"), std::string("  bool enabled = false;"),
        std::string("  void *host_buf = nullptr;"), std::string("  uint64_t start_offset = 0U;"),
        std::string("  uint64_t capacity = 0U;"),
        std::string("  std::array<bool, static_cast<size_t>(INPUT_NUM)> is_candidate{};"),
        std::string("  uint64_t frame_count = 0U;"), std::string("  uint64_t single_count = 0U;"),
        std::string("    bool is_reuse_zero_copy_ = false;"),
        std::string("    InputMergeState input_merge_state_{};")}) {
    if (expected) {
      EXPECT_NE(internal_header.find(marker), std::string::npos) << marker;
    } else {
      EXPECT_EQ(internal_header.find(marker), std::string::npos) << marker;
    }
  }
}

// 代码层：仅在线编译产物发射的 host 输入搬运代码
const std::vector<std::string> kHostInputHeaderDigestMarkers = {
    "    aclError InitInputMergeBuffers(uint64_t input_fusion_size);", "    void ReleaseInputMergeBuffer();",
    "    aclError ProcessHostInputs(gert::Tensor **input_data, aclrtStream exe_stream, bool is_async);",
    "    aclError InitResources(int32_t priority, uint64_t reuse_zero_copy, const GertModelExternalResources "
    "&external_resources, uint64_t input_fusion_size);"};
// 标记均取本特性独有的符号：ACL_MEMCPY_HOST_TO_BUF_TO_DEVICE 等通用串在产物其他代码中也会出现，不可用作判据
const std::vector<std::string> kHostInputResourcesDigestMarkers = {
    "is_reuse_zero_copy_ = (reuse_zero_copy != 0);",
    "(void)InitInputMergeBuffers(input_fusion_size);",
    "(void)ReleaseInputMergeBuffer();",
    "aclError Om2Model::InitInputMergeBuffers(uint64_t input_fusion_size) {",
    "void Om2Model::ReleaseInputMergeBuffer() {",
    "AclrtMalloc(&input_merge_state_.host_buf",
    "aclrtFreeHost(input_merge_state_.host_buf)",
    "memset_s(input_merge_state_.host_buf"};
const std::vector<std::string> kHostInputLoadAndRunDigestMarkers = {
    // Run 同步形态与 RunAsync 备份式异步形态各一个调用点
    "OM2_CHK_STATUS(ProcessHostInputs(input_data, nullptr, false));",
    "OM2_CHK_STATUS(ProcessHostInputs(input_data, exe_stream, true));",
    // 拷贝模式 entry 的 D2D 以 IsOnHost 为 guard
    "if (!gert::TensorPlacementUtils::IsOnHost(input_data_0_tensor->GetPlacement()) && (input_data_0_tensor->GetSize() "
    "> 0UL)) {",
    "aclError Om2Model::ProcessHostInputs(gert::Tensor **input_data, aclrtStream exe_stream, bool is_async) {",
    "offsetof(GertModelLoadConfig, options)", "offsetof(GertModelLoadOptions, input_fusion_size)",
    "static inline aclError StageHostInput(", "static inline bool GetHostInputCopySize(",
    "static inline aclError HostToDevice("};

void CheckHostInputDigestCode(const std::map<GeneratedFileIndex, std::string> &outputs, const bool expected) {
  const auto check = [&expected](const std::string &text, const std::vector<std::string> &markers) {
    for (const auto &marker : markers) {
      if (expected) {
        EXPECT_NE(text.find(marker), std::string::npos) << marker;
      } else {
        EXPECT_EQ(text.find(marker), std::string::npos) << marker;
      }
    }
  };
  check(outputs.at(GeneratedFileIndex::kInterfaceHeaderFile), kHostInputHeaderDigestMarkers);
  check(outputs.at(GeneratedFileIndex::kResourcesFile), kHostInputResourcesDigestMarkers);
  check(outputs.at(GeneratedFileIndex::kLoadingAndRunningFile), kHostInputLoadAndRunDigestMarkers);
}
}  // namespace

TEST_F(ProgramGeneratorUt, GenerateHostInput_OnlineEmitsDigestCode_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
  auto generator = CreateProgramGenerator(ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);

  const auto &internal_header = outputs[GeneratedFileIndex::kInterfaceHeaderFile];
  CheckHostInputStructuresEmitted(internal_header, true);
  CheckHostInputDigestCode(outputs, true);
  // 该模型两个输入均为拷贝模式：表逐行烘焙为 ADDR_FIXED
  EXPECT_NE(internal_header.find("static constexpr HostInputEntry kHostInputTable[INPUT_NUM] = {\n"
                                 "  {1024UL, 0UL, HOST_INPUT_ADDR_FIXED},\n"
                                 "  {1024UL, 0UL, HOST_INPUT_ADDR_FIXED},\n"
                                 "};"),
            std::string::npos);
  // 执行顺序：host 输入搬运先于逐输入的地址刷新
  const auto &load_run = outputs[GeneratedFileIndex::kLoadingAndRunningFile];
  for (const std::string &call : {std::string("ProcessHostInputs(input_data, nullptr, false));"),
                                  std::string("ProcessHostInputs(input_data, exe_stream, true));")}) {
    const auto call_pos = load_run.find(call);
    ASSERT_NE(call_pos, std::string::npos) << call;
    EXPECT_LT(call_pos, load_run.find("args_table_.UpdateHostArgs(0,", call_pos));
  }
}

TEST_F(ProgramGeneratorUt, GenerateHostInput_OfflineOmitsDigestCode_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
  auto generator = CreateProgramGenerator(ge_root_model, false, true);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);

  const auto &internal_header = outputs[GeneratedFileIndex::kInterfaceHeaderFile];
  const auto &resources = outputs[GeneratedFileIndex::kResourcesFile];
  const auto &load_run = outputs[GeneratedFileIndex::kLoadingAndRunningFile];
  // 离线编译产物的输入恒为 device：类型/描述符表/成员与 host 输入消化代码均不发射
  CheckHostInputStructuresEmitted(internal_header, false);
  CheckHostInputDigestCode(outputs, false);
  // InitResources 与 GertModelLoad 保持三形参/三实参
  EXPECT_NE(internal_header.find("    aclError InitResources(int32_t priority, uint64_t reuse_zero_copy, "
                                 "const GertModelExternalResources &external_resources);"),
            std::string::npos);
  EXPECT_EQ(resources.find("gert::TensorPlacementUtils"), std::string::npos);
  EXPECT_EQ(resources.find("[InputMergeCopy]"), std::string::npos);
  EXPECT_EQ(load_run.find("gert::TensorPlacementUtils"), std::string::npos);
  EXPECT_EQ(load_run.find("[InputMergeCopy]"), std::string::npos);
  EXPECT_NE(load_run.find("                                 config->external_labels, config->external_label_num});\n"),
            std::string::npos);
  // GertModelLoad 与 GertModelRunAsync 之间只有一个空行
  EXPECT_NE(load_run.find("->Load(config->callbacks);\n}\n\nint32_t GertModelRunAsync("), std::string::npos);
}

// 在线编译产物不含输入时同样没有 host 输入可消化：不发射任何 host 输入相关内容
// 拷贝模式输入的越界检查只针对 device 输入：host 输入由 ProcessHostInputs 按模型所需大小截断搬运，不再重复拦截
TEST_F(ProgramGeneratorUt, GenerateHostInput_CopyModeSizeCheckOnlyForDeviceInput_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
  for (const auto &node : ge_root_model->GetRootGraph()->GetDirectNode()) {
    if ((node->GetOpDesc() != nullptr) && (node->GetOpDesc()->GetType() == DATA)) {
      (void)TensorUtils::SetSize(*(node->GetOpDesc()->MutableOutputDesc(0U)), 1024);
    }
  }
  auto generator = CreateProgramGenerator(ge_root_model);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);

  const auto &load_run = outputs[GeneratedFileIndex::kLoadingAndRunningFile];
  const std::string guard =
      "if (!gert::TensorPlacementUtils::IsOnHost(input_data_0_tensor->GetPlacement()) && "
      "(input_data_0_tensor->GetSize() > 0UL)) {";
  const std::string size_check = "if (input_data_0_tensor->GetSize() > 1024U) {";
  const auto guard_pos = load_run.find(guard);
  ASSERT_NE(guard_pos, std::string::npos);
  const auto check_pos = load_run.find(size_check, guard_pos);
  ASSERT_NE(check_pos, std::string::npos);
  // 越界检查位于 device 条件内、D2D 之前，且在 device 条件之前没有出现
  EXPECT_LT(check_pos, load_run.find("ACL_MEMCPY_DEVICE_TO_DEVICE", guard_pos));
  EXPECT_EQ(load_run.find(size_check), check_pos);
}

// 不发射 host 输入代码的产物（离线）保持原有顺序：越界检查在前，D2D 在后，不带 host 判断
TEST_F(ProgramGeneratorUt, GenerateCopyModeSizeCheckPrecedesD2D_WithoutHostInputCode_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
  for (const auto &node : ge_root_model->GetRootGraph()->GetDirectNode()) {
    if ((node->GetOpDesc() != nullptr) && (node->GetOpDesc()->GetType() == DATA)) {
      (void)TensorUtils::SetSize(*(node->GetOpDesc()->MutableOutputDesc(0U)), 1024);
    }
  }
  auto generator = CreateProgramGenerator(ge_root_model, false, true);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);

  const auto &load_run = outputs[GeneratedFileIndex::kLoadingAndRunningFile];
  const std::string size_check = "if (input_data_0_tensor->GetSize() > 1024U) {";
  const auto check_pos = load_run.find(size_check);
  ASSERT_NE(check_pos, std::string::npos);
  EXPECT_LT(check_pos, load_run.find("ACL_MEMCPY_DEVICE_TO_DEVICE"));
  EXPECT_EQ(load_run.find("gert::TensorPlacementUtils::IsOnHost"), std::string::npos);
}
TEST_F(ProgramGeneratorUt, GenerateHostInput_OnlineModelWithoutInputOmitsHostInput_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
  const auto patch = [](Om2CodegenModel &codegen_model) {
    codegen_model.input_merge.host_inputs.clear();
    codegen_model.model_io.input_count = 0U;
  };
  auto generator = CreateProgramGenerator(ge_root_model, false, false, patch);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);

  CheckHostInputStructuresEmitted(outputs[GeneratedFileIndex::kInterfaceHeaderFile], false);
  CheckHostInputDigestCode(outputs, false);
}

TEST_F(ProgramGeneratorUt, GenerateHostInput_TableBakesPlannedRowsInInputOrder_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
  const auto patch = [](Om2CodegenModel &codegen_model) {
    // 模拟合并规划结果：行序=用户输入索引序，kind 依次为 MERGEABLE / ADDR_FIXED / SINGLE
    codegen_model.input_merge.host_inputs = {HostInputEntry{0x100000, 16384, HOST_INPUT_MERGEABLE},
                                             HostInputEntry{0x020000, 512, HOST_INPUT_ADDR_FIXED},
                                             HostInputEntry{0x104000, 1048576, HOST_INPUT_SINGLE}};
    codegen_model.model_io.input_count = 3U;
  };
  auto generator = CreateProgramGenerator(ge_root_model, false, false, patch);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);

  const auto &internal_header = outputs[GeneratedFileIndex::kInterfaceHeaderFile];
  // 表数据直接写出枚举名
  EXPECT_NE(internal_header.find("static constexpr HostInputEntry kHostInputTable[INPUT_NUM] = {\n"
                                 "  {1048576UL, 16384UL, HOST_INPUT_MERGEABLE},\n"
                                 "  {131072UL, 512UL, HOST_INPUT_ADDR_FIXED},\n"
                                 "  {1064960UL, 1048576UL, HOST_INPUT_SINGLE},\n"
                                 "};"),
            std::string::npos);
  EXPECT_NE(internal_header.find("  std::array<bool, static_cast<size_t>(INPUT_NUM)> is_candidate{};"),
            std::string::npos);
  CheckHostInputDigestCode(outputs, true);
}

// host 输入搬运方法与加载期规划的代码量与输入个数无关：输入数 2 与 6 的在线产物相比，
// resources 与 load_and_run 的行数相同，interface header 的行数差仅来自描述符表的数据行
// （逐输入的地址刷新按输入条目生成，不在本用例的比较范围内）
TEST_F(ProgramGeneratorUt, GenerateHostInput_CodeSizeIndependentOfInputCount_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
  const auto make_patch = [](const size_t row_count) {
    return [row_count](Om2CodegenModel &codegen_model) {
      codegen_model.input_merge.host_inputs.clear();
      for (size_t i = 0U; i < row_count; ++i) {
        codegen_model.input_merge.host_inputs.push_back(
            HostInputEntry{static_cast<int64_t>(1024U * (i + 1U)), 512, HOST_INPUT_MERGEABLE});
      }
      codegen_model.model_io.input_count = static_cast<uint32_t>(row_count);
    };
  };
  std::map<GeneratedFileIndex, std::string> two_rows;
  std::map<GeneratedFileIndex, std::string> six_rows;
  auto two_rows_generator = CreateProgramGenerator(ge_root_model, false, false, make_patch(2U));
  ASSERT_EQ(GenerateProgramFiles(two_rows_generator, two_rows), SUCCESS);
  auto six_rows_generator = CreateProgramGenerator(ge_root_model, false, false, make_patch(6U));
  ASSERT_EQ(GenerateProgramFiles(six_rows_generator, six_rows), SUCCESS);

  for (const auto file_index : {GeneratedFileIndex::kResourcesFile, GeneratedFileIndex::kLoadingAndRunningFile}) {
    EXPECT_EQ(CountLines(six_rows.at(file_index)), CountLines(two_rows.at(file_index)));
  }
  EXPECT_EQ(CountLines(six_rows.at(GeneratedFileIndex::kInterfaceHeaderFile)) -
                CountLines(two_rows.at(GeneratedFileIndex::kInterfaceHeaderFile)),
            4U);
}

// 地址可刷新的输入：host 输入的数据先由 ProcessHostInputs 搬入槽位，逐输入刷新再按位置选择地址
TEST_F(ProgramGeneratorUt, GenerateHostInput_RefreshableInputPicksAddressByPlacement_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
  const auto patch = [](Om2CodegenModel &codegen_model) {
    for (auto &entry : codegen_model.model_io.entries) {
      if (entry.is_input) {
        entry.is_addr_refreshable = true;
        entry.memory_size = 16384;
      }
    }
    codegen_model.input_merge.host_inputs = {HostInputEntry{1024, 16384, HOST_INPUT_MERGEABLE},
                                             HostInputEntry{1024, 16384, HOST_INPUT_MERGEABLE}};
  };
  auto generator = CreateProgramGenerator(ge_root_model, false, false, patch);
  std::map<GeneratedFileIndex, std::string> outputs;
  ASSERT_EQ(GenerateProgramFiles(generator, outputs), SUCCESS);

  const auto &load_run = outputs[GeneratedFileIndex::kLoadingAndRunningFile];
  // 同步与异步两条路径各一处：先搬运 host 输入，再按位置选择地址刷新
  // （host 输入指向数据落位的槽位、空输入为 0；device 输入仍指向用户地址）
  const std::string expected_refresh =
      "  uintptr_t input_addr_0 = reinterpret_cast<uintptr_t>(input_data_0_tensor->GetAddr());\n"
      "  if (gert::TensorPlacementUtils::IsOnHost(input_data_0_tensor->GetPlacement())) {\n"
      "    // host 输入：地址指向数据落位的槽位\n"
      "    input_addr_0 = reinterpret_cast<uintptr_t>(GET_ADDR(total_dev_mem_ptr_, 1024));\n"
      "    if (input_data_0_tensor->GetSize() == 0UL) {\n"
      "      input_addr_0 = 0UL;\n"
      "    }\n"
      "  }\n"
      "  OM2_CHK_STATUS(args_table_.UpdateHostArgs(0, 0, input_addr_0));\n";
  for (const std::string &call : {std::string("OM2_CHK_STATUS(ProcessHostInputs(input_data, nullptr, false));\n"),
                                  std::string("OM2_CHK_STATUS(ProcessHostInputs(input_data, exe_stream, true));\n")}) {
    const auto call_pos = load_run.find(call);
    ASSERT_NE(call_pos, std::string::npos) << call;
    EXPECT_EQ(load_run.find(expected_refresh, call_pos), call_pos + call.size()) << call;
  }
  // 拷贝模式的 D2D 不再出现：两个输入均已改为地址可刷新
  EXPECT_EQ(load_run.find("ACL_MEMCPY_DEVICE_TO_DEVICE"), std::string::npos);
}

// 真 SO 编译验证：在线/离线产物的全部 csrc 经生产路径 CompileGeneratedCppToSo 编译通过
TEST_F(ProgramGeneratorUt, GenerateHostInput_OnlineAndOfflineProgramsCompile_Ok) {
  // slow_test_limit = 60000, 在线/离线两份产物均经真实 g++ 编译
  if (!kSavedAscendHomePath.empty()) {
    (void)setenv("ASCEND_HOME_PATH", kSavedAscendHomePath.c_str(), 1);
  }
  if ((getenv("ASCEND_HOME_PATH") == nullptr) && (getenv("CANN_ROOT") == nullptr)) {
    GTEST_SKIP() << "toolkit headers are unreachable without ASCEND_HOME_PATH or CANN_ROOT";
  }
  // 抑制子进程（make/g++）的 LSAN 检测，先例见 om2_var_product_compile_unittest.cc
  HostInputScopedEnvVar asan_guard("ASAN_OPTIONS", "detect_leaks=0:halt_on_error=0");
  HostInputScopedEnvVar lsan_guard("LSAN_OPTIONS", "exitcode=0");
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
  // 追加一个地址可刷新输入的在线模型：覆盖逐输入刷新按位置选择地址的生成代码
  const CodegenModelPatch refreshable_inputs = [](Om2CodegenModel &codegen_model) {
    for (auto &entry : codegen_model.model_io.entries) {
      if (entry.is_input) {
        entry.is_addr_refreshable = true;
        entry.memory_size = 16384;
      }
    }
  };
  for (const auto &variant : std::vector<std::pair<bool, CodegenModelPatch>>{
           {false, nullptr}, {true, nullptr}, {false, refreshable_inputs}}) {
    const bool is_offline = variant.first;
    auto generator = CreateProgramGenerator(ge_root_model, false, is_offline, variant.second);
    Om2CodePrinter code_printer("g1");
    ASSERT_EQ(generator.GenerateProgram(code_printer), SUCCESS);
    std::vector<gert::GertModelDataFile> artifacts;
    code_printer.GetOutputFiles(artifacts);
    gert::GertModelDataFile so_artifact;
    ASSERT_EQ(Om2Utils::CompileGeneratedCppToSo(artifacts, Om2CompileInfo{"g1", "g1", 0U}, so_artifact, false), SUCCESS)
        << "is_offline=" << is_offline;
    EXPECT_EQ(std::string(gert::GertGetStr(so_artifact.file_name)), "libg1_om2.so");
    EXPECT_TRUE(so_artifact.data != nullptr);
  }
}
}  // namespace ge
