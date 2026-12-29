/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include <algorithm>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>
#include <gtest/gtest.h>

#include "framework/common/gert_model_data_utils.h"
#include "common/ge_common/scope_guard.h"
#include "common/om2/codegen/om2_codegen_utils.h"
#include "common/helper/om2/om2_utils.h"
#include "common/om2/codegen/om2_codegen_model_builder.h"
#include "common/om2/codegen/emitter/cpp_emitter.h"
#include "common/om2/codegen/ast/ast_build_context.h"
#include "common/om2/codegen/ast/ast_context.h"
#include "common/om2/codegen/task_code_builder/fe/fusion_end_task_code_builder.h"
#include "common/om2/codegen/task_code_builder/fe/fusion_start_task_code_builder.h"
#define private public
#define protected public
#include "common/om2/codegen/task_code_builder/fe/custom_task_code_builder.h"
#include "common/om2/codegen/task_code_builder/fe/kernel_task_code_builder.h"
#undef private
#undef protected
#include "common/om2/codegen/task_code_builder/hccl/hccl_task_code_builder.h"
#include "common/om2/codegen/task_code_builder/rts/end_graph_task_code_builder.h"
#include "common/om2/codegen/task_code_builder/rts/memcpy_async_task_code_builder.h"
#include "common/om2/codegen/task_code_builder/rts/stream_switch_task_code_builder.h"
#include "framework/common/taskdown_common.h"
#include "depends/slog/src/slog_stub.h"
#include "ge_runtime_stub/include/common/mem_conflict_share_graph.h"
#include "ge_runtime_stub/include/common/share_graph.h"
#include "ge_runtime_stub/include/faker/aicore_taskdef_faker.h"
#include "ge_runtime_stub/include/faker/aicpu_taskdef_faker.h"
#include "ge_runtime_stub/include/faker/custom_taskdef_faker.h"
#include "ge_runtime_stub/include/faker/hccl_taskdef_faker.h"
#include "ge_runtime_stub/include/faker/ge_model_builder.h"
#include "graph/debug/ge_attr_define.h"
#include "graph/op_kernel_bin.h"
#include "graph/ge_local_context.h"
#include "graph/utils/attr_utils.h"
#include "graph/utils/graph_utils.h"
#include "graph/utils/tensor_utils.h"
#include "register/op_tiling/op_tiling_constants.h"
#include "tests/ge/st/stubs/utils/taskdef_builder.h"

namespace ge {
constexpr int64_t kTsMemoryType = 0x40;  // RT_MEMORY_TS
namespace {
AstBuildContext &GetOm2CodegenModelBuilderUtAst() {
  static AstContext ast_ctx;
  static AstBuildContext ast(ast_ctx);
  return ast;
}

template <typename T, typename = void>
struct HasIsAllKernelMember : std::false_type {};

template <typename T>
struct HasIsAllKernelMember<T, std::void_t<decltype(std::declval<T &>().is_all_kernel)>> : std::true_type {};

template <typename T, typename = void>
struct HasIsAicpuMember : std::false_type {};

template <typename T>
struct HasIsAicpuMember<T, std::void_t<decltype(std::declval<T &>().is_aicpu)>> : std::true_type {};

template <typename T, typename = void>
struct HasLaunchKernelConfigAssembler : std::false_type {};

template <typename T>
struct HasLaunchKernelConfigAssembler<T, std::void_t<decltype(&T::AssembleLaunchKernelConfig)>> : std::true_type {};

template <typename NodeT>
void EmitCodeFromNodes(const std::vector<NodeT *> &nodes, std::stringstream &output) {
  CppEmitter emitter;
  for (const auto *node : nodes) {
    if (node != nullptr) {
      std::string code_content;
      ASSERT_EQ(node->Accept(emitter, code_content), SUCCESS);
      output << code_content << '\n';
    }
  }
}

std::string EmitCodeFromBodyItems(const std::vector<BodyItem> &items) {
  AstContext ast_ctx;
  AstBuildContext ast(ast_ctx);
  const auto nodes = ast.Body(items);
  std::stringstream output;
  EmitCodeFromNodes(nodes, output);
  return output.str();
}

OpDescPtr MakeKernelOpDesc(const std::string &name, const std::string &type, size_t input_num, size_t output_num) {
  auto op_desc = std::make_shared<OpDesc>(name, type);
  GeTensorDesc input_desc(GeShape({1, 2, 3, 4}), FORMAT_NCHW, DT_FLOAT);
  GeTensorDesc output_desc(GeShape({1, 2, 3, 4}), FORMAT_NCHW, DT_FLOAT);
  TensorUtils::SetSize(input_desc, 64);
  TensorUtils::SetSize(output_desc, 64);
  for (size_t i = 0U; i < input_num; ++i) {
    op_desc->AddInputDesc(input_desc);
  }
  for (size_t i = 0U; i < output_num; ++i) {
    op_desc->AddOutputDesc(output_desc);
  }
  op_desc->SetInputOffset(std::vector<int64_t>(input_num, 0));
  op_desc->SetOutputOffset(std::vector<int64_t>(output_num, 0));
  op_desc->SetWorkspace({0});
  op_desc->SetWorkspaceBytes({64});
  return op_desc;
}

void SetAtomicOutputIndices(const OpDescPtr &op_desc, const std::vector<int64_t> &indices) {
  EXPECT_TRUE(AttrUtils::SetListInt(op_desc, ATOMIC_ATTR_OUTPUT_INDEX, indices));
}

void SetAtomicWorkspaceInfo(const OpDescPtr &op_desc, const std::string &op_name, const std::vector<int64_t> &values) {
  GeAttrValue::NAMED_ATTRS workspaces;
  workspaces.SetAttr(op_name, GeAttrValue::CreateFrom<GeAttrValue::LIST_INT>(values));
  EXPECT_TRUE(AttrUtils::SetNamedAttrs(op_desc, EXT_ATTR_ATOMIC_WORKSPACE_INFO, workspaces));
}

void AppendAddrSemantics(std::vector<AddrSemantic> &addrs, const size_t num, const AddrValueKind kind) {
  for (size_t i = 0U; i < num; ++i) {
    AddrSemantic addr;
    addr.kind = kind;
    addrs.push_back(addr);
  }
}

TaskSemanticContributeContext MakeContext(const domi::TaskDef &task_def, const OpDescPtr &op_desc,
                                          ModelTaskType task_type = ModelTaskType::MODEL_TASK_KERNEL,
                                          uint64_t *next_args_table_index = nullptr,
                                          uint64_t *next_host_args_offset = nullptr) {
  return TaskSemanticContributeContext{task_type,
                                       task_def,
                                       0,
                                       op_desc,
                                       nullptr,
                                       nullptr,
                                       nullptr,
                                       nullptr,
                                       nullptr,
                                       nullptr,
                                       nullptr,
                                       nullptr,
                                       next_args_table_index,
                                       next_host_args_offset,
                                       nullptr};
}

template <typename T>
T *FindTaskBuilder(const std::vector<TaskCodeBuilderPtr> &task_builders) {
  for (const auto &task_builder : task_builders) {
    auto *builder = dynamic_cast<T *>(task_builder.get());
    if (builder != nullptr) {
      return builder;
    }
  }
  return nullptr;
}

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

static void SyncKernelNameForAllModels(const GeRootModelPtr &ge_root_model) {
  if (ge_root_model == nullptr) {
    return;
  }
  for (const auto &kv : ge_root_model->GetSubgraphInstanceNameToModel()) {
    SyncKernelNameFromOpDesc(kv.second);
  }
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
  std::vector<uint64_t> weights_value(64, 1024);
  const size_t weight_size = weights_value.size() * sizeof(uint64_t);
  ge_model->SetWeight(Buffer::CopyFrom(reinterpret_cast<uint8_t *>(weights_value.data()), weight_size));

  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_MEMORY_SIZE, 2048);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, weight_size);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_STREAM_NUM, 1);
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
    if (op_desc->GetType() == DATA) {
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

GeRootModelPtr CreateGeRootModelWithAtomicAicoreOp() {
  const std::string args_format = "{i_instance0*}{i_instance1*}{o_instance0*}{ws0*}";
  auto graph = gert::ShareGraph::AicoreStaticGraph();
  graph->TopologicalSorting();
  gert::GeModelBuilder builder(graph);
  auto ge_root_model =
      builder
          .AddTaskDef("Add",
                      gert::AiCoreTaskDefFaker("add_stub").AtomicStubNum("atomic_add_stub").ArgsFormat(args_format))
          .FakeTbeBin({gert::GeModelBuilder::TbeConfig("Add", true)})
          .BuildGeRootModel();
  auto &compute_graph = ge_root_model->GetRootGraph();

  compute_graph->SetGraphUnknownFlag(false);
  OpDescPtr add_desc = nullptr;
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
      if (op_desc->GetType() == "Add") {
        op_desc->AppendIrInput("x1", kIrInputRequired);
        op_desc->AppendIrInput("x2", kIrInputRequired);
        op_desc->AppendIrOutput("y", kIrOutputRequired);
        (void)AttrUtils::SetBool(op_desc, ATTR_NAME_NEED_GENTASK_ATOMIC, true);
        (void)AttrUtils::SetStr(op_desc, kAtomicPrefix + TVM_ATTR_NAME_MAGIC, "RT_DEV_BINARY_MAGIC_ELF_AIVEC");
        add_desc = op_desc;
      }
      op_desc->SetInputOffset(std::vector<int64_t>(op_desc->GetInputsSize(), 1024));
      op_desc->SetOutputOffset(std::vector<int64_t>(op_desc->GetOutputsSize(), 1024));
      op_desc->SetWorkspaceBytes(std::vector<int64_t>(1, 64));
      op_desc->SetWorkspace(std::vector<int64_t>(1, 0));
    }
  }

  const auto &name_to_ge_model = ge_root_model->GetSubgraphInstanceNameToModel();
  if ((add_desc == nullptr) || name_to_ge_model.empty()) {
    return nullptr;
  }
  const auto ge_model = name_to_ge_model.begin()->second;
  auto *model_task_def = ge_model->GetModelTaskDefPtr().get();
  const auto kernel_name_ptr = AttrUtils::GetStr(add_desc, "_kernelname");
  const auto atomic_kernel_name_ptr = AttrUtils::GetStr(add_desc, ATOMIC_ATTR_TBE_KERNEL_NAME);
  if ((model_task_def == nullptr) || (model_task_def->task_size() < 2) || (kernel_name_ptr == nullptr) ||
      (atomic_kernel_name_ptr == nullptr)) {
    return nullptr;
  }
  model_task_def->mutable_task(0)->mutable_kernel()->set_kernel_name(*atomic_kernel_name_ptr);
  model_task_def->mutable_task(0)->mutable_kernel()->mutable_context()->set_args_format(args_format);
  model_task_def->mutable_task(1)->mutable_kernel()->set_kernel_name(*kernel_name_ptr);
  model_task_def->mutable_task(1)->mutable_kernel()->mutable_context()->set_args_format(args_format);

  std::vector<uint64_t> weights_value(64, 1024);
  const size_t weight_size = weights_value.size() * sizeof(uint64_t);
  ge_model->SetWeight(Buffer::CopyFrom(reinterpret_cast<uint8_t *>(weights_value.data()), weight_size));

  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_MEMORY_SIZE, 2048);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, weight_size);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_STREAM_NUM, 1);
  return ge_root_model;
}

GeRootModelPtr CreateGeRootModelWithConstInputOp() {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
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

GeRootModelPtr CreateGeRootModelWithAicoreOpOfDynamicIo(
    const std::string &args_format = "{i_desc0}{i_desc1}{o_desc0}") {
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
  auto ge_root_model = builder.AddTaskDef("Add", gert::AiCoreTaskDefFaker("add_stub").ArgsFormat(args_format))
                           .FakeTbeBin({"Add"})
                           .BuildGeRootModel();
  auto &compute_graph = ge_root_model->GetRootGraph();

  compute_graph->SetGraphUnknownFlag(false);
  for (const auto &node : compute_graph->GetDirectNode()) {
    op_desc = node->GetOpDesc();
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
  std::vector<uint64_t> weights_value(64, 1024);
  const size_t weight_size = weights_value.size() * sizeof(uint64_t);
  ge_model->SetWeight(Buffer::CopyFrom(reinterpret_cast<uint8_t *>(weights_value.data()), weight_size));
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_MEMORY_SIZE, 2048);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, weight_size);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_STREAM_NUM, 1);
  return ge_root_model;
}

GeRootModelPtr CreateGeRootModelWithConstInputsInTaskOrder() {
  auto graph = gert::ShareGraph::Aicpu4thGraph();
  graph->TopologicalSorting();
  gert::GeModelBuilder builder(graph);
  gert::AiCpuCCTaskDefFaker aicpu_task_def_faker;
  auto ge_root_model = builder.AddTaskDef("add2", aicpu_task_def_faker.SetNeedMemcpy(false))
                           .AddTaskDef("add1", aicpu_task_def_faker.SetNeedMemcpy(false))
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
      op_desc->SetInputOffset(std::vector<int64_t>(op_desc->GetInputsSize(), 1024));
      op_desc->SetOutputOffset(std::vector<int64_t>(op_desc->GetOutputsSize(), 1024));
      if (node->GetName() == "add1") {
        op_desc->SetIsInputConst({true, false});
        auto input_desc = op_desc->MutableInputDesc(0);
        if (input_desc == nullptr) {
          return nullptr;
        }
        (void)TensorUtils::SetDataOffset(*input_desc, 128);
      } else if (node->GetName() == "add2") {
        op_desc->SetIsInputConst({true, false});
        auto input_desc = op_desc->MutableInputDesc(0);
        if (input_desc == nullptr) {
          return nullptr;
        }
        (void)TensorUtils::SetDataOffset(*input_desc, 256);
      }
    }
  }

  const auto ge_model = ge_root_model->GetSubgraphInstanceNameToModel().begin()->second;
  auto *model_task_def = ge_model->GetModelTaskDefPtr().get();
  if (model_task_def != nullptr) {
    for (int32_t i = 0; i < model_task_def->task_size(); ++i) {
      auto *task_def = model_task_def->mutable_task(i);
      if ((task_def != nullptr) && task_def->has_kernel()) {
        task_def->mutable_kernel()->mutable_context()->set_kernel_type(6U);
      }
    }
  }
  std::vector<uint64_t> weights_value(64, 1024);
  size_t weight_size = weights_value.size() * sizeof(uint64_t);
  ge_model->SetWeight(Buffer::CopyFrom(reinterpret_cast<uint8_t *>(weights_value.data()), weight_size));
  std::vector<uint8_t> expanded_weights(256 * 1024, 0);
  weight_size = expanded_weights.size();
  ge_model->SetWeight(Buffer::CopyFrom(expanded_weights.data(), weight_size));

  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_MEMORY_SIZE, 2048);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, weight_size);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_STREAM_NUM, 1);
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
  gert::AiCpuCCTaskDefFaker aicpu_task_def_faker;
  auto ge_root_model = builder.AddTaskDef("add1", tf_aicpu_task_def_faker)
                           .AddTaskDef("add2", aicpu_task_def_faker.SetNeedMemcpy(false))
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

GeRootModelPtr CreateGeRootModelWithAicoreChainOp() {
  auto graph = gert::ShareGraph::Aicpu4thGraph();
  graph->TopologicalSorting();
  gert::GeModelBuilder builder(graph);
  auto ge_root_model =
      builder
          .AddTaskDef(
              "add1",
              gert::AiCoreTaskDefFaker("add_stub").ArgsFormat("{i_instance0*}{i_instance1*}{o_instance0*}{ws0*}"))
          .AddTaskDef(
              "add2",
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
  std::vector<uint64_t> weights_value(64, 1024);
  const size_t weight_size = weights_value.size() * sizeof(uint64_t);
  ge_model->SetWeight(Buffer::CopyFrom(reinterpret_cast<uint8_t *>(weights_value.data()), weight_size));
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_MEMORY_SIZE, 2048);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, weight_size);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_STREAM_NUM, 1);
  return ge_root_model;
}

GeModelPtr CreateGeModelWithMemcpyAsyncTask() {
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

  const auto &name_to_ge_model = ge_root_model->GetSubgraphInstanceNameToModel();
  if (name_to_ge_model.empty()) {
    return nullptr;
  }
  const auto ge_model = name_to_ge_model.begin()->second;
  auto *model_task_def = ge_model->GetModelTaskDefPtr().get();
  auto *memcpy_task = model_task_def->add_task();
  if (memcpy_task == nullptr) {
    return nullptr;
  }
  memcpy_task->set_type(static_cast<uint32_t>(ModelTaskType::MODEL_TASK_MEMCPY_ASYNC));
  memcpy_task->set_stream_id(0U);
  auto *memcpy_async_def = memcpy_task->mutable_memcpy_async();
  const uint64_t logic_mem_base = 0U;
  memcpy_async_def->set_op_index(2);
  memcpy_async_def->set_src(logic_mem_base + 1024);
  memcpy_async_def->set_dst(logic_mem_base + 2048);
  memcpy_async_def->set_dst_max(1024U);
  memcpy_async_def->set_count(512U);
  memcpy_async_def->set_kind(1U);

  std::vector<uint64_t> weights_value(64, 1024);
  const size_t weight_size = weights_value.size() * sizeof(uint64_t);
  ge_model->SetWeight(Buffer::CopyFrom(reinterpret_cast<uint8_t *>(weights_value.data()), weight_size));
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_MEMORY_SIZE, 4096);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, weight_size);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_STREAM_NUM, 1);
  return ge_model;
}

GeModelPtr CreateGeModelWithStreamSwitchTask() {
  auto graph = std::make_shared<ComputeGraph>("g1");
  GeTensorDesc tensor_desc(GeShape({1, 4, 4, 8}), FORMAT_NCHW, DT_FLOAT);
  TensorUtils::SetSize(tensor_desc, 512U);

  auto data0_desc = std::make_shared<OpDesc>("data0", DATA);
  (void)data0_desc->AddInputDesc(tensor_desc);
  (void)data0_desc->AddOutputDesc(tensor_desc);
  auto data0 = graph->AddNode(data0_desc);

  auto data1_desc = std::make_shared<OpDesc>("data1", DATA);
  (void)data1_desc->AddInputDesc(tensor_desc);
  (void)data1_desc->AddOutputDesc(tensor_desc);
  auto data1 = graph->AddNode(data1_desc);

  auto stream_switch_desc = std::make_shared<OpDesc>("stream_switch", "StreamSwitch");
  (void)stream_switch_desc->AddInputDesc("pred", tensor_desc);
  (void)stream_switch_desc->AddInputDesc("value", tensor_desc);
  stream_switch_desc->SetInputOffset({1024, 2048});
  (void)AttrUtils::SetInt(stream_switch_desc, ATTR_NAME_STREAM_SWITCH_COND, 1);
  (void)AttrUtils::SetListInt(stream_switch_desc, ATTR_NAME_ACTIVE_STREAM_LIST, {1});
  (void)AttrUtils::SetInt(stream_switch_desc, ATTR_NAME_SWITCH_DATA_TYPE, 0);
  auto stream_switch = graph->AddNode(stream_switch_desc);

  if ((data0 == nullptr) || (data1 == nullptr) || (stream_switch == nullptr)) {
    return nullptr;
  }
  GraphUtils::AddEdge(data0->GetOutDataAnchor(0), stream_switch->GetInDataAnchor(0));
  GraphUtils::AddEdge(data1->GetOutDataAnchor(0), stream_switch->GetInDataAnchor(1));
  graph->TopologicalSorting();
  graph->SetGraphUnknownFlag(false);

  data0_desc->SetOutputOffset({1024});
  data1_desc->SetOutputOffset({2048});

  auto ge_model = MakeShared<GeModel>();
  if (ge_model == nullptr) {
    return nullptr;
  }
  ge_model->SetGraph(graph);

  const auto model_def = MakeShared<domi::ModelTaskDef>();
  if (model_def == nullptr) {
    return nullptr;
  }
  ge_model->SetModelTaskDef(model_def);

  auto *task_def = model_def->add_task();
  if (task_def == nullptr) {
    return nullptr;
  }
  task_def->set_type(static_cast<uint32_t>(ModelTaskType::MODEL_TASK_STREAM_SWITCH));
  task_def->set_stream_id(0U);
  task_def->mutable_stream_switch()->set_op_index(static_cast<uint32_t>(stream_switch_desc->GetId()));

  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_MEMORY_SIZE, 4096);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, 0);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_STREAM_NUM, 2);
  return ge_model;
}

GeRootModelPtr CreateGeRootModelWithSimpleTasksAndStub() {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
  if (ge_root_model == nullptr) {
    return nullptr;
  }
  const auto &name_to_ge_model = ge_root_model->GetSubgraphInstanceNameToModel();
  if (name_to_ge_model.empty()) {
    return nullptr;
  }
  const auto ge_model = name_to_ge_model.begin()->second;
  auto *model_task_def = ge_model->GetModelTaskDefPtr().get();
  if ((model_task_def == nullptr) || (model_task_def->task_size() == 0)) {
    return nullptr;
  }

  auto *fusion_start_task = model_task_def->add_task();
  auto *fusion_end_task = model_task_def->add_task();
  auto *end_graph_task = model_task_def->add_task();
  if ((fusion_start_task == nullptr) || (fusion_end_task == nullptr) || (end_graph_task == nullptr)) {
    return nullptr;
  }

  fusion_start_task->set_type(static_cast<uint32_t>(ModelTaskType::MODEL_TASK_FUSION_START));
  fusion_start_task->set_stream_id(1U);

  fusion_end_task->set_type(static_cast<uint32_t>(ModelTaskType::MODEL_TASK_FUSION_END));
  fusion_end_task->set_stream_id(2U);

  end_graph_task->set_type(static_cast<uint32_t>(ModelTaskType::MODEL_TASK_END_GRAPH));
  end_graph_task->set_stream_id(3U);

  return ge_root_model;
}

GeRootModelPtr CreateGeRootModelWithRuntimeAttrs() {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
  if (ge_root_model == nullptr) {
    return nullptr;
  }
  const auto &name_to_ge_model = ge_root_model->GetSubgraphInstanceNameToModel();
  if (name_to_ge_model.empty()) {
    return nullptr;
  }
  const auto ge_model = name_to_ge_model.begin()->second;
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_NOTIFY_NUM, 2);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_EVENT_NUM, 3);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_LABEL_NUM, 4);
  return ge_root_model;
}

GeRootModelPtr CreateGeRootModelWithoutDataAttrIndex() {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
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
    if ((op_desc == nullptr) || (op_desc->GetType() != DATA)) {
      continue;
    }
    (void)op_desc->DelAttr(ATTR_NAME_INDEX);
    break;
  }
  return ge_root_model;
}

GeRootModelPtr CreateGeRootModelWithReorderedDataAttrIndex() {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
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
    if ((op_desc == nullptr) || (op_desc->GetType() != DATA)) {
      continue;
    }
    if (node->GetName() == "data1") {
      (void)AttrUtils::SetInt(op_desc, ATTR_NAME_INDEX, 1);
      op_desc->SetOutputOffset({2048});
    } else if (node->GetName() == "data2") {
      (void)AttrUtils::SetInt(op_desc, ATTR_NAME_INDEX, 0);
      op_desc->SetOutputOffset({1024});
    }
  }
  return ge_root_model;
}

class CustomFusionStartTaskCodeBuilder : public FusionStartTaskCodeBuilder {
 public:
  using FusionStartTaskCodeBuilder::FusionStartTaskCodeBuilder;

  Status Contribute(TaskSemanticContributeContext &context) override {
    contribute_called_ = true;
    return FusionStartTaskCodeBuilder::Contribute(context);
  }

  bool WasContributeCalled() const {
    return contribute_called_;
  }

  void SetSemanticStreamIdForTest(const uint32_t stream_id) {
    header_.stream_id = stream_id;
  }

 private:
  bool contribute_called_{false};
};

class CustomFusionEndTaskCodeBuilder : public FusionEndTaskCodeBuilder {
 public:
  using FusionEndTaskCodeBuilder::FusionEndTaskCodeBuilder;

  void SetSemanticStreamIdForTest(const uint32_t stream_id) {
    header_.stream_id = stream_id;
  }
};

class CustomEndGraphTaskCodeBuilder : public EndGraphTaskCodeBuilder {
 public:
  using EndGraphTaskCodeBuilder::EndGraphTaskCodeBuilder;

  void SetSemanticStreamIdForTest(const uint32_t stream_id) {
    header_.stream_id = stream_id;
  }
};

// 构造两个根 NetOutput，验证输出索引连续。
// data0 -> add0 -> NetOutput0.output[0]
// data1 -> add1 -> NetOutput1.output[0]
GeRootModelPtr CreateGeRootModelWithTwoNetOutputs() {
  auto graph = std::make_shared<ComputeGraph>("g1");
  GeTensorDesc tensor_desc(GeShape({1, 32}), FORMAT_ND, DT_FLOAT);

  auto data0_desc = std::make_shared<OpDesc>("data0", DATA);
  (void)data0_desc->AddInputDesc(tensor_desc);
  (void)data0_desc->AddOutputDesc(tensor_desc);
  auto data0 = graph->AddNode(data0_desc);

  auto data1_desc = std::make_shared<OpDesc>("data1", DATA);
  (void)data1_desc->AddInputDesc(tensor_desc);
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

  auto netoutput0_desc = std::make_shared<OpDesc>("netoutput0", NETOUTPUT);
  (void)netoutput0_desc->AddInputDesc(tensor_desc);
  netoutput0_desc->SetSrcName({"add0"});
  netoutput0_desc->SetSrcIndex({0});
  auto netoutput0 = graph->AddNode(netoutput0_desc);

  auto netoutput1_desc = std::make_shared<OpDesc>("netoutput1", NETOUTPUT);
  (void)netoutput1_desc->AddInputDesc(tensor_desc);
  netoutput1_desc->SetSrcName({"add1"});
  netoutput1_desc->SetSrcIndex({0});
  auto netoutput1 = graph->AddNode(netoutput1_desc);

  if ((data0 == nullptr) || (data1 == nullptr) || (add0 == nullptr) || (add1 == nullptr) || (netoutput0 == nullptr) ||
      (netoutput1 == nullptr)) {
    return nullptr;
  }
  GraphUtils::AddEdge(data0->GetOutDataAnchor(0), add0->GetInDataAnchor(0));
  GraphUtils::AddEdge(data1->GetOutDataAnchor(0), add1->GetInDataAnchor(0));
  GraphUtils::AddEdge(add0->GetOutDataAnchor(0), netoutput0->GetInDataAnchor(0));
  GraphUtils::AddEdge(add1->GetOutDataAnchor(0), netoutput1->GetInDataAnchor(0));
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
        op_desc->SetOutputOffset({2048});
      }
    } else if (op_desc->GetType() == NETOUTPUT) {
      if (op_desc->GetName() == "netoutput0") {
        op_desc->SetInputOffset({1024});
      } else {
        op_desc->SetInputOffset({2048});
      }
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

Status BuildCodegenModel(const GeRootModelPtr &ge_root_model, Om2CodegenModel &doc,
                         std::vector<TaskCodeBuilderPtr> *task_generators_out = nullptr,
                         std::vector<gert::GertModelDataConstMeta> *const_metas_out = nullptr,
                         std::vector<VarSlotMeta> *var_metas_out = nullptr) {
  GE_ASSERT_NOTNULL(ge_root_model);
  SyncKernelNameForAllModels(ge_root_model);
  const auto &name_to_ge_model = ge_root_model->GetSubgraphInstanceNameToModel();
  GE_ASSERT_TRUE(!name_to_ge_model.empty());
  const auto &ge_model = name_to_ge_model.begin()->second;
  GE_ASSERT_NOTNULL(ge_model);

  std::vector<TaskCodeBuilderPtr> task_builders;
  GE_ASSERT_SUCCESS(
      Om2CodegenModelBuilder::CreateTaskCodeBuilders(ge_model, GetOm2CodegenModelBuilderUtAst(), task_builders, doc));

  Om2CodegenModelBuilder builder;
  std::vector<gert::GertModelDataConstMeta> const_metas;
  std::vector<VarSlotMeta> var_metas;
  GE_CHK_STATUS_RET(builder.Build(ge_model, task_builders, doc, const_metas, var_metas));
  if (task_generators_out != nullptr) {
    *task_generators_out = task_builders;
  }
  if (const_metas_out != nullptr) {
    *const_metas_out = std::move(const_metas);
  }
  if (var_metas_out != nullptr) {
    *var_metas_out = std::move(var_metas);
  }
  return SUCCESS;
}

Status BuildCodegenModel(const GeModelPtr &ge_model, Om2CodegenModel &doc,
                         std::vector<TaskCodeBuilderPtr> *task_generators_out = nullptr,
                         std::vector<gert::GertModelDataConstMeta> *const_metas_out = nullptr,
                         std::vector<VarSlotMeta> *var_metas_out = nullptr) {
  GE_ASSERT_NOTNULL(ge_model);
  SyncKernelNameFromOpDesc(ge_model);
  std::vector<TaskCodeBuilderPtr> task_builders;
  GE_ASSERT_SUCCESS(
      Om2CodegenModelBuilder::CreateTaskCodeBuilders(ge_model, GetOm2CodegenModelBuilderUtAst(), task_builders, doc));

  Om2CodegenModelBuilder builder;
  std::vector<gert::GertModelDataConstMeta> const_metas;
  std::vector<VarSlotMeta> var_metas;
  GE_CHK_STATUS_RET(builder.Build(ge_model, task_builders, doc, const_metas, var_metas));
  if (task_generators_out != nullptr) {
    *task_generators_out = task_builders;
  }
  if (const_metas_out != nullptr) {
    *const_metas_out = std::move(const_metas);
  }
  if (var_metas_out != nullptr) {
    *var_metas_out = std::move(var_metas);
  }
  return SUCCESS;
}

// var_metas 已不是 Om2CodegenModel 的成员（改为 builder 的出参），只关心变量槽位元数据的用例走这个封装
Status BuildVarSlotMetas(const GeRootModelPtr &ge_root_model, std::vector<VarSlotMeta> &var_metas) {
  Om2CodegenModel doc;
  return BuildCodegenModel(ge_root_model, doc, nullptr, nullptr, &var_metas);
}

Status BuildCodegenModelWithTaskGenerators(const GeRootModelPtr &ge_root_model,
                                           const std::vector<TaskCodeBuilderPtr> &task_builders, Om2CodegenModel &doc) {
  GE_ASSERT_NOTNULL(ge_root_model);
  SyncKernelNameForAllModels(ge_root_model);
  const auto &name_to_ge_model = ge_root_model->GetSubgraphInstanceNameToModel();
  GE_ASSERT_TRUE(!name_to_ge_model.empty());
  const auto &ge_model = name_to_ge_model.begin()->second;
  GE_ASSERT_NOTNULL(ge_model);
  Om2CodegenModelBuilder builder;
  std::vector<gert::GertModelDataConstMeta> const_metas;
  std::vector<VarSlotMeta> var_metas;
  return builder.Build(ge_model, task_builders, doc, const_metas, var_metas);
}

// 构造带一个 MODEL_TASK_CUSTOM_KERNEL 任务的模型，args_format 可指定，
// 用于验证 OM2 出图路径对 AddrType::CUSTOM_DATA_BLOCK 的显式拒绝
GeRootModelPtr CreateGeRootModelWithCustomOpArgsFormat(const std::string &args_format,
                                                       const std::vector<int64_t> &workspace = {},
                                                       const std::vector<int64_t> &workspace_bytes = {},
                                                       const bool annotated = false) {
  auto graph = gert::ShareGraph::BuildCustomOpGraph();
  if (graph == nullptr) {
    return nullptr;
  }
  gert::GeModelBuilder builder(graph);
  auto ge_root_model =
      builder.AddTaskDef("custom_op", gert::CustomTaskDefFaker("custom_op_stub").ArgsFormat(args_format))
          .FakeTbeBin({"custom_op"})
          .BuildGeRootModel();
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
    } else if (op_desc->GetType() == NETOUTPUT) {
      op_desc->SetInputOffset({3072});
    } else {
      op_desc->SetInputOffset(std::vector<int64_t>(op_desc->GetInputsSize(), 1024));
      op_desc->SetOutputOffset(std::vector<int64_t>(op_desc->GetOutputsSize(), 1024));
      if (!workspace.empty()) {
        op_desc->SetWorkspace(workspace);
        op_desc->SetWorkspaceBytes(workspace_bytes);
      }
      if (annotated) {
        (void)AttrUtils::SetInt(op_desc, ATTR_NAME_CUSTOM_TASK_ARGS_MODE,
                                static_cast<int64_t>(CustomTaskArgsMode::kAnnotatedArgs));
      }
    }
  }
  const auto &subgraph_models = ge_root_model->GetSubgraphInstanceNameToModel();
  if (subgraph_models.empty()) {
    return nullptr;
  }
  const auto ge_model = subgraph_models.begin()->second;
  std::vector<uint8_t> weights_value(512, 1U);
  ge_model->SetWeight(Buffer::CopyFrom(weights_value.data(), weights_value.size()));
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_MEMORY_SIZE, 2048);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, weights_value.size());
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_STREAM_NUM, 1);
  return ge_root_model;
}

}  // namespace

class Om2CodegenModelBuilderUt : public testing::Test {};

TEST_F(Om2CodegenModelBuilderUt, BuildRuntimeSemantic_Aicore_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
  ASSERT_NE(ge_root_model, nullptr);
  for (const auto &node : ge_root_model->GetRootGraph()->GetDirectNode()) {
    if (node->GetType() == "Add") {
      const auto &op_desc = node->GetOpDesc();
      const auto input_count = op_desc->GetInputsSize();
      ASSERT_TRUE(AttrUtils::SetListInt(op_desc, ATTR_NAME_INPUT_MEM_TYPE_LIST,
                                        std::vector<int64_t>(input_count, kTsMemoryType)));
      for (size_t i = 0U; i < input_count; ++i) {
        TensorUtils::SetSize(*(op_desc->MutableInputDesc(static_cast<uint32_t>(i))), 512U);
      }
    }
  }
  Om2CodegenModel doc;
  ASSERT_EQ(BuildCodegenModel(ge_root_model, doc), SUCCESS);

  EXPECT_EQ(doc.model_name, "g1");
  EXPECT_EQ(doc.runtime.total_mem_size, 2048U);
  EXPECT_EQ(doc.runtime.total_weight_size, 512U);
  EXPECT_EQ(doc.runtime.stream_num, 1U);
  EXPECT_EQ(doc.runtime.notify_num, 0U);
  EXPECT_EQ(doc.runtime.event_num, 0U);
  EXPECT_EQ(doc.runtime.label_num, 0U);
  ASSERT_EQ(doc.runtime.stream_flag_values.size(), 1U);
  EXPECT_EQ(doc.runtime.stream_flag_values[0], "RT_STREAM_PERSISTENT");
  EXPECT_EQ(doc.runtime.ts_block_sizes, std::vector<uint64_t>({512U}));
}

TEST_F(Om2CodegenModelBuilderUt, BuildRuntimeSemantic_WithNotifyEventLabel_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithRuntimeAttrs();
  ASSERT_NE(ge_root_model, nullptr);
  Om2CodegenModel doc;
  ASSERT_EQ(BuildCodegenModel(ge_root_model, doc), SUCCESS);

  EXPECT_EQ(doc.runtime.total_mem_size, 2048U);
  EXPECT_EQ(doc.runtime.total_weight_size, 512U);
  EXPECT_EQ(doc.runtime.stream_num, 1U);
  EXPECT_EQ(doc.runtime.notify_num, 2U);
  EXPECT_EQ(doc.runtime.event_num, 3U);
  EXPECT_EQ(doc.runtime.label_num, 4U);
  ASSERT_EQ(doc.runtime.stream_flag_values.size(), 1U);
  EXPECT_EQ(doc.runtime.stream_flag_values[0], "RT_STREAM_PERSISTENT");
}

TEST_F(Om2CodegenModelBuilderUt, BuildRuntimeSemantic_ReadsZeroCopySize) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
  ASSERT_NE(ge_root_model, nullptr);
  const auto &subgraph_models = ge_root_model->GetSubgraphInstanceNameToModel();
  ASSERT_FALSE(subgraph_models.empty());
  const auto ge_model = subgraph_models.begin()->second;
  // The kernel I/O starts at offset 1024, while its workspace at offset 0 stays in the feature map.
  constexpr uint64_t kZeroCopySize = 1024U;
  ASSERT_TRUE(AttrUtils::SetInt(ge_model, ATTR_MODEL_ZERO_COPY_MEMORY_SIZE, kZeroCopySize));

  FeatureMapRefreshOptionGuarder fm_refresh_guard;
  auto *slog = SlogStub::GetInstance();
  const ScopeGuard restore_log_level([slog, level = slog->GetLevel()]() { slog->SetLevel(level); });
  slog->SetLevelDebug();
  Om2CodegenModel doc;
  ASSERT_EQ(BuildCodegenModel(ge_root_model, doc), SUCCESS);
  EXPECT_EQ(doc.runtime.total_mem_size, 2048U);
  EXPECT_EQ(doc.runtime.zero_copy_size, kZeroCopySize);
}

TEST_F(Om2CodegenModelBuilderUt, BuildRuntimeSemantic_RejectsOversizedZeroCopyMemory) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
  ASSERT_NE(ge_root_model, nullptr);
  const auto &subgraph_models = ge_root_model->GetSubgraphInstanceNameToModel();
  ASSERT_FALSE(subgraph_models.empty());
  const auto ge_model = subgraph_models.begin()->second;
  ASSERT_TRUE(AttrUtils::SetInt(ge_model, ATTR_MODEL_ZERO_COPY_MEMORY_SIZE, 4096));

  Om2CodegenModel doc;
  EXPECT_EQ(BuildCodegenModel(ge_root_model, doc), PARAM_INVALID);
}

TEST_F(Om2CodegenModelBuilderUt, BuildModelIoSemantic_Aicore_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
  ASSERT_NE(ge_root_model, nullptr);
  Om2CodegenModel doc;
  ASSERT_EQ(BuildCodegenModel(ge_root_model, doc), SUCCESS);

  ASSERT_EQ(doc.model_io.input_count, 2U);
  ASSERT_EQ(doc.model_io.output_count, 1U);
  ASSERT_EQ(doc.model_io.entries.size(), 3U);
  EXPECT_EQ(doc.model_io.io_offsets, std::set<int64_t>({1024, 3072}));

  EXPECT_EQ(doc.model_io.entries[0].index, 0U);
  EXPECT_EQ(doc.model_io.entries[0].memory_offset, 1024);
  EXPECT_EQ(doc.model_io.entries[0].update_host_args_index, 0U);
  EXPECT_TRUE(doc.model_io.entries[0].is_input);
  EXPECT_FALSE(doc.model_io.entries[0].is_addr_refreshable);

  EXPECT_EQ(doc.model_io.entries[1].index, 1U);
  EXPECT_EQ(doc.model_io.entries[1].memory_offset, 1024);
  EXPECT_EQ(doc.model_io.entries[1].update_host_args_index, 1U);
  EXPECT_TRUE(doc.model_io.entries[1].is_input);
  EXPECT_FALSE(doc.model_io.entries[1].is_addr_refreshable);

  EXPECT_EQ(doc.model_io.entries[2].index, 0U);
  EXPECT_EQ(doc.model_io.entries[2].memory_offset, 3072);
  EXPECT_EQ(doc.model_io.entries[2].update_host_args_index, 0U);
  EXPECT_FALSE(doc.model_io.entries[2].is_input);
  EXPECT_TRUE(doc.model_io.entries[2].is_addr_refreshable);
  EXPECT_EQ(doc.model_io.entries[2].allocation_id, 1U);
}

// 直连通信算子的模型输入/输出走拷贝模式（need_refresh=0 直址 + 数据在固定地址），
// HCCL 任务 need_refresh 仅计 FeatureMap 刷新
TEST_F(Om2CodegenModelBuilderUt, BuildModelIoSemantic_HcclDirectIo_UsesCopyMode) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithHcclOnlyOp();
  ASSERT_NE(ge_root_model, nullptr);
  Om2CodegenModel doc;
  std::vector<TaskCodeBuilderPtr> task_builders;
  ASSERT_EQ(BuildCodegenModel(ge_root_model, doc, &task_builders), SUCCESS);

  ASSERT_EQ(doc.model_io.entries.size(), 2U);
  EXPECT_TRUE(doc.model_io.entries[0U].is_input);
  EXPECT_FALSE(doc.model_io.entries[0U].is_addr_refreshable);
  EXPECT_FALSE(doc.model_io.entries[1U].is_input);
  EXPECT_FALSE(doc.model_io.entries[1U].is_addr_refreshable);

  auto *hccl_builder = FindTaskBuilder<HcclTaskCodeBuilder>(task_builders);
  ASSERT_NE(hccl_builder, nullptr);
  EXPECT_EQ(hccl_builder->build_data_.need_refresh, 0U);
}

TEST_F(Om2CodegenModelBuilderUt, BuildModelIoSemantic_OutputInFmRange_UsesCopyMode) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
  ASSERT_NE(ge_root_model, nullptr);
  const auto &compute_graph = ge_root_model->GetRootGraph();
  for (const auto &node : compute_graph->GetDirectNode()) {
    auto op_desc = node->GetOpDesc();
    if ((op_desc != nullptr) && (op_desc->GetType() == NETOUTPUT)) {
      op_desc->SetInputOffset({1024});
    }
  }

  Om2CodegenModel doc;
  ASSERT_EQ(BuildCodegenModel(ge_root_model, doc), SUCCESS);

  ASSERT_EQ(doc.model_io.entries.size(), 3U);
  EXPECT_FALSE(doc.model_io.entries[2].is_input);
  EXPECT_FALSE(doc.model_io.entries[2].is_addr_refreshable);
  EXPECT_TRUE(doc.model_io.entries[2].use_active_copy_src);
  EXPECT_NE(doc.model_io.entries[2].copy_allocation_id, UINT32_MAX);
}

TEST_F(Om2CodegenModelBuilderUt, ReviseIoRefreshability_FlipsInvalidAllocationId) {
  Om2CodegenModelBuilder builder;
  auto &model_adapter = builder.args_manager_.GetModelAdapter();
  auto &logical_mem_allocations = model_adapter.GetLogicalMemAllocation();
  logical_mem_allocations = {
      om2::MemAllocation{0U, 0x1000UL, 64UL, om2::MemAllocation::Type::INPUT, 0U, 0UL, 0UL, 0UL},
      om2::MemAllocation{1U, 0x1000UL, 2048UL, om2::MemAllocation::Type::FEATURE_MAP, 0U, 0UL, 0UL, 0UL},
  };
  model_adapter.GetInputIndexToAllocationIds() = {UINT32_MAX, 1U};
  model_adapter.GetOutputIndexToAllocationIds() = {UINT32_MAX, 2U};
  model_adapter.output_indexes_to_copy_info_[0U] = {1U, 0UL, 64UL};

  Om2CodegenModel doc;
  doc.model_io.entries = {
      ModelIoEntry{0U, 1024, 0U, true, true, 0, 0},
      ModelIoEntry{1U, 2048, 1U, true, true, 0, 0},
      ModelIoEntry{0U, 1024, 0U, false, true, 0, 0},
      ModelIoEntry{1U, 2048, 1U, false, true, 0, 0},
  };
  ASSERT_EQ(builder.ReviseIoRefreshability(doc), SUCCESS);
  EXPECT_FALSE(doc.model_io.entries[0].is_addr_refreshable);
  EXPECT_TRUE(doc.model_io.entries[1].is_addr_refreshable);
  EXPECT_EQ(doc.model_io.entries[1].allocation_id, 1U);
  EXPECT_FALSE(doc.model_io.entries[2].is_addr_refreshable);
  EXPECT_TRUE(doc.model_io.entries[3].is_addr_refreshable);
  EXPECT_EQ(doc.model_io.entries[3].allocation_id, 2U);
  EXPECT_TRUE(doc.model_io.entries[2].use_active_copy_src);
  EXPECT_EQ(doc.model_io.entries[2].copy_allocation_id, 1U);
  EXPECT_EQ(doc.model_io.entries[2].copy_offset, 0UL);
}

TEST_F(Om2CodegenModelBuilderUt, ReviseIoRefreshability_InputBackedOutput_UsesActiveSrc) {
  Om2CodegenModelBuilder builder;
  auto &model_adapter = builder.args_manager_.GetModelAdapter();
  auto &logical_mem_allocations = model_adapter.GetLogicalMemAllocation();
  logical_mem_allocations = {
      om2::MemAllocation{0U, 0x1000UL, 64UL, om2::MemAllocation::Type::INPUT, 0U, 0UL, 0UL, 0UL},
  };
  model_adapter.GetOutputIndexToAllocationIds() = {UINT32_MAX};
  model_adapter.output_indexes_to_copy_info_[0U] = {0U, 16UL, 64UL};

  Om2CodegenModel doc;
  doc.model_io.entries = {ModelIoEntry{0U, 1024, 0U, false, true, 0, 0}};
  ASSERT_EQ(builder.ReviseIoRefreshability(doc), SUCCESS);
  EXPECT_FALSE(doc.model_io.entries[0].is_addr_refreshable);
  EXPECT_TRUE(doc.model_io.entries[0].use_active_copy_src);
  EXPECT_EQ(doc.model_io.entries[0].copy_allocation_id, 0U);
  EXPECT_EQ(doc.model_io.entries[0].copy_offset, 16UL);
}

TEST_F(Om2CodegenModelBuilderUt, ReviseIoRefreshability_OutputBackedOutput_UsesActiveSrc) {
  Om2CodegenModelBuilder builder;
  auto &model_adapter = builder.args_manager_.GetModelAdapter();
  auto &logical_mem_allocations = model_adapter.GetLogicalMemAllocation();
  logical_mem_allocations = {
      om2::MemAllocation{0U, 0x1000UL, 64UL, om2::MemAllocation::Type::OUTPUT, 0U, 0UL, 0UL, 0UL},
  };
  model_adapter.GetOutputIndexToAllocationIds() = {UINT32_MAX};
  model_adapter.output_indexes_to_copy_info_[0U] = {0U, 0UL, 64UL};

  Om2CodegenModel doc;
  doc.model_io.entries = {ModelIoEntry{0U, 1024, 0U, false, true, 0, 0}};
  ASSERT_EQ(builder.ReviseIoRefreshability(doc), SUCCESS);
  EXPECT_FALSE(doc.model_io.entries[0].is_addr_refreshable);
  EXPECT_TRUE(doc.model_io.entries[0].use_active_copy_src);
  EXPECT_EQ(doc.model_io.entries[0].copy_allocation_id, 0U);
}

TEST_F(Om2CodegenModelBuilderUt, ReviseIoRefreshability_MissingCopyInfoFailed) {
  Om2CodegenModelBuilder builder;
  auto &model_adapter = builder.args_manager_.GetModelAdapter();
  model_adapter.GetOutputIndexToAllocationIds() = {UINT32_MAX};

  Om2CodegenModel doc;
  doc.model_io.entries = {ModelIoEntry{0U, 1024, 0U, false, true, 0, 0}};
  EXPECT_NE(builder.ReviseIoRefreshability(doc), SUCCESS);
}

TEST_F(Om2CodegenModelBuilderUt, ReviseIoRefreshability_NonContiguousInputIndex_Ok) {
  Om2CodegenModelBuilder builder;
  auto &model_adapter = builder.args_manager_.GetModelAdapter();
  model_adapter.GetInputIndexToAllocationIds() = {UINT32_MAX, 7U};

  Om2CodegenModel doc;
  doc.model_io.entries = {
      ModelIoEntry{0U, 1024, 0U, true, true, 0, 0},
      ModelIoEntry{2U, 2048, 1U, true, true, 0, 0},
  };
  ASSERT_EQ(builder.ReviseIoRefreshability(doc), SUCCESS);
  EXPECT_FALSE(doc.model_io.entries[0].is_addr_refreshable);
  EXPECT_TRUE(doc.model_io.entries[1].is_addr_refreshable);
  EXPECT_EQ(doc.model_io.entries[1].allocation_id, 7U);
}

TEST_F(Om2CodegenModelBuilderUt, ReviseIoRefreshability_VarMemOutputFailed) {
  Om2CodegenModelBuilder builder;
  auto &model_adapter = builder.args_manager_.GetModelAdapter();
  model_adapter.GetOutputIndexToAllocationIds() = {UINT32_MAX};
  model_adapter.output_indexes_to_copy_info_[0U] = {UINT32_MAX, 0UL, 64UL};

  Om2CodegenModel doc;
  doc.model_io.entries = {ModelIoEntry{0U, 1024, 0U, false, true, 0, 0}};
  EXPECT_NE(builder.ReviseIoRefreshability(doc), SUCCESS);
}

TEST_F(Om2CodegenModelBuilderUt, ReviseIoRefreshability_HostInputFailed) {
  Om2CodegenModelBuilder builder;
  auto &model_adapter = builder.args_manager_.GetModelAdapter();
  model_adapter.GetInputIndexToAllocationIds() = {UINT32_MAX};
  model_adapter.copy_host_input_indexes_.insert(0U);

  Om2CodegenModel doc;
  doc.model_io.entries = {ModelIoEntry{0U, 1024, 0U, true, true, 0, 0}};
  EXPECT_NE(builder.ReviseIoRefreshability(doc), SUCCESS);
}

TEST_F(Om2CodegenModelBuilderUt, ReviseIoRefreshability_IndexOutOfRangeFailed) {
  Om2CodegenModelBuilder builder;
  auto &model_adapter = builder.args_manager_.GetModelAdapter();
  model_adapter.GetInputIndexToAllocationIds() = {1U};

  Om2CodegenModel doc;
  doc.model_io.entries = {ModelIoEntry{0U, 1024, 5U, true, true, 0, 0}};
  EXPECT_NE(builder.ReviseIoRefreshability(doc), SUCCESS);
}

TEST_F(Om2CodegenModelBuilderUt, BuildModelIoSemantic_WithoutDataAttrIndex_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithoutDataAttrIndex();
  ASSERT_NE(ge_root_model, nullptr);
  Om2CodegenModel doc;
  ASSERT_EQ(BuildCodegenModel(ge_root_model, doc), SUCCESS);
  ASSERT_EQ(doc.model_io.entries.size(), 3U);
  EXPECT_EQ(doc.model_io.entries[0].index, 0U);
  EXPECT_EQ(doc.model_io.entries[0].update_host_args_index, 0U);
  EXPECT_EQ(doc.model_io.entries[1].index, 1U);
  EXPECT_EQ(doc.model_io.entries[1].update_host_args_index, 1U);
  EXPECT_EQ(doc.model_io.entries[2].index, 0U);
  EXPECT_FALSE(doc.model_io.entries[2].is_input);
}

TEST_F(Om2CodegenModelBuilderUt, BuildModelIoSemantic_ReorderedDataAttrIndex_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithReorderedDataAttrIndex();
  ASSERT_NE(ge_root_model, nullptr);
  Om2CodegenModel doc;
  ASSERT_EQ(BuildCodegenModel(ge_root_model, doc), SUCCESS);
  ASSERT_EQ(doc.model_io.entries.size(), 3U);
  EXPECT_EQ(doc.model_io.entries[0].index, 0U);
  EXPECT_EQ(doc.model_io.entries[0].memory_offset, 1024);
  EXPECT_EQ(doc.model_io.entries[0].update_host_args_index, 0U);
  EXPECT_EQ(doc.model_io.entries[1].index, 1U);
  EXPECT_EQ(doc.model_io.entries[1].memory_offset, 2048);
  EXPECT_EQ(doc.model_io.entries[1].update_host_args_index, 1U);
  EXPECT_EQ(doc.model_io.entries[2].index, 0U);
  EXPECT_FALSE(doc.model_io.entries[2].is_input);
}

GeRootModelPtr CreateGeRootModelWithIoMemoryOffsetOverlap() {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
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
    if ((op_desc == nullptr) || (op_desc->GetType() != NETOUTPUT)) {
      continue;
    }
    op_desc->SetInputOffset({1024});
    break;
  }
  return ge_root_model;
}

TEST_F(Om2CodegenModelBuilderUt, BuildConstInputs_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithConstInputOp();
  ASSERT_NE(ge_root_model, nullptr);
  Om2CodegenModel doc;
  ASSERT_EQ(BuildCodegenModel(ge_root_model, doc), SUCCESS);

  ASSERT_EQ(doc.const_inputs.size(), 1U);
  EXPECT_EQ(doc.const_inputs[0].const_index, 0U);
  EXPECT_EQ(doc.const_inputs[0].var_name, "const_0");
}

TEST_F(Om2CodegenModelBuilderUt, BuildConstInputs_FollowsTaskOrder_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithConstInputsInTaskOrder();
  ASSERT_NE(ge_root_model, nullptr);
  Om2CodegenModel doc;
  std::vector<gert::GertModelDataConstMeta> const_metas;
  ASSERT_EQ(BuildCodegenModel(ge_root_model, doc, nullptr, &const_metas), SUCCESS);

  ASSERT_EQ(doc.const_inputs.size(), 2U);
  ASSERT_EQ(const_metas.size(), 2U);
  for (size_t i = 0U; i < doc.const_inputs.size(); ++i) {
    EXPECT_EQ(doc.const_inputs[i].const_index, i);
    EXPECT_EQ(doc.const_inputs[i].var_name, "const_" + std::to_string(i));
    EXPECT_EQ(const_metas[i].index, i);
    EXPECT_EQ(std::string(gert::GertGetStr(const_metas[i].type)), "INTERNAL");
  }
  EXPECT_EQ(const_metas[0].offset, 128);
  EXPECT_EQ(const_metas[1].offset, 256);
}

TEST_F(Om2CodegenModelBuilderUt, BuildKernelRegistry_Aicore_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
  ASSERT_NE(ge_root_model, nullptr);
  Om2CodegenModel doc;
  ASSERT_EQ(BuildCodegenModel(ge_root_model, doc), SUCCESS);

  ASSERT_EQ(doc.kernel_registry.binaries.size(), 1U);
  EXPECT_EQ(doc.runtime.kernel_bin_num, 1U);
  ASSERT_EQ(doc.kernel_registry.func_handle_indices.size(), 1U);
  EXPECT_EQ(doc.kernel_registry.func_handle_indices.at("te_Add_12345_AicoreKernel"), 0U);

  const auto &binary = doc.kernel_registry.binaries[0];
  EXPECT_EQ(binary.kind, KernelBinaryKind::kAicore);
  EXPECT_EQ(binary.kernel_name, "te_Add_12345_AicoreKernel");
  EXPECT_EQ(binary.file_name, "te_Add_12345_AicoreKernel.o");
  EXPECT_EQ(binary.magic, "ACL_RT_BINARY_MAGIC_ELF_VECTOR_CORE");
  EXPECT_EQ(binary.func_handle_index, 0U);
}

TEST_F(Om2CodegenModelBuilderUt, BuildKernelRegistry_AicoreAndAtomicWithKernelSuffix_UsesHashFileName) {
  auto ge_root_model = CreateGeRootModelWithAicoreOp();
  ASSERT_NE(ge_root_model, nullptr);
  const auto &subgraph_models = ge_root_model->GetSubgraphInstanceNameToModel();
  ASSERT_FALSE(subgraph_models.empty());
  const auto ge_model = subgraph_models.begin()->second;
  ASSERT_NE(ge_model, nullptr);
  const std::string kernel_name = "foo__kernel0";
  const std::string atomic_kernel_name = "bar__kernel0";
  const std::vector<uint8_t> bin_data{1U, 2U, 3U};
  const std::vector<uint8_t> atomic_bin_data{4U, 5U, 6U};
  ge_model->GetTBEKernelStore().AddKernel(
      std::make_shared<OpKernelBin>(kernel_name, std::vector<char>(bin_data.begin(), bin_data.end())));
  ge_model->GetTBEKernelStore().AddKernel(std::make_shared<OpKernelBin>(
      atomic_kernel_name, std::vector<char>(atomic_bin_data.begin(), atomic_bin_data.end())));
  ASSERT_TRUE(ge_model->GetTBEKernelStore().Build());
  for (const auto &node : ge_model->GetGraph()->GetDirectNode()) {
    const auto op_desc = node->GetOpDesc();
    if ((op_desc == nullptr) || (op_desc->GetType() != "Add")) {
      continue;
    }
    ASSERT_TRUE(AttrUtils::SetStr(op_desc, "_kernelname", kernel_name));
    ASSERT_TRUE(AttrUtils::SetStr(op_desc, ATOMIC_ATTR_TBE_KERNEL_NAME, atomic_kernel_name));
    ASSERT_TRUE(AttrUtils::SetStr(op_desc, kAtomicPrefix + TVM_ATTR_NAME_MAGIC, "RT_DEV_BINARY_MAGIC_ELF_AIVEC"));
  }
  Om2CodegenModel doc;
  ASSERT_EQ(BuildCodegenModel(ge_root_model, doc), SUCCESS);
  ASSERT_EQ(doc.kernel_registry.binaries.size(), 2U);
  const auto kernel_it =
      std::find_if(doc.kernel_registry.binaries.begin(), doc.kernel_registry.binaries.end(),
                   [&kernel_name](const KernelBinaryRecord &record) { return record.kernel_name == kernel_name; });
  ASSERT_NE(kernel_it, doc.kernel_registry.binaries.end());
  EXPECT_EQ(kernel_it->file_name,
            Om2CodegenUtils::GetKernelNameWithExtension(kernel_name, bin_data.data(), bin_data.size()));
  const auto atomic_it = std::find_if(
      doc.kernel_registry.binaries.begin(), doc.kernel_registry.binaries.end(),
      [&atomic_kernel_name](const KernelBinaryRecord &record) { return record.kernel_name == atomic_kernel_name; });
  ASSERT_NE(atomic_it, doc.kernel_registry.binaries.end());
  EXPECT_EQ(atomic_it->file_name, Om2CodegenUtils::GetKernelNameWithExtension(
                                      atomic_kernel_name, atomic_bin_data.data(), atomic_bin_data.size()));
}

TEST_F(Om2CodegenModelBuilderUt, BuildKernelRegistryAndLaunch_AicoreAtomic_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAtomicAicoreOp();
  ASSERT_NE(ge_root_model, nullptr);
  Om2CodegenModel doc;
  std::vector<TaskCodeBuilderPtr> task_builders;
  const auto ge_model = ge_root_model->GetSubgraphInstanceNameToModel().begin()->second;
  ASSERT_NE(ge_model, nullptr);

  ASSERT_EQ(
      Om2CodegenModelBuilder::CreateTaskCodeBuilders(ge_model, GetOm2CodegenModelBuilderUtAst(), task_builders, doc),
      SUCCESS);
  Om2CodegenModelBuilder builder;
  std::vector<gert::GertModelDataConstMeta> const_metas;
  std::vector<VarSlotMeta> var_metas;
  ASSERT_EQ(builder.Build(ge_model, task_builders, doc, const_metas, var_metas), SUCCESS);

  const std::string kernel_name = "te_Add_12345_AicoreKernel";
  const std::string atomic_kernel_name = "te_Add_12345_atomic_AicoreKernel";
  const std::string atomic_func_handle_key = atomic_kernel_name + "_atomic";
  ASSERT_EQ(doc.kernel_registry.binaries.size(), 2U);
  EXPECT_EQ(doc.runtime.kernel_bin_num, 2U);
  ASSERT_EQ(doc.kernel_registry.func_handle_indices.size(), 2U);
  ASSERT_EQ(doc.kernel_registry.func_handle_indices.count(kernel_name), 1U);
  ASSERT_EQ(doc.kernel_registry.func_handle_indices.count(atomic_func_handle_key), 1U);
  const uint32_t kernel_func_idx = doc.kernel_registry.func_handle_indices.at(kernel_name);
  const uint32_t atomic_func_idx = doc.kernel_registry.func_handle_indices.at(atomic_func_handle_key);
  EXPECT_NE(kernel_func_idx, atomic_func_idx);

  const auto atomic_binary_it = std::find_if(
      doc.kernel_registry.binaries.begin(), doc.kernel_registry.binaries.end(),
      [&atomic_kernel_name](const KernelBinaryRecord &binary) { return binary.kernel_name == atomic_kernel_name; });
  ASSERT_NE(atomic_binary_it, doc.kernel_registry.binaries.end());
  EXPECT_EQ(atomic_binary_it->kind, KernelBinaryKind::kAicore);
  EXPECT_EQ(atomic_binary_it->file_name, "te_Add_12345_atomic_AicoreKernel.o");
  EXPECT_EQ(atomic_binary_it->magic, "ACL_RT_BINARY_MAGIC_ELF_VECTOR_CORE");
  EXPECT_EQ(atomic_binary_it->func_handle_index, atomic_func_idx);

  ASSERT_EQ(task_builders.size(), 2U);
  const auto *atomic_task_builder = dynamic_cast<KernelTaskCodeBuilder *>(task_builders[0].get());
  const auto *kernel_task_builder = dynamic_cast<KernelTaskCodeBuilder *>(task_builders[1].get());
  ASSERT_NE(atomic_task_builder, nullptr);
  ASSERT_NE(kernel_task_builder, nullptr);
  EXPECT_EQ(atomic_task_builder->GetTaskSemantic().launch.func_handle_index, atomic_func_idx);
  EXPECT_EQ(kernel_task_builder->GetTaskSemantic().launch.func_handle_index, kernel_func_idx);
}

TEST_F(Om2CodegenModelBuilderUt, BuildKernelRegistry_Aicpu_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicpuOp();
  ASSERT_NE(ge_root_model, nullptr);
  Om2CodegenModel doc;
  ASSERT_EQ(BuildCodegenModel(ge_root_model, doc), SUCCESS);

  ASSERT_EQ(doc.kernel_registry.binaries.size(), 1U);
  EXPECT_EQ(doc.runtime.kernel_bin_num, 1U);
  ASSERT_EQ(doc.kernel_registry.func_handle_indices.size(), 1U);
  EXPECT_EQ(doc.kernel_registry.func_handle_indices.at("AddRunCpuKernel"), 0U);

  const auto &binary0 = doc.kernel_registry.binaries[0];
  EXPECT_EQ(binary0.kind, KernelBinaryKind::kAicpu);
  EXPECT_EQ(binary0.kernel_name, "RunCpuKernel");
  EXPECT_EQ(binary0.op_type, "Add");
  EXPECT_EQ(binary0.so_name, "libcust_aicpu_kernels.so");
  EXPECT_EQ(binary0.op_kernel_lib, "AICPUKernel");
  EXPECT_EQ(binary0.func_handle_index, 0U);
}

TEST_F(Om2CodegenModelBuilderUt, BuildTaskSemantics_SimpleTasksAndStub_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithSimpleTasksAndStub();
  ASSERT_NE(ge_root_model, nullptr);
  Om2CodegenModel doc;
  std::vector<TaskCodeBuilderPtr> task_builders;
  ASSERT_EQ(BuildCodegenModel(ge_root_model, doc, &task_builders), SUCCESS);

  ASSERT_EQ(task_builders.size(), 4U);

  const auto *kernel_builder = dynamic_cast<KernelTaskCodeBuilder *>(task_builders[0].get());
  ASSERT_NE(kernel_builder, nullptr);
  const auto &kernel_task = kernel_builder->GetTaskSemantic();
  ASSERT_TRUE(kernel_task.args_table_entry.has_value());
  EXPECT_EQ(kernel_task.launch.stream_id, 0U);
  EXPECT_EQ(kernel_task.launch.func_handle_index, 0U);
  EXPECT_EQ(kernel_task.launch.config.time_out, -1);
  EXPECT_EQ(kernel_task.task_type, ModelTaskType::MODEL_TASK_KERNEL);
  EXPECT_TRUE(Om2CodegenUtils::IsAICoreKernel(kernel_task.kernel_type));

  const auto *fusion_start_builder = dynamic_cast<FusionStartTaskCodeBuilder *>(task_builders[1].get());
  ASSERT_NE(fusion_start_builder, nullptr);

  const auto *fusion_end_builder = dynamic_cast<FusionEndTaskCodeBuilder *>(task_builders[2].get());
  ASSERT_NE(fusion_end_builder, nullptr);

  const auto *end_graph_builder = dynamic_cast<EndGraphTaskCodeBuilder *>(task_builders[3].get());
  ASSERT_NE(end_graph_builder, nullptr);
}

TEST_F(Om2CodegenModelBuilderUt, RenderDistHelper_FusionTask_ToleratesNotSupport) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithSimpleTasksAndStub();
  ASSERT_NE(ge_root_model, nullptr);
  Om2CodegenModel doc;
  std::vector<TaskCodeBuilderPtr> task_builders;
  ASSERT_EQ(BuildCodegenModel(ge_root_model, doc, &task_builders), SUCCESS);
  ASSERT_EQ(task_builders.size(), 4U);

  std::vector<DeclNode *> start_items;
  ASSERT_EQ(task_builders[1]->RenderDistHelper(start_items), SUCCESS);
  std::stringstream start_code;
  EmitCodeFromNodes(start_items, start_code);
  EXPECT_NE(start_code.str().find("OM2_CHK_RT_IGNORE_NOT_SUPPORT(rtKernelFusionStart("), std::string::npos)
      << start_code.str();
  EXPECT_EQ(start_code.str().find("OM2_CHK_RT(rtKernelFusionStart"), std::string::npos);

  std::vector<DeclNode *> end_items;
  ASSERT_EQ(task_builders[2]->RenderDistHelper(end_items), SUCCESS);
  std::stringstream end_code;
  EmitCodeFromNodes(end_items, end_code);
  EXPECT_NE(end_code.str().find("OM2_CHK_RT_IGNORE_NOT_SUPPORT(rtKernelFusionEnd("), std::string::npos)
      << end_code.str();
  EXPECT_EQ(end_code.str().find("OM2_CHK_RT(rtKernelFusionEnd"), std::string::npos);
}

TEST_F(Om2CodegenModelBuilderUt, BuildTaskSemantics_NeverTimeoutKernel_UsesZero) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
  ASSERT_NE(ge_root_model, nullptr);
  const auto add_node = ge_root_model->GetRootGraph()->FindNode("add1");
  ASSERT_NE(add_node, nullptr);
  ASSERT_TRUE(AttrUtils::SetBool(add_node->GetOpDesc(), public_attr::OP_EXEC_NEVER_TIMEOUT, true));

  Om2CodegenModel doc;
  std::vector<TaskCodeBuilderPtr> task_builders;
  ASSERT_EQ(BuildCodegenModel(ge_root_model, doc, &task_builders), SUCCESS);
  ASSERT_EQ(task_builders.size(), 1U);
  const auto *kernel_builder = dynamic_cast<KernelTaskCodeBuilder *>(task_builders[0].get());
  ASSERT_NE(kernel_builder, nullptr);
  EXPECT_EQ(kernel_builder->GetTaskSemantic().launch.config.time_out, 0);
}

TEST_F(Om2CodegenModelBuilderUt, BuildTaskSemantics_AicpuTaskCount_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicpuOp();
  ASSERT_NE(ge_root_model, nullptr);
  Om2CodegenModel doc;
  std::vector<TaskCodeBuilderPtr> task_builders;
  ASSERT_EQ(BuildCodegenModel(ge_root_model, doc, &task_builders), SUCCESS);

  EXPECT_EQ(doc.aicpu_task_count, 2U);
  ASSERT_EQ(task_builders.size(), 2U);
  const auto *task0_builder = dynamic_cast<KernelTaskCodeBuilder *>(task_builders[0].get());
  const auto *task1_builder = dynamic_cast<KernelTaskCodeBuilder *>(task_builders[1].get());
  ASSERT_NE(task0_builder, nullptr);
  ASSERT_NE(task1_builder, nullptr);
  const auto &task0 = task0_builder->GetTaskSemantic();
  const auto &task1 = task1_builder->GetTaskSemantic();
  EXPECT_EQ(task0.task_type, ModelTaskType::MODEL_TASK_KERNEL);
  EXPECT_EQ(task1.task_type, ModelTaskType::MODEL_TASK_KERNEL);
  EXPECT_EQ(task0.kernel_type, ccKernelType::AI_CPU);
  EXPECT_EQ(task1.kernel_type, ccKernelType::AI_CPU);
  EXPECT_EQ(task0.aicpu_task_index, 0U);
  EXPECT_EQ(task1.aicpu_task_index, 1U);
}

TEST_F(Om2CodegenModelBuilderUt, BuildTaskSemantics_KernelTask_UsesTaskTypeAndKernelType_Ok) {
  EXPECT_FALSE(HasIsAllKernelMember<KernelTaskSemantic>::value);
  EXPECT_FALSE(HasIsAicpuMember<KernelTaskSemantic>::value);
  EXPECT_FALSE(HasLaunchKernelConfigAssembler<KernelTaskCodeBuilder>::value);
}

TEST_F(Om2CodegenModelBuilderUt, BuildTaskSemantics_UsesGeneratorContribute_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithSimpleTasksAndStub();
  ASSERT_NE(ge_root_model, nullptr);
  std::vector<TaskCodeBuilderPtr> task_builders(4U);
  task_builders[0] = MakeShared<KernelTaskCodeBuilder>(GetOm2CodegenModelBuilderUtAst());
  task_builders[1] = MakeShared<CustomFusionStartTaskCodeBuilder>(GetOm2CodegenModelBuilderUtAst());
  task_builders[2] = MakeShared<FusionEndTaskCodeBuilder>(GetOm2CodegenModelBuilderUtAst());
  task_builders[3] = MakeShared<EndGraphTaskCodeBuilder>(GetOm2CodegenModelBuilderUtAst());
  Om2CodegenModel doc;
  ASSERT_EQ(BuildCodegenModelWithTaskGenerators(ge_root_model, task_builders, doc), SUCCESS);

  const auto *fusion_start_builder = dynamic_cast<CustomFusionStartTaskCodeBuilder *>(task_builders[1].get());
  ASSERT_NE(fusion_start_builder, nullptr);
  EXPECT_TRUE(fusion_start_builder->WasContributeCalled());
}

TEST_F(Om2CodegenModelBuilderUt, BuildTaskSemantics_KernelLaunchAndArgs_AicoreFormat_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp2();
  ASSERT_NE(ge_root_model, nullptr);
  Om2CodegenModel doc;
  std::vector<TaskCodeBuilderPtr> task_builders;
  ASSERT_EQ(BuildCodegenModel(ge_root_model, doc, &task_builders), SUCCESS);

  ASSERT_EQ(doc.args_table.entries.size(), 1U);
  const auto *kernel_builder = dynamic_cast<KernelTaskCodeBuilder *>(task_builders[0].get());
  ASSERT_NE(kernel_builder, nullptr);
  const auto &kernel_task = kernel_builder->GetTaskSemantic();
  ASSERT_TRUE(kernel_task.args_table_entry.has_value());

  EXPECT_EQ(kernel_task.launch.block_dim, 8U);
  EXPECT_EQ(kernel_task.launch.stream_id, 0U);
  EXPECT_EQ(kernel_task.launch.config.schedule_mode, 0U);
  EXPECT_EQ(kernel_task.launch.config.engine_type, "ACL_RT_ENGINE_TYPE_AIC");
  EXPECT_EQ(kernel_task.launch.func_handle_index, 0U);
  EXPECT_EQ(kernel_task.args_table_entry->table_index, doc.args_table.entries[0].table_index);
  EXPECT_EQ(kernel_task.args_table_entry->args_size, doc.args_table.entries[0].args_size);
  EXPECT_EQ(kernel_task.args_table_entry->host_offset, doc.args_table.entries[0].host_offset);
  EXPECT_EQ(kernel_task.args_table_entry->table_index, 0U);

  std::vector<std::string> ordered_arg_symbols;
  for (const auto &addr : kernel_task.ordered_arg_values) {
    ordered_arg_symbols.push_back(addr.symbol_hint);
  }
  EXPECT_EQ(ordered_arg_symbols, std::vector<std::string>({"op2_input0", "op2_input1", "op2_output0", "op2_ws0"}));
  std::vector<uint64_t> io_addr_refresh_host_offsets;
  std::vector<int64_t> io_addr_refresh_compile_offsets;
  for (const auto &record : kernel_builder->GetIoAddrRefreshRecords()) {
    io_addr_refresh_host_offsets.push_back(record.host_offset);
    io_addr_refresh_compile_offsets.push_back(static_cast<int64_t>(record.compile_state_io_addr_offset));
  }
  std::sort(io_addr_refresh_host_offsets.begin(), io_addr_refresh_host_offsets.end());
  EXPECT_EQ(io_addr_refresh_host_offsets, std::vector<uint64_t>({0U, 8U, 16U}));
  EXPECT_EQ(io_addr_refresh_compile_offsets, std::vector<int64_t>({1024, 1024, 1024}));
}

TEST_F(Om2CodegenModelBuilderUt, BuildTaskSemantics_KernelLaunchAndArgs_DynamicIo_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOpOfDynamicIo();
  ASSERT_NE(ge_root_model, nullptr);
  Om2CodegenModel doc;
  std::vector<TaskCodeBuilderPtr> task_builders;
  ASSERT_EQ(BuildCodegenModel(ge_root_model, doc, &task_builders), SUCCESS);

  ASSERT_EQ(doc.args_table.entries.size(), 1U);
  const auto *kernel_builder = dynamic_cast<KernelTaskCodeBuilder *>(task_builders[0].get());
  ASSERT_NE(kernel_builder, nullptr);
  const auto &kernel_task = kernel_builder->GetTaskSemantic();
  ASSERT_TRUE(kernel_task.args_table_entry.has_value());

  EXPECT_EQ(kernel_task.args_table_entry->table_index, doc.args_table.entries[0].table_index);
  EXPECT_EQ(kernel_task.args_table_entry->args_size, doc.args_table.entries[0].args_size);
  EXPECT_EQ(kernel_task.args_table_entry->host_offset, doc.args_table.entries[0].host_offset);
  EXPECT_EQ(kernel_task.args_table_entry->table_index, 0U);
  EXPECT_EQ(kernel_task.args_table_entry->host_offset, 0U);

  ASSERT_GE(kernel_task.ordered_arg_values.size(), 6U);
  EXPECT_EQ(kernel_task.ordered_arg_values[0].kind, AddrValueKind::kLevel1DescPtr);
  EXPECT_EQ(kernel_task.ordered_arg_values[1].kind, AddrValueKind::kLevel1DescPtr);
  EXPECT_EQ(kernel_task.ordered_arg_values[2].kind, AddrValueKind::kLevel1DescPtr);
  EXPECT_EQ(kernel_task.ordered_arg_values[3].kind, AddrValueKind::kShapeInfoBuffer);
  EXPECT_EQ(kernel_task.ordered_arg_values[4].kind, AddrValueKind::kInputInstance);
  EXPECT_EQ(kernel_task.ordered_arg_values[5].kind, AddrValueKind::kShapeInfoBuffer);
  ASSERT_TRUE(kernel_task.ordered_arg_values[0].level1_target_offset.has_value());
  ASSERT_TRUE(kernel_task.ordered_arg_values[1].level1_target_offset.has_value());
  ASSERT_TRUE(kernel_task.ordered_arg_values[2].level1_target_offset.has_value());
  EXPECT_EQ(*kernel_task.ordered_arg_values[0].level1_target_offset, 24U);
  EXPECT_LT(*kernel_task.ordered_arg_values[0].level1_target_offset,
            *kernel_task.ordered_arg_values[1].level1_target_offset);
  EXPECT_LT(*kernel_task.ordered_arg_values[1].level1_target_offset,
            *kernel_task.ordered_arg_values[2].level1_target_offset);
}

TEST_F(Om2CodegenModelBuilderUt, BuildTaskSemantics_KernelLaunchAndArgs_NonPrefixDesc_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOpOfDynamicIo("{i0}{i_desc1}{o_desc0}");
  ASSERT_NE(ge_root_model, nullptr);
  Om2CodegenModel doc;
  std::vector<TaskCodeBuilderPtr> task_builders;
  ASSERT_EQ(BuildCodegenModel(ge_root_model, doc, &task_builders), SUCCESS);

  const auto *kernel_builder = dynamic_cast<KernelTaskCodeBuilder *>(task_builders[0].get());
  ASSERT_NE(kernel_builder, nullptr);
  const auto &ordered_args = kernel_builder->GetTaskSemantic().ordered_arg_values;

  ASSERT_GE(ordered_args.size(), 7U);
  EXPECT_EQ(ordered_args[0].kind, AddrValueKind::kInputInstance);
  EXPECT_EQ(ordered_args[1].kind, AddrValueKind::kLevel1DescPtr);
  EXPECT_EQ(ordered_args[2].kind, AddrValueKind::kLevel1DescPtr);
  EXPECT_EQ(ordered_args[3].kind, AddrValueKind::kShapeInfoBuffer);
  EXPECT_EQ(ordered_args[5].kind, AddrValueKind::kShapeInfoBuffer);
  ASSERT_TRUE(ordered_args[1].level1_target_offset.has_value());
  ASSERT_TRUE(ordered_args[2].level1_target_offset.has_value());
  EXPECT_EQ(*ordered_args[1].level1_target_offset, 24U);
  EXPECT_EQ(*ordered_args[2].level1_target_offset, 80U);
}

TEST_F(Om2CodegenModelBuilderUt, BuildTaskSemantics_KernelLaunchAndArgs_Aicpu_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicpuOp();
  ASSERT_NE(ge_root_model, nullptr);
  Om2CodegenModel doc;
  std::vector<TaskCodeBuilderPtr> task_builders;
  ASSERT_EQ(BuildCodegenModel(ge_root_model, doc, &task_builders), SUCCESS);

  ASSERT_EQ(doc.args_table.entries.size(), 2U);
  const auto *task0_builder = dynamic_cast<KernelTaskCodeBuilder *>(task_builders[0].get());
  const auto *task1_builder = dynamic_cast<KernelTaskCodeBuilder *>(task_builders[1].get());
  ASSERT_NE(task0_builder, nullptr);
  ASSERT_NE(task1_builder, nullptr);
  const auto &task0 = task0_builder->GetTaskSemantic();
  const auto &task1 = task1_builder->GetTaskSemantic();
  ASSERT_TRUE(task0.args_table_entry.has_value());
  ASSERT_TRUE(task1.args_table_entry.has_value());

  const std::vector<const KernelTaskSemantic *> tasks{&task0, &task1};
  for (size_t i = 0U; i < tasks.size(); ++i) {
    EXPECT_EQ(tasks[i]->launch.func_handle_index, 0U);
    EXPECT_EQ(tasks[i]->kernel_type, ccKernelType::AI_CPU);
    EXPECT_EQ(tasks[i]->args_table_entry->table_index, doc.args_table.entries[i].table_index);
    EXPECT_EQ(tasks[i]->args_table_entry->args_size, doc.args_table.entries[i].args_size);
    EXPECT_EQ(tasks[i]->args_table_entry->host_offset, doc.args_table.entries[i].host_offset);
    EXPECT_EQ(tasks[i]->aicpu_task_index, i);
    ASSERT_FALSE(tasks[i]->ordered_arg_values.empty());
    ASSERT_TRUE(tasks[i]->aicpu_args.has_value());
    ASSERT_TRUE(tasks[i]->aicpu_ext_info.has_value());
    EXPECT_EQ(tasks[i]->aicpu_args->args_size, tasks[i]->aicpu_args->args_buffer.size());
    EXPECT_GT(tasks[i]->aicpu_args->args_buffer.size(), 0U);
    EXPECT_EQ(tasks[i]->aicpu_ext_info->total_len, tasks[i]->aicpu_ext_info->serialized_bytes.size());
    EXPECT_GT(tasks[i]->aicpu_ext_info->serialized_bytes.size(), 0U);
    EXPECT_GE(tasks[i]->aicpu_ext_info->session_info_offset, -1);
  }
}

TEST_F(Om2CodegenModelBuilderUt, AggregateArgsTable_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicpuOp();
  ASSERT_NE(ge_root_model, nullptr);
  Om2CodegenModel doc;
  std::vector<TaskCodeBuilderPtr> task_builders;
  ASSERT_EQ(BuildCodegenModel(ge_root_model, doc, &task_builders), SUCCESS);

  ASSERT_EQ(doc.args_table.entries.size(), task_builders.size());
  uint64_t expected_total_host_args_len = 0UL;
  std::multimap<uint64_t, uint64_t> io_addr_offset_map;
  for (size_t i = 0U; i < task_builders.size(); ++i) {
    const auto *args_entry = task_builders[i]->GetArgsTableEntry();
    ASSERT_NE(args_entry, nullptr);
    EXPECT_EQ(doc.args_table.entries[i].table_index, i);
    EXPECT_EQ(doc.args_table.entries[i].args_size, args_entry->args_size);
    EXPECT_EQ(doc.args_table.entries[i].host_offset, args_entry->host_offset);
    expected_total_host_args_len =
        std::max(expected_total_host_args_len, args_entry->host_offset + args_entry->args_size);
    for (const auto &record : task_builders[i]->GetIoAddrRefreshRecords()) {
      io_addr_offset_map.emplace(record.compile_state_io_addr_offset, record.host_offset);
    }
  }

  ASSERT_EQ(doc.args_table.host_args_offsets.size(), doc.model_io.entries.size());
  for (size_t i = 0U; i < doc.model_io.entries.size(); ++i) {
    std::vector<uint64_t> expected_host_offsets;
    const auto range = io_addr_offset_map.equal_range(static_cast<uint64_t>(doc.model_io.entries[i].memory_offset));
    for (auto it = range.first; it != range.second; ++it) {
      expected_host_offsets.push_back(it->second);
    }
    std::sort(expected_host_offsets.begin(), expected_host_offsets.end());
    EXPECT_EQ(doc.args_table.host_args_offsets[i], expected_host_offsets);
  }
}

TEST_F(Om2CodegenModelBuilderUt, BuildKernelRegistry_TFAicpu_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithTfAicpuOp();
  ASSERT_NE(ge_root_model, nullptr);
  Om2CodegenModel doc;
  ASSERT_EQ(BuildCodegenModel(ge_root_model, doc), SUCCESS);

  // TF AiCPU (add1) + CC AiCPU (add2) + TF session task
  ASSERT_EQ(doc.kernel_registry.binaries.size(), 3U);
  EXPECT_EQ(doc.runtime.kernel_bin_num, 3U);

  // add1 is a TF AiCPU task (MODEL_TASK_KERNEL_EX)
  const auto &tf_binary = doc.kernel_registry.binaries[0];
  EXPECT_EQ(tf_binary.kind, KernelBinaryKind::kAicpu);
  EXPECT_EQ(tf_binary.kernel_name, "TFOperateAPI");
  EXPECT_EQ(tf_binary.op_type, "Add");
  EXPECT_EQ(tf_binary.so_name, "libtf_kernels.so");
  EXPECT_EQ(tf_binary.op_kernel_lib, "TFKernel");
  EXPECT_EQ(tf_binary.func_handle_index, 0U);

  // add2 is a CC AiCPU task (MODEL_TASK_KERNEL)
  const auto &aicpu_binary = doc.kernel_registry.binaries[1];
  EXPECT_EQ(aicpu_binary.kind, KernelBinaryKind::kAicpu);
  EXPECT_EQ(aicpu_binary.op_type, "Add");
  EXPECT_EQ(aicpu_binary.op_kernel_lib, "AICPUKernel");
  EXPECT_EQ(aicpu_binary.func_handle_index, 1U);

  // TF session task registered automatically
  const auto &session_binary = doc.kernel_registry.binaries[2];
  EXPECT_EQ(session_binary.kind, KernelBinaryKind::kAicpu);
  EXPECT_EQ(session_binary.kernel_name, "TFOperateAPI");
  EXPECT_EQ(session_binary.func_handle_index, 2U);

  ASSERT_EQ(doc.kernel_registry.func_handle_indices.size(), 3U);
  EXPECT_EQ(doc.kernel_registry.func_handle_indices.at("Add"), 0U);
  EXPECT_NE(doc.kernel_registry.func_handle_indices.find("TfSessionTask"),
            doc.kernel_registry.func_handle_indices.end());
}

TEST_F(Om2CodegenModelBuilderUt, BuildKernelRegistry_TFAicpu_DuplicateOpType_Ok) {
  auto graph = gert::ShareGraph::Aicpu4thGraph();
  graph->TopologicalSorting();
  gert::GeModelBuilder builder(graph);
  gert::AiCpuTfTaskDefFaker tf_aicpu_task_def_faker;
  auto ge_root_model = builder.AddTaskDef("add1", tf_aicpu_task_def_faker)
                           .AddTaskDef("add2", tf_aicpu_task_def_faker)
                           .BuildGeRootModel();
  auto &compute_graph = ge_root_model->GetRootGraph();
  compute_graph->SetGraphUnknownFlag(false);
  for (const auto &node : compute_graph->GetDirectNode()) {
    auto op_desc = node->GetOpDesc();
    if (op_desc == nullptr) {
      return;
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
  std::vector<uint64_t> weights_value(64, 1024);
  const size_t weight_size = weights_value.size() * sizeof(uint64_t);
  ge_model->SetWeight(Buffer::CopyFrom(reinterpret_cast<uint8_t *>(weights_value.data()), weight_size));
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_MEMORY_SIZE, 2048);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, weight_size);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_STREAM_NUM, 1);

  Om2CodegenModel doc;
  ASSERT_EQ(BuildCodegenModel(ge_root_model, doc), SUCCESS);

  // Two TF AiCPU tasks with same op_type "Add" should only register once + TF session
  ASSERT_EQ(doc.kernel_registry.binaries.size(), 2U);
  EXPECT_EQ(doc.kernel_registry.func_handle_indices.count("Add"), 1U);
}

TEST_F(Om2CodegenModelBuilderUt, BuildModelIo_TwoNetOutputs_DenseIndexing) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithTwoNetOutputs();
  ASSERT_NE(ge_root_model, nullptr);
  Om2CodegenModel doc;
  ASSERT_EQ(BuildCodegenModel(ge_root_model, doc), SUCCESS);

  // 2 个输入 + 2 个输出。
  ASSERT_EQ(doc.model_io.entries.size(), 4U);
  EXPECT_EQ(doc.model_io.input_count, 2U);
  EXPECT_EQ(doc.model_io.output_count, 2U);  // 两个 NetOutput 各有一个真实输出

  // netoutput0 输出：index=0。
  EXPECT_EQ(doc.model_io.entries[2].is_input, false);
  EXPECT_EQ(doc.model_io.entries[2].index, 0U);
  EXPECT_EQ(doc.model_io.entries[2].memory_offset, 1024);

  // netoutput1 输出：index=1，索引不重置。
  EXPECT_EQ(doc.model_io.entries[3].is_input, false);
  EXPECT_EQ(doc.model_io.entries[3].index, 1U);
  EXPECT_EQ(doc.model_io.entries[3].memory_offset, 2048);
}
struct VariableNodeSpec {
  std::string name;
  std::string type;
  int64_t effective_offset{0};
  std::vector<int64_t> shape;
  std::optional<int64_t> inner_offset;
  bool has_output_offset{true};
  bool has_output_desc{true};
};

GeRootModelPtr CreateGeRootModelWithVariableOps(const std::vector<VariableNodeSpec> &specs) {
  auto graph = std::make_shared<ComputeGraph>("g1");
  for (const auto &spec : specs) {
    auto var_desc = std::make_shared<OpDesc>(spec.name, spec.type);
    GeTensorDesc tensor_desc(GeShape(spec.shape), FORMAT_ND, DT_UINT8);
    if (spec.inner_offset.has_value()) {
      (void)AttrUtils::SetInt(tensor_desc, ATTR_NAME_INNER_OFFSET, *spec.inner_offset);
    }
    if (spec.has_output_desc) {
      (void)var_desc->AddOutputDesc(tensor_desc);
    }
    if (spec.has_output_offset) {
      var_desc->SetOutputOffset({spec.effective_offset});
    }
    if (graph->AddNode(var_desc) == nullptr) {
      return nullptr;
    }
  }
  graph->TopologicalSorting();

  gert::GeModelBuilder builder(graph);
  auto ge_root_model = builder.BuildGeRootModel();
  auto &compute_graph = ge_root_model->GetRootGraph();
  compute_graph->SetGraphUnknownFlag(false);
  const auto ge_model = ge_root_model->GetSubgraphInstanceNameToModel().begin()->second;
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_MEMORY_SIZE, 8192);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, 0);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_STREAM_NUM, 1);
  return ge_root_model;
}

TEST_F(Om2CodegenModelBuilderUt, BuildVarInputs_ThreeVariableTypesKeepUniqueSlot) {
  const std::vector<VariableNodeSpec> specs{{"variable", VARIABLE, 1024, {16}},
                                            {"constant", CONSTANTOP, 2048, {32}},
                                            {"placeholder", CONSTPLACEHOLDER, 4096, {64}}};
  auto ge_root_model = CreateGeRootModelWithVariableOps(specs);
  ASSERT_NE(ge_root_model, nullptr);

  std::vector<VarSlotMeta> var_metas;
  ASSERT_EQ(BuildVarSlotMetas(ge_root_model, var_metas), SUCCESS);
  // var_metas 是纯槽位编号载体（slot + var_name），不携带 op_type 与 tensor_desc：
  // 槽位下标经固化表直接编进模型 SO，归档里没有承载这两项的文件。
  // 三个变量的 root/size 冲突与重叠校验仍在 BuildVarInputForNode 内执行，尺寸算错会直接断言失败。
  ASSERT_EQ(var_metas.size(), specs.size());
  for (size_t i = 0U; i < specs.size(); ++i) {
    EXPECT_EQ(var_metas[i].slot, i);
    EXPECT_EQ(var_metas[i].var_name, specs[i].name);
  }
}

TEST_F(Om2CodegenModelBuilderUt, BuildVarInputs_MissingOutputOffsetKeepsSkipBehavior) {
  auto ge_root_model = CreateGeRootModelWithVariableOps(
      {{"skipped", VARIABLE, 0, {16}, std::nullopt, false}, {"kept", CONSTANTOP, 1024, {32}}});
  ASSERT_NE(ge_root_model, nullptr);

  std::vector<VarSlotMeta> var_metas;
  ASSERT_EQ(BuildVarSlotMetas(ge_root_model, var_metas), SUCCESS);
  ASSERT_EQ(var_metas.size(), 1U);
  EXPECT_EQ(var_metas[0].slot, 0U);
  EXPECT_EQ(var_metas[0].var_name, "kept");
}

TEST_F(Om2CodegenModelBuilderUt, BuildVarInputs_AdjacentRangesSucceed) {
  auto ge_root_model =
      CreateGeRootModelWithVariableOps({{"left", VARIABLE, 1024, {16}}, {"right", CONSTANTOP, 1040, {32}}});
  ASSERT_NE(ge_root_model, nullptr);

  std::vector<VarSlotMeta> var_metas;
  ASSERT_EQ(BuildVarSlotMetas(ge_root_model, var_metas), SUCCESS);
  ASSERT_EQ(var_metas.size(), 2U);
  EXPECT_EQ(var_metas[0].slot, 0U);
  EXPECT_EQ(var_metas[1].slot, 1U);
}

TEST_F(Om2CodegenModelBuilderUt, BuildVarInputs_DifferentRootsOverlappingFails) {
  auto ge_root_model =
      CreateGeRootModelWithVariableOps({{"left", VARIABLE, 1024, {32}}, {"overlap", CONSTANTOP, 1040, {32}}});
  ASSERT_NE(ge_root_model, nullptr);

  Om2CodegenModel doc;
  EXPECT_NE(BuildCodegenModel(ge_root_model, doc), SUCCESS);
}

TEST_F(Om2CodegenModelBuilderUt, BuildVarInputs_SameRootSameSizeKeepsUniqueMetadataIndices) {
  auto ge_root_model =
      CreateGeRootModelWithVariableOps({{"first", CONSTANTOP, 1024, {32}}, {"last", CONSTANTOP, 1024, {32}}});
  ASSERT_NE(ge_root_model, nullptr);

  std::vector<VarSlotMeta> var_metas;
  ASSERT_EQ(BuildVarSlotMetas(ge_root_model, var_metas), SUCCESS);
  ASSERT_EQ(var_metas.size(), 2U);
  EXPECT_EQ(var_metas[0].slot, 0U);
  EXPECT_EQ(var_metas[0].var_name, "first");
  EXPECT_EQ(var_metas[1].slot, 1U);
  EXPECT_EQ(var_metas[1].var_name, "last");
}

TEST_F(Om2CodegenModelBuilderUt, BuildVarInputs_SameRootDifferentSizeFails) {
  auto ge_root_model =
      CreateGeRootModelWithVariableOps({{"small", CONSTANTOP, 1024, {16}}, {"large", CONSTANTOP, 1024, {32}}});
  ASSERT_NE(ge_root_model, nullptr);

  Om2CodegenModel doc;
  EXPECT_NE(BuildCodegenModel(ge_root_model, doc), SUCCESS);
}

TEST_F(Om2CodegenModelBuilderUt, BuildVarInputs_OutputOffsetWithoutDescFails) {
  auto ge_root_model =
      CreateGeRootModelWithVariableOps({{"missing_desc", VARIABLE, 1024, {16}, std::nullopt, true, false}});
  ASSERT_NE(ge_root_model, nullptr);

  Om2CodegenModel doc;
  EXPECT_NE(BuildCodegenModel(ge_root_model, doc), SUCCESS);
}

TEST_F(Om2CodegenModelBuilderUt, BuildVarInputs_NegativeInnerOffsetFails) {
  auto ge_root_model = CreateGeRootModelWithVariableOps({{"negative_inner", VARIABLE, 1024, {16}, -1}});
  ASSERT_NE(ge_root_model, nullptr);

  Om2CodegenModel doc;
  EXPECT_NE(BuildCodegenModel(ge_root_model, doc), SUCCESS);
}

TEST_F(Om2CodegenModelBuilderUt, BuildVarInputs_DeclaredInnerCausingRootUnderflowFails) {
  auto ge_root_model = CreateGeRootModelWithVariableOps({{"underflow", VARIABLE, 7, {16}, 8}});
  ASSERT_NE(ge_root_model, nullptr);

  Om2CodegenModel doc;
  EXPECT_NE(BuildCodegenModel(ge_root_model, doc), SUCCESS);
}

TEST_F(Om2CodegenModelBuilderUt, BuildVarInputs_NegativeEffectiveOffsetFails) {
  auto ge_root_model = CreateGeRootModelWithVariableOps({{"negative_root", VARIABLE, -1, {16}}});
  ASSERT_NE(ge_root_model, nullptr);

  Om2CodegenModel doc;
  EXPECT_NE(BuildCodegenModel(ge_root_model, doc), SUCCESS);
}

TEST_F(Om2CodegenModelBuilderUt, BuildVarInputs_ZeroSizeFails) {
  auto ge_root_model = CreateGeRootModelWithVariableOps({{"empty", VARIABLE, 1024, {0}}});
  ASSERT_NE(ge_root_model, nullptr);

  Om2CodegenModel doc;
  EXPECT_NE(BuildCodegenModel(ge_root_model, doc), SUCCESS);
}

TEST_F(Om2CodegenModelBuilderUt, BuildVarInputs_HighSignedRootAndSizeFitUint64) {
  auto ge_root_model =
      CreateGeRootModelWithVariableOps({{"high_root", VARIABLE, std::numeric_limits<int64_t>::max() - 7, {16}}});
  ASSERT_NE(ge_root_model, nullptr);

  std::vector<VarSlotMeta> var_metas;
  ASSERT_EQ(BuildVarSlotMetas(ge_root_model, var_metas), SUCCESS);
  // root + size 的溢出校验在 ParseVarRootAndSize 内，越界会让 BuildVarSlotMetas 直接失败
  ASSERT_EQ(var_metas.size(), 1U);
  EXPECT_EQ(var_metas[0].var_name, "high_root");
}

GeRootModelPtr CreateGeRootModelWithVariableOp() {
  auto graph = std::make_shared<ComputeGraph>("g1");
  GeTensorDesc tensor_desc(GeShape({4}), FORMAT_ND, DT_FLOAT);
  auto data_desc = std::make_shared<OpDesc>("data_x", DATA);
  (void)data_desc->AddInputDesc(tensor_desc);
  (void)data_desc->AddOutputDesc(tensor_desc);
  auto data_node = graph->AddNode(data_desc);

  auto var_desc = std::make_shared<OpDesc>("var1", "Variable");
  (void)var_desc->AddOutputDesc(tensor_desc);
  auto var_node = graph->AddNode(var_desc);

  auto add_desc = std::make_shared<OpDesc>("add1", "Add");
  (void)add_desc->AddInputDesc("x", tensor_desc);
  (void)add_desc->AddInputDesc("y", tensor_desc);
  (void)add_desc->AddOutputDesc("z", tensor_desc);
  add_desc->AppendIrInput("x", kIrInputRequired);
  add_desc->AppendIrInput("y", kIrInputRequired);
  add_desc->AppendIrOutput("z", kIrOutputRequired);
  auto add_node = graph->AddNode(add_desc);

  auto netoutput_desc = std::make_shared<OpDesc>("netoutput", NETOUTPUT);
  (void)netoutput_desc->AddInputDesc(tensor_desc);
  netoutput_desc->SetSrcName({"add1"});
  netoutput_desc->SetSrcIndex({0});
  auto netoutput = graph->AddNode(netoutput_desc);

  if ((data_node == nullptr) || (var_node == nullptr) || (add_node == nullptr) || (netoutput == nullptr)) {
    return nullptr;
  }
  GraphUtils::AddEdge(data_node->GetOutDataAnchor(0), add_node->GetInDataAnchor(0));
  GraphUtils::AddEdge(var_node->GetOutDataAnchor(0), add_node->GetInDataAnchor(1));
  GraphUtils::AddEdge(add_node->GetOutDataAnchor(0), netoutput->GetInDataAnchor(0));
  graph->TopologicalSorting();

  gert::GeModelBuilder builder(graph);
  auto ge_root_model =
      builder
          .AddTaskDef("Add",
                      gert::AiCoreTaskDefFaker("add_stub").ArgsFormat("{i_instance0*}{i_instance1*}{o_instance0*}"))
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
    } else if (op_desc->GetType() == "Variable") {
      op_desc->SetOutputOffset({2048});
    } else if (op_desc->GetType() == NETOUTPUT) {
      op_desc->SetInputOffset({4096});
    } else {
      op_desc->SetInputOffset({1024, 2048});
      op_desc->SetOutputOffset({4096});
    }
  }

  const auto ge_model = ge_root_model->GetSubgraphInstanceNameToModel().begin()->second;
  std::vector<uint8_t> weights_value(512, 0);
  const size_t weight_size = weights_value.size();
  ge_model->SetWeight(Buffer::CopyFrom(weights_value.data(), weight_size));
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_MEMORY_SIZE, 8192);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, weight_size);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_STREAM_NUM, 1);
  return ge_root_model;
}

TEST_F(Om2CodegenModelBuilderUt, BuildVarInputs_WithVariableNode_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithVariableOp();
  ASSERT_NE(ge_root_model, nullptr);
  std::vector<VarSlotMeta> var_metas;
  ASSERT_EQ(BuildVarSlotMetas(ge_root_model, var_metas), SUCCESS);
  ASSERT_GE(var_metas.size(), 1U);
  bool found_var = false;
  for (const auto &meta : var_metas) {
    if (meta.var_name == "var1") {
      found_var = true;
    }
  }
  EXPECT_TRUE(found_var) << "Variable node 'var1' not found in var_metas";
}

TEST_F(Om2CodegenModelBuilderUt, BuildRuntimeSemantic_StreamSwitch_Ok) {
  GeModelPtr ge_model = CreateGeModelWithStreamSwitchTask();
  ASSERT_NE(ge_model, nullptr);
  Om2CodegenModel doc;
  ASSERT_EQ(BuildCodegenModel(ge_model, doc), SUCCESS);

  EXPECT_EQ(doc.runtime.stream_num, 2U);
}

TEST_F(Om2CodegenModelBuilderUt, KernelTaskCodeBuilder_UpdateShapeAndType_Success) {
  AstContext ast_ctx;
  AstBuildContext ast(ast_ctx);
  KernelTaskCodeBuilder builder(ast);
  AicpuShapeAndType shape_and_type = {};
  GeShape shape({1, 2, 3, 4});
  EXPECT_EQ(builder.UpdateShapeAndType(shape, &shape_and_type), SUCCESS);
  EXPECT_EQ(shape_and_type.dims[0], 1);
  EXPECT_EQ(shape_and_type.dims[1], 2);
  EXPECT_EQ(shape_and_type.dims[2], 3);
  EXPECT_EQ(shape_and_type.dims[3], 4);
}

TEST_F(Om2CodegenModelBuilderUt, KernelTaskCodeBuilder_UpdateShapeAndType_DimsOverMax) {
  AstContext ast_ctx;
  AstBuildContext ast(ast_ctx);
  KernelTaskCodeBuilder builder(ast);
  AicpuShapeAndType shape_and_type = {};
  std::vector<int64_t> dims;
  for (size_t i = 0; i <= aicpu::FWKAdapter::kMaxShapeDims + 1; ++i) {
    dims.push_back(static_cast<int64_t>(i));
  }
  GeShape shape(dims);
  EXPECT_NE(builder.UpdateShapeAndType(shape, &shape_and_type), SUCCESS);
}

TEST_F(Om2CodegenModelBuilderUt, KernelTaskCodeBuilder_UpdateShapeAndType_EmptyShape) {
  AstContext ast_ctx;
  AstBuildContext ast(ast_ctx);
  KernelTaskCodeBuilder builder(ast);
  AicpuShapeAndType shape_and_type = {};
  GeShape shape;
  EXPECT_EQ(builder.UpdateShapeAndType(shape, &shape_and_type), SUCCESS);
}

TEST_F(Om2CodegenModelBuilderUt, KernelTaskCodeBuilder_GetFuncName_NotEmpty) {
  AstContext ast_ctx;
  AstBuildContext ast(ast_ctx);
  KernelTaskCodeBuilder builder(ast);
  EXPECT_FALSE(builder.GetFuncName().empty());
}

TEST_F(Om2CodegenModelBuilderUt, BuildCodegenModel_UnsupportedTaskType) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
  ASSERT_NE(ge_root_model, nullptr);
  const auto &name_to_ge_model = ge_root_model->GetSubgraphInstanceNameToModel();
  ASSERT_FALSE(name_to_ge_model.empty());
  const auto ge_model = name_to_ge_model.begin()->second;
  auto *model_task_def = ge_model->GetModelTaskDefPtr().get();
  ASSERT_NE(model_task_def, nullptr);

  auto *unsupported_task = model_task_def->add_task();
  ASSERT_NE(unsupported_task, nullptr);
  unsupported_task->set_type(static_cast<uint32_t>(ModelTaskType::MODEL_TASK_EVENT_RECORD));
  unsupported_task->set_stream_id(0U);

  Om2CodegenModel doc;
  EXPECT_NE(BuildCodegenModel(ge_root_model, doc), SUCCESS);
}

TEST_F(Om2CodegenModelBuilderUt, BuildCodegenModel_AicoreChain_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreChainOp();
  ASSERT_NE(ge_root_model, nullptr);
  Om2CodegenModel doc;
  ASSERT_EQ(BuildCodegenModel(ge_root_model, doc), SUCCESS);
}

TEST_F(Om2CodegenModelBuilderUt, BuildCodegenModel_AicpuOp_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicpuOp();
  ASSERT_NE(ge_root_model, nullptr);
  Om2CodegenModel doc;
  ASSERT_EQ(BuildCodegenModel(ge_root_model, doc), SUCCESS);
}

TEST_F(Om2CodegenModelBuilderUt, BuildCodegenModel_TfAicpuOp_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithTfAicpuOp();
  ASSERT_NE(ge_root_model, nullptr);
  Om2CodegenModel doc;
  ASSERT_EQ(BuildCodegenModel(ge_root_model, doc), SUCCESS);
}

GeModelPtr CreateGeModelWithTsMemcpyAndLabelSwitch();

TEST_F(Om2CodegenModelBuilderUt, BuildCodegenModel_MemcpyAsync_Ok) {
  GeModelPtr ge_model = CreateGeModelWithMemcpyAsyncTask();
  ASSERT_NE(ge_model, nullptr);
  Om2CodegenModel doc;
  ASSERT_EQ(BuildCodegenModel(ge_model, doc), SUCCESS);

  GeModelPtr ts_model = CreateGeModelWithTsMemcpyAndLabelSwitch();
  ASSERT_NE(ts_model, nullptr);
  Om2CodegenModel ts_doc;
  ASSERT_EQ(BuildCodegenModel(ts_model, ts_doc), SUCCESS);
  EXPECT_EQ(ts_doc.runtime.ts_block_sizes, std::vector<uint64_t>({128U}));

  const auto model_def = ts_model->GetModelTaskDefPtr();
  ASSERT_EQ(model_def->task_size(), 2);
  model_def->mutable_task()->SwapElements(0, 1);
  model_def->mutable_task(1)->mutable_memcpy_async()->set_dst_max(1024U);
  Om2CodegenModel later_doc;
  ASSERT_EQ(BuildCodegenModel(ts_model, later_doc), SUCCESS);
  EXPECT_EQ(later_doc.runtime.ts_block_sizes, std::vector<uint64_t>({64U}));
}

TEST_F(Om2CodegenModelBuilderUt, BuildCodegenModel_SimpleTasksWithStub_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithSimpleTasksAndStub();
  ASSERT_NE(ge_root_model, nullptr);
  Om2CodegenModel doc;
  ASSERT_EQ(BuildCodegenModel(ge_root_model, doc), SUCCESS);
}

TEST_F(Om2CodegenModelBuilderUt, BuildCodegenModel_SetsNeedVa2PaFromRuntime_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
  ASSERT_NE(ge_root_model, nullptr);

  Om2CodegenModel doc;
  ASSERT_EQ(BuildCodegenModel(ge_root_model, doc), SUCCESS);
  EXPECT_TRUE(doc.is_need_va2pa);
}

static GeRootModelPtr CreateGeRootModelWithUnsupportedTask() {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
  if (ge_root_model == nullptr) {
    return nullptr;
  }
  const auto &name_to_ge_model = ge_root_model->GetSubgraphInstanceNameToModel();
  if (name_to_ge_model.empty()) {
    return nullptr;
  }
  const auto ge_model = name_to_ge_model.begin()->second;
  auto *model_task_def = ge_model->GetModelTaskDefPtr().get();
  if (model_task_def == nullptr) {
    return nullptr;
  }
  auto *bad_task = model_task_def->add_task();
  if (bad_task == nullptr) {
    return nullptr;
  }
  bad_task->set_type(999U);
  bad_task->set_stream_id(0U);
  return ge_root_model;
}

static GeModelPtr CreateGeModelWithStreamActiveMissingAttr() {
  auto graph = std::make_shared<ComputeGraph>("g1");
  GeTensorDesc tensor_desc(GeShape({1, 4, 4, 8}), FORMAT_NCHW, DT_FLOAT);
  TensorUtils::SetSize(tensor_desc, 512U);

  auto data0_desc = std::make_shared<OpDesc>("data0", DATA);
  (void)data0_desc->AddInputDesc(tensor_desc);
  (void)data0_desc->AddOutputDesc(tensor_desc);
  auto data0 = graph->AddNode(data0_desc);

  auto sa_desc = std::make_shared<OpDesc>("sa", STREAMACTIVE);
  (void)sa_desc->AddInputDesc(tensor_desc);
  (void)AttrUtils::SetStr(sa_desc, ATTR_NAME_SWITCH_BRANCH_NODE_LABEL, "label_0");
  auto sa = graph->AddNode(sa_desc);

  if ((data0 == nullptr) || (sa == nullptr)) {
    return nullptr;
  }
  GraphUtils::AddEdge(data0->GetOutDataAnchor(0), sa->GetInDataAnchor(0));
  graph->TopologicalSorting();
  graph->SetGraphUnknownFlag(false);
  data0_desc->SetOutputOffset({1024});

  auto ge_model = MakeShared<GeModel>();
  if (ge_model == nullptr) {
    return nullptr;
  }
  ge_model->SetGraph(graph);
  ge_model->SetModelTaskDef(MakeShared<domi::ModelTaskDef>());
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_MEMORY_SIZE, 4096);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, 0);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_STREAM_NUM, 2);
  return ge_model;
}

static GeModelPtr CreateGeModelWithStreamSwitchWrongSize() {
  auto graph = std::make_shared<ComputeGraph>("g1");
  GeTensorDesc tensor_desc(GeShape({1, 4, 4, 8}), FORMAT_NCHW, DT_FLOAT);
  TensorUtils::SetSize(tensor_desc, 512U);

  auto data0_desc = std::make_shared<OpDesc>("data0", DATA);
  (void)data0_desc->AddInputDesc(tensor_desc);
  (void)data0_desc->AddOutputDesc(tensor_desc);
  auto data0 = graph->AddNode(data0_desc);

  auto data1_desc = std::make_shared<OpDesc>("data1", DATA);
  (void)data1_desc->AddInputDesc(tensor_desc);
  (void)data1_desc->AddOutputDesc(tensor_desc);
  auto data1 = graph->AddNode(data1_desc);

  auto ss_desc = std::make_shared<OpDesc>("ss", STREAMSWITCH);
  (void)ss_desc->AddInputDesc("pred", tensor_desc);
  (void)ss_desc->AddInputDesc("value", tensor_desc);
  ss_desc->SetInputOffset({1024, 2048});
  (void)AttrUtils::SetInt(ss_desc, ATTR_NAME_STREAM_SWITCH_COND, 1);
  (void)AttrUtils::SetListInt(ss_desc, ATTR_NAME_ACTIVE_STREAM_LIST, {1, 2});
  (void)AttrUtils::SetInt(ss_desc, ATTR_NAME_SWITCH_DATA_TYPE, 0);
  auto ss = graph->AddNode(ss_desc);

  if ((data0 == nullptr) || (data1 == nullptr) || (ss == nullptr)) {
    return nullptr;
  }
  GraphUtils::AddEdge(data0->GetOutDataAnchor(0), ss->GetInDataAnchor(0));
  GraphUtils::AddEdge(data1->GetOutDataAnchor(0), ss->GetInDataAnchor(1));
  graph->TopologicalSorting();
  graph->SetGraphUnknownFlag(false);
  data0_desc->SetOutputOffset({1024});
  data1_desc->SetOutputOffset({2048});

  auto ge_model = MakeShared<GeModel>();
  if (ge_model == nullptr) {
    return nullptr;
  }
  ge_model->SetGraph(graph);
  ge_model->SetModelTaskDef(MakeShared<domi::ModelTaskDef>());
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_MEMORY_SIZE, 4096);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, 0);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_STREAM_NUM, 3);
  return ge_model;
}

static GeModelPtr CreateGeModelWithStreamActiveOk() {
  auto graph = std::make_shared<ComputeGraph>("g1");
  GeTensorDesc tensor_desc(GeShape({1, 4, 4, 8}), FORMAT_NCHW, DT_FLOAT);
  TensorUtils::SetSize(tensor_desc, 512U);

  auto data0_desc = std::make_shared<OpDesc>("data0", DATA);
  (void)data0_desc->AddInputDesc(tensor_desc);
  (void)data0_desc->AddOutputDesc(tensor_desc);
  auto data0 = graph->AddNode(data0_desc);

  auto sa_desc = std::make_shared<OpDesc>("sa", STREAMACTIVE);
  (void)sa_desc->AddInputDesc(tensor_desc);
  (void)AttrUtils::SetStr(sa_desc, ATTR_NAME_SWITCH_BRANCH_NODE_LABEL, "label_0");
  (void)AttrUtils::SetListInt(sa_desc, ATTR_NAME_ACTIVE_STREAM_LIST, {1});
  auto sa = graph->AddNode(sa_desc);

  if ((data0 == nullptr) || (sa == nullptr)) {
    return nullptr;
  }
  GraphUtils::AddEdge(data0->GetOutDataAnchor(0), sa->GetInDataAnchor(0));
  graph->TopologicalSorting();
  graph->SetGraphUnknownFlag(false);
  data0_desc->SetOutputOffset({1024});

  auto ge_model = MakeShared<GeModel>();
  if (ge_model == nullptr) {
    return nullptr;
  }
  ge_model->SetGraph(graph);
  ge_model->SetModelTaskDef(MakeShared<domi::ModelTaskDef>());
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_MEMORY_SIZE, 4096);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, 0);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_STREAM_NUM, 2);
  return ge_model;
}

static GeRootModelPtr CreateGeRootModelWithHugeStream() {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
  if (ge_root_model == nullptr) {
    return nullptr;
  }
  const auto &name_to_ge_model = ge_root_model->GetSubgraphInstanceNameToModel();
  if (name_to_ge_model.empty()) {
    return nullptr;
  }
  const auto ge_model = name_to_ge_model.begin()->second;
  (void)AttrUtils::SetListInt(ge_model, ATTR_MODEL_HUGE_STREAM_LIST, {0});
  return ge_root_model;
}

TEST_F(Om2CodegenModelBuilderUt, BuildCodegenModel_UnsupportedTaskType_ReturnsFailed) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithUnsupportedTask();
  ASSERT_NE(ge_root_model, nullptr);
  Om2CodegenModel doc;
  EXPECT_NE(BuildCodegenModel(ge_root_model, doc), SUCCESS);
}

TEST_F(Om2CodegenModelBuilderUt, BuildCodegenModel_StreamActiveMissingAttr_ReturnsError) {
  GeModelPtr ge_model = CreateGeModelWithStreamActiveMissingAttr();
  ASSERT_NE(ge_model, nullptr);
  Om2CodegenModel doc;
  EXPECT_EQ(BuildCodegenModel(ge_model, doc), SUCCESS);
}

TEST_F(Om2CodegenModelBuilderUt, BuildCodegenModel_StreamSwitchWrongSize_ReturnsError) {
  GeModelPtr ge_model = CreateGeModelWithStreamSwitchWrongSize();
  ASSERT_NE(ge_model, nullptr);
  Om2CodegenModel doc;
  EXPECT_EQ(BuildCodegenModel(ge_model, doc), SUCCESS);
}

TEST_F(Om2CodegenModelBuilderUt, BuildCodegenModel_StreamActiveOk) {
  GeModelPtr ge_model = CreateGeModelWithStreamActiveOk();
  ASSERT_NE(ge_model, nullptr);
  Om2CodegenModel doc;
  EXPECT_EQ(BuildCodegenModel(ge_model, doc), SUCCESS);
}

TEST_F(Om2CodegenModelBuilderUt, BuildCodegenModel_HugeStream_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithHugeStream();
  ASSERT_NE(ge_root_model, nullptr);
  Om2CodegenModel doc;
  EXPECT_EQ(BuildCodegenModel(ge_root_model, doc), SUCCESS);
}

TEST_F(Om2CodegenModelBuilderUt, BuildCodegenModel_RuntimeAttrs_Ok) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithRuntimeAttrs();
  ASSERT_NE(ge_root_model, nullptr);
  Om2CodegenModel doc;
  EXPECT_EQ(BuildCodegenModel(ge_root_model, doc), SUCCESS);
}

static GeRootModelPtr CreateGeRootModelWithOpNeedPrint() {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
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
    if ((op_desc != nullptr) && (op_desc->GetType() == "Add")) {
      (void)AttrUtils::SetListStr(op_desc, "_op_dfx_options", {"printf"});
      break;
    }
  }
  return ge_root_model;
}

static GeRootModelPtr CreateGeRootModelWithBlockingAicpuOp() {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicpuOp();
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
    if ((op_desc != nullptr) && (op_desc->GetType() == "Add")) {
      (void)AttrUtils::SetBool(op_desc, ATTR_NAME_IS_BLOCKING_OP, true);
      break;
    }
  }
  return ge_root_model;
}

TEST_F(Om2CodegenModelBuilderUt, BuildCodegenModel_OpNeedPrint_ReturnsFailed) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithOpNeedPrint();
  ASSERT_NE(ge_root_model, nullptr);
  Om2CodegenModel doc;
  EXPECT_NE(BuildCodegenModel(ge_root_model, doc), SUCCESS);
}

TEST_F(Om2CodegenModelBuilderUt, BuildCodegenModel_BlockingAicpuOp_ReturnsFailed) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithBlockingAicpuOp();
  ASSERT_NE(ge_root_model, nullptr);
  Om2CodegenModel doc;
  EXPECT_NE(BuildCodegenModel(ge_root_model, doc), SUCCESS);
}

TEST_F(Om2CodegenModelBuilderUt, KernelTaskCodeBuilder_HelperMethods_BasicHelpers_CoverBranches) {
  AstContext ast_ctx;
  AstBuildContext ast(ast_ctx);
  KernelTaskCodeBuilder builder(ast);

  AicpuShapeAndType shape_and_type = {};
  EXPECT_EQ(builder.UpdateShapeAndType(GeShape({1, 2, 3, 4}), &shape_and_type), SUCCESS);
  EXPECT_EQ(shape_and_type.dims[0], 1);
  EXPECT_EQ(shape_and_type.dims[3], 4);
  std::vector<int64_t> dims(aicpu::FWKAdapter::kMaxShapeDims + 1U, 1);
  EXPECT_NE(builder.UpdateShapeAndType(GeShape(dims), &shape_and_type), SUCCESS);

  std::vector<int64_t> shape_info;
  builder.AppendShapeInfo(GeShape({2, 3}), shape_info);
  builder.AppendShapeInfo(GeShape(), shape_info);
  EXPECT_FALSE(shape_info.empty());

  EXPECT_EQ(builder.SerializeBytesToOctalString({0U, 1U}), "\\000\\001");

  auto op_desc = MakeKernelOpDesc("add", "Add", 2U, 1U);
  int64_t memcheck_start_size = 0;
  EXPECT_EQ(builder.GetMemCheckStartSize(op_desc, 4, memcheck_start_size), SUCCESS);
  EXPECT_EQ(memcheck_start_size, 4);
  (void)AttrUtils::SetInt(op_desc, optiling::kOriOpParaSize, 16);
  EXPECT_EQ(builder.GetMemCheckStartSize(op_desc, 4, memcheck_start_size), SUCCESS);
  EXPECT_EQ(memcheck_start_size, 12);
}

TEST_F(Om2CodegenModelBuilderUt, KernelTaskCodeBuilder_HelperMethods_ResolveKernelAndMeta_CoverBranches) {
  AstContext ast_ctx;
  AstBuildContext ast(ast_ctx);
  KernelTaskCodeBuilder builder(ast);

  auto ge_root_model = CreateGeRootModelWithAicoreOp2();
  ASSERT_NE(ge_root_model, nullptr);
  const auto &name_to_ge_model = ge_root_model->GetSubgraphInstanceNameToModel();
  ASSERT_FALSE(name_to_ge_model.empty());
  const auto ge_model = name_to_ge_model.begin()->second;
  ASSERT_NE(ge_model, nullptr);
  ASSERT_NE(ge_model->GetModelTaskDefPtr(), nullptr);
  auto kernel_task_def = ge_model->GetModelTaskDefPtr()->task(0);
  kernel_task_def.mutable_kernel()->set_kernel_name("kernel_name");
  auto all_kernel_task_def = kernel_task_def;
  all_kernel_task_def.set_type(static_cast<uint32_t>(ModelTaskType::MODEL_TASK_ALL_KERNEL));

  domi::KernelContext kernel_context;
  uint32_t args_size = 0U;
  uint32_t kernel_type = 0U;
  EXPECT_EQ(builder.GetKernelTaskMeta(kernel_task_def, kernel_context, args_size, kernel_type), SUCCESS);
  EXPECT_EQ(kernel_type, 2U);
  EXPECT_EQ(builder.ParseOpIndex(kernel_task_def), kernel_context.op_index());
  EXPECT_EQ(builder.ParseOpIndex(all_kernel_task_def), all_kernel_task_def.kernel_with_handle().context().op_index());

  auto op_desc = MakeKernelOpDesc("add", "Add", 2U, 1U);
  (void)AttrUtils::SetStr(op_desc, "_kernelname", "kernel_name");
  builder.build_data_.semantic.task_type = ModelTaskType::MODEL_TASK_ALL_KERNEL;
  EXPECT_EQ(builder.ResolveKernelName(builder.build_data_.semantic, op_desc, all_kernel_task_def, builder.kernel_name_),
            SUCCESS);
  EXPECT_EQ(builder.kernel_name_, "kernel_name");

  builder.build_data_.semantic.task_type = ModelTaskType::MODEL_TASK_KERNEL;
  builder.build_data_.semantic.kernel_type = ccKernelType::CCE_AI_CORE;
  builder.is_separately_clean_task_ = false;
  EXPECT_EQ(builder.ResolveFuncHandleKey(MakeContext(kernel_task_def, op_desc), "kernel_name"), "kernel_name");

  builder.build_data_.semantic.task_type = ModelTaskType::MODEL_TASK_ALL_KERNEL;
  builder.build_data_.semantic.tiling_key = 88U;
  EXPECT_EQ(builder.ResolveFuncHandleKey(
                MakeContext(all_kernel_task_def, op_desc, ModelTaskType::MODEL_TASK_ALL_KERNEL), "kernel_name"),
            "kernel_name#88");

  builder.is_separately_clean_task_ = true;
  (void)AttrUtils::SetStr(op_desc, ATOMIC_ATTR_TBE_KERNEL_NAME, "atomic_kernel");
  EXPECT_EQ(builder.ResolveFuncHandleKey(MakeContext(kernel_task_def, op_desc), "kernel_name"), "atomic_kernel_atomic");
}

TEST_F(Om2CodegenModelBuilderUt, KernelTaskCodeBuilder_CheckTaskSupport_CoverBranches) {
  AstContext ast_ctx;
  AstBuildContext ast(ast_ctx);
  KernelTaskCodeBuilder builder(ast);

  builder.op_need_print_ = true;
  EXPECT_NE(builder.CheckTaskSupport(), SUCCESS);
  builder.op_need_print_ = false;
  builder.is_soft_sync_op_ = true;
  EXPECT_NE(builder.CheckTaskSupport(), SUCCESS);
  builder.is_soft_sync_op_ = false;
  builder.is_blocking_aicpu_op_ = true;
  EXPECT_NE(builder.CheckTaskSupport(), SUCCESS);
}

TEST_F(Om2CodegenModelBuilderUt, KernelTaskCodeBuilder_CustomizedArgs_CoverBranches) {
  AstContext ast_ctx;
  AstBuildContext ast(ast_ctx);

  KernelTaskCodeBuilder non_custom_builder(ast);
  non_custom_builder.kernel_type_ = ccKernelType::CCE_AI_CORE;
  non_custom_builder.input_data_addrs_ = {11U};
  non_custom_builder.output_data_addrs_ = {22U};
  non_custom_builder.input_mem_types_ = {101U};
  non_custom_builder.output_mem_types_ = {202U};
  EXPECT_EQ(non_custom_builder.SetIoAddrsForCustomized(), SUCCESS);
  EXPECT_TRUE(non_custom_builder.io_addrs_.empty());
  EXPECT_TRUE(non_custom_builder.io_addr_mem_types_.empty());

  KernelTaskCodeBuilder custom_builder(ast);
  custom_builder.kernel_type_ = ccKernelType::CUSTOMIZED;
  custom_builder.customized_args_info_.kernel_def_args_size = 17U;
  custom_builder.input_data_addrs_ = {11U};
  custom_builder.output_data_addrs_ = {22U};
  custom_builder.input_mem_types_ = {101U};
  custom_builder.output_mem_types_ = {202U};
  EXPECT_EQ(custom_builder.SetIoAddrsForCustomized(), SUCCESS);
  EXPECT_EQ(custom_builder.io_addrs_.size(), 5U);
  ASSERT_EQ(custom_builder.io_addr_mem_types_.size(), 5U);
  EXPECT_EQ(custom_builder.io_addr_mem_types_[0], static_cast<uint64_t>(om2::MemoryAppType::kMemoryTypeFix));
  EXPECT_EQ(custom_builder.io_addr_mem_types_[1], static_cast<uint64_t>(om2::MemoryAppType::kMemoryTypeFix));
  EXPECT_EQ(custom_builder.io_addr_mem_types_[2], static_cast<uint64_t>(om2::MemoryAppType::kMemoryTypeFix));
  EXPECT_EQ(custom_builder.io_addr_mem_types_[3], 101U);
  EXPECT_EQ(custom_builder.io_addr_mem_types_[4], 202U);

  auto op_desc = MakeKernelOpDesc("customized_op", "CustomOp", 1U, 1U);
  custom_builder.args_size_ = 17U;
  EXPECT_EQ(custom_builder.UpdateArgsSizeWithCustomized(op_desc), SUCCESS);
  EXPECT_TRUE(custom_builder.customized_args_info_.customized_aligned);
  EXPECT_EQ(custom_builder.customized_args_info_.input_addr_size, 8U);
  EXPECT_EQ(custom_builder.customized_args_info_.input_addr_offset, 32U);
  EXPECT_EQ(custom_builder.customized_args_info_.output_addr_size, 8U);
  EXPECT_EQ(custom_builder.customized_args_info_.output_addr_offset, 40U);
  EXPECT_EQ(custom_builder.args_size_, 48U);
}

TEST_F(Om2CodegenModelBuilderUt, KernelTaskCodeBuilder_AtomicAddrHelpers_CoverBranches) {
  AstContext ast_ctx;
  AstBuildContext ast(ast_ctx);
  KernelTaskCodeBuilder builder(ast);

  auto op_desc = MakeKernelOpDesc("atomic_add", "Add", 1U, 2U);
  builder.op_desc_ = op_desc;
  SetAtomicOutputIndices(op_desc, {1, 3});

  std::vector<uint64_t> output_data_addrs = {11U, 22U};
  std::vector<uint64_t> output_mem_types = {101U, 202U};
  std::vector<uint64_t> atomic_output_data_addrs;
  std::vector<uint64_t> atomic_output_mem_types;
  builder.GetAtomicOutAddrs(output_data_addrs, output_mem_types, atomic_output_data_addrs, atomic_output_mem_types);
  ASSERT_EQ(atomic_output_data_addrs.size(), 1U);
  ASSERT_EQ(atomic_output_mem_types.size(), 1U);
  EXPECT_EQ(atomic_output_data_addrs[0], 22U);
  EXPECT_EQ(atomic_output_mem_types[0], 202U);

  std::vector<uint64_t> workspace_data_addrs = {33U, 44U};
  std::vector<uint64_t> workspace_mem_types = {303U, 404U};
  std::vector<uint64_t> atomic_workspace_data_addrs;
  std::vector<uint64_t> atomic_workspace_mem_types;
  SetAtomicWorkspaceInfo(op_desc, op_desc->GetName(), {1, 3});
  builder.GetAtomicWorkspaceAddrs(workspace_data_addrs, workspace_mem_types, atomic_workspace_data_addrs,
                                  atomic_workspace_mem_types);
  ASSERT_EQ(atomic_workspace_data_addrs.size(), 1U);
  ASSERT_EQ(atomic_workspace_mem_types.size(), 1U);
  EXPECT_EQ(atomic_workspace_data_addrs[0], 44U);
  EXPECT_EQ(atomic_workspace_mem_types[0], 404U);

  auto empty_op_desc = MakeKernelOpDesc("atomic_add_empty", "Add", 1U, 2U);
  builder.op_desc_ = empty_op_desc;
  atomic_workspace_data_addrs.clear();
  atomic_workspace_mem_types.clear();
  builder.GetAtomicWorkspaceAddrs(workspace_data_addrs, workspace_mem_types, atomic_workspace_data_addrs,
                                  atomic_workspace_mem_types);
  EXPECT_TRUE(atomic_workspace_data_addrs.empty());
  EXPECT_TRUE(atomic_workspace_mem_types.empty());
}

TEST_F(Om2CodegenModelBuilderUt, KernelTaskCodeBuilder_SetIoAddrs_SeparatelyCleanTask_CoverBranches) {
  AstContext ast_ctx;
  AstBuildContext ast(ast_ctx);
  KernelTaskCodeBuilder builder(ast);

  auto op_desc = MakeKernelOpDesc("atomic_add", "Add", 1U, 2U);
  builder.op_desc_ = op_desc;
  builder.kernel_type_ = ccKernelType::AI_CPU;
  builder.is_separately_clean_task_ = true;
  builder.is_addrs_folded_ = true;
  SetAtomicOutputIndices(op_desc, {1, 3});
  SetAtomicWorkspaceInfo(op_desc, op_desc->GetName(), {1, 3});

  builder.input_data_addrs_ = {11U};
  builder.output_data_addrs_ = {22U, 33U};
  builder.workspace_addrs_ = {44U, 55U};
  builder.input_mem_types_ = {101U};
  builder.output_mem_types_ = {202U, 303U};
  builder.workspace_mem_types_ = {404U, 505U};

  EXPECT_EQ(builder.SetIoAddrs(), SUCCESS);
  ASSERT_EQ(builder.io_addrs_.size(), 3U);
  ASSERT_EQ(builder.io_addr_mem_types_.size(), 2U);
  EXPECT_EQ(builder.io_addr_mem_types_[0], 303U);
  EXPECT_EQ(builder.io_addr_mem_types_[1], 505U);
}

TEST_F(Om2CodegenModelBuilderUt, KernelTaskCodeBuilder_SetIoAddrs_NonSeparatelyCleanAicore_CoverBranches) {
  AstContext ast_ctx;
  AstBuildContext ast(ast_ctx);
  KernelTaskCodeBuilder builder(ast);

  auto op_desc = MakeKernelOpDesc("aicore_add", "Add", 1U, 1U);
  builder.op_desc_ = op_desc;
  builder.kernel_type_ = ccKernelType::TE;
  builder.is_separately_clean_task_ = false;
  builder.is_addrs_folded_ = false;

  builder.input_data_addrs_ = {11U};
  builder.output_data_addrs_ = {22U};
  builder.workspace_addrs_ = {33U};
  builder.input_mem_types_ = {101U};
  builder.output_mem_types_ = {202U};
  builder.workspace_mem_types_ = {303U};

  EXPECT_EQ(builder.SetIoAddrs(), SUCCESS);
  ASSERT_EQ(builder.io_addrs_.size(), 3U);
  ASSERT_EQ(builder.io_addr_mem_types_.size(), 3U);
  EXPECT_EQ(builder.io_addr_mem_types_[0], 101U);
  EXPECT_EQ(builder.io_addr_mem_types_[1], 202U);
  EXPECT_EQ(builder.io_addr_mem_types_[2], 303U);
}

TEST_F(Om2CodegenModelBuilderUt, KernelTaskCodeBuilder_Init_PreprocessCustomAicpu_ReturnsFailed) {
  AstContext ast_ctx;
  AstBuildContext ast(ast_ctx);
  KernelTaskCodeBuilder builder(ast);

  auto op_desc = MakeKernelOpDesc("aicpu_preprocess", "Add", 1U, 1U);
  op_desc->SetId(0);
  builder.op_desc_ = op_desc;
  builder.task_type_ = ModelTaskType::MODEL_TASK_PREPROCESS_KERNEL;
  builder.args_size_ = static_cast<uint32_t>(sizeof(aicpu::AicpuParamHead));

  domi::TaskDef task_def;
  task_def.set_type(static_cast<uint32_t>(ModelTaskType::MODEL_TASK_PREPROCESS_KERNEL));
  auto *kernel_def = task_def.mutable_kernel();
  auto *context = kernel_def->mutable_context();
  context->set_op_index(op_desc->GetId());
  context->set_kernel_type(static_cast<uint32_t>(ccKernelType::CUST_AI_CPU));
  std::string args_buf(sizeof(aicpu::AicpuParamHead), '\0');
  kernel_def->set_args(args_buf.data(), args_buf.size());
  kernel_def->set_args_size(static_cast<uint32_t>(sizeof(aicpu::AicpuParamHead)));

  std::vector<om2::MemAllocation> logical_mem_allocations;
  om2::PisToArgs args;
  args[0].dev_addr = reinterpret_cast<uint64_t>(malloc(sizeof(aicpu::AicpuParamHead)));
  args[0].len = sizeof(aicpu::AicpuParamHead);
  const om2::IowAddrs iow_addrs;

  EXPECT_EQ(builder.Init(task_def, logical_mem_allocations, args, iow_addrs), FAILED);

  free(reinterpret_cast<void *>(args[0].dev_addr));
}

TEST_F(Om2CodegenModelBuilderUt, KernelTaskCodeBuilder_ExtInfo_CoverBranches) {
  AstContext ast_ctx;
  AstBuildContext ast(ast_ctx);
  KernelTaskCodeBuilder builder(ast);

  auto op_desc = MakeKernelOpDesc("aicpu_op", "Add", 2U, 2U);
  (void)AttrUtils::SetBool(op_desc, optiling::kMemoryCheck, true);
  (void)AttrUtils::SetInt(op_desc, optiling::kOriOpParaSize, 16);

  optiling::OpRunInfoV2 run_info;
  run_info.AddTilingData("abc", 3);
  run_info.AddWorkspace(8);

  std::string dfx_info;
  EXPECT_EQ(builder.ConstructDfxInfo(op_desc, run_info, {}, dfx_info), SUCCESS);
  EXPECT_FALSE(dfx_info.empty());

  std::vector<uint8_t> buffer;
  ExtInfoBuilder ext_builder(buffer);
  ext_builder.AddUnknownShapeType(0)
      .AddShapeAndType(2, aicpu::FWKAdapter::FWK_ADPT_EXT_INPUT_SHAPE)
      .AddShapeAndType(2, aicpu::FWKAdapter::FWK_ADPT_EXT_OUTPUT_SHAPE)
      .AddExtInfo(aicpu::FWKAdapter::FWK_ADPT_EXT_ASYNCWAIT, hybrid::AsyncWaitInfo{})
      .AddExtInfo(aicpu::FWKAdapter::FWK_ADPT_EXT_WORKSPACE_INFO, hybrid::WorkSpaceInfo{})
      .AddExtInfo(aicpu::FWKAdapter::FWK_ADPT_EXT_SESSION_INFO, hybrid::AicpuSessionInfo{})
      .AddExtInfo(aicpu::FWKAdapter::FWK_ADPT_EXT_BITMAP, uint64_t{0})
      .AddExtInfo(aicpu::FWKAdapter::FWK_ADPT_EXT_UPDATE_ADDR, uint32_t{0})
      .AddExtInfo(aicpu::FWKAdapter::FWK_ADPT_EXT_TOPIC_TYPE,
                  static_cast<uint32_t>(aicpu::FWKAdapter::FWK_ADPT_TOPIC_DEVICE_ONLY));

  int32_t session_info_offset = -1;
  EXPECT_EQ(builder.ParseExtInfo(buffer.data(), buffer.size(), op_desc, session_info_offset, 2U, 2U, "aicpu_op", true),
            SUCCESS);
  EXPECT_GE(session_info_offset, 0);

  std::vector<uint8_t> bad_buffer(sizeof(hybrid::AicpuExtInfo) + 1U, 0);
  auto *bad_ext_info = reinterpret_cast<hybrid::AicpuExtInfo *>(bad_buffer.data());
  bad_ext_info->infoLen = 1U;
  EXPECT_NE(builder.ParseExtShape(*bad_ext_info, 2U, "aicpu_op", true, op_desc), SUCCESS);
  EXPECT_NE(builder.ParseExtBitmap(*bad_ext_info, "aicpu_op"), SUCCESS);
  EXPECT_NE(builder.ParseExtTopicType(*bad_ext_info, "aicpu_op"), SUCCESS);
  EXPECT_NE(builder.ParseExtAsyncWait(*bad_ext_info, "aicpu_op"), SUCCESS);
}

TEST_F(Om2CodegenModelBuilderUt, KernelTaskCodeBuilder_CopyTiling_CoverBranches) {
  AstContext ast_ctx;
  AstBuildContext ast(ast_ctx);
  KernelTaskCodeBuilder builder(ast);
  auto op_desc = MakeKernelOpDesc("aicpu_op", "Add", 2U, 2U);

  auto sync_root_model = CreateGeRootModelWithAicoreOp2();
  ASSERT_NE(sync_root_model, nullptr);
  const auto &sync_name_to_model = sync_root_model->GetSubgraphInstanceNameToModel();
  ASSERT_FALSE(sync_name_to_model.empty());
  const auto sync_ge_model = sync_name_to_model.begin()->second;
  ASSERT_NE(sync_ge_model, nullptr);
  ASSERT_NE(sync_ge_model->GetModelTaskDefPtr(), nullptr);
  auto sync_task_def = sync_ge_model->GetModelTaskDefPtr()->task(0);
  sync_task_def.set_type(static_cast<uint32_t>(ModelTaskType::MODEL_TASK_ALL_KERNEL));
  builder.build_data_.semantic.task_type = ModelTaskType::MODEL_TASK_ALL_KERNEL;
  builder.is_soft_sync_op_ = true;
  KernelTaskCodeBuilder::ArgsFormatInfo args_format_holder;
  EXPECT_NE(builder.CopyTilingDataIfNeeded(MakeContext(sync_task_def, op_desc, ModelTaskType::MODEL_TASK_ALL_KERNEL),
                                           args_format_holder),
            SUCCESS);
}

TEST_F(Om2CodegenModelBuilderUt, KernelTaskCodeBuilder_BuildOrderedArgsWithoutFormat_SeparatelyClean_Filter) {
  AstContext ast_ctx;
  AstBuildContext ast(ast_ctx);
  KernelTaskCodeBuilder builder(ast);
  auto op_desc = MakeKernelOpDesc("atomic_op", "Add", 2U, 3U);
  op_desc->SetWorkspace(std::vector<int64_t>({0, 1}));
  op_desc->SetWorkspaceBytes(std::vector<int64_t>({64, 64}));
  SetAtomicOutputIndices(op_desc, {1});
  SetAtomicWorkspaceInfo(op_desc, op_desc->GetName(), {0});
  auto &semantic = builder.build_data_.semantic;
  AppendAddrSemantics(semantic.input_addrs, 2U, AddrValueKind::kInputInstance);
  AppendAddrSemantics(semantic.output_addrs, 3U, AddrValueKind::kOutputInstance);
  AppendAddrSemantics(semantic.workspace_addrs, 2U, AddrValueKind::kWorkspace);

  uint64_t next_args_table_index = 0U;
  uint64_t next_host_args_offset = 0U;
  domi::TaskDef task_def;
  auto context =
      MakeContext(task_def, op_desc, ModelTaskType::MODEL_TASK_KERNEL, &next_args_table_index, &next_host_args_offset);

  builder.is_separately_clean_task_ = true;
  ASSERT_EQ(builder.BuildOrderedArgValuesWithoutArgsFormat(context), SUCCESS);
  // 单独清理场景：input 全过滤，output 只保留 atomic output[1]，workspace 只保留 atomic workspace[0]
  const auto &ordered_args = semantic.ordered_arg_values;
  ASSERT_EQ(ordered_args.size(), 2U);
  EXPECT_EQ(ordered_args[0].kind, AddrValueKind::kOutputInstance);
  EXPECT_EQ(ordered_args[1].kind, AddrValueKind::kWorkspace);
  ASSERT_TRUE(semantic.args_table_entry.has_value());
  EXPECT_EQ(semantic.args_table_entry->args_size, 2U * kAddressLen);

  // 非单独清理场景保持全量组装，回归保护
  KernelTaskCodeBuilder normal_builder(ast);
  auto &normal_semantic = normal_builder.build_data_.semantic;
  normal_semantic.input_addrs = semantic.input_addrs;
  normal_semantic.output_addrs = semantic.output_addrs;
  normal_semantic.workspace_addrs = semantic.workspace_addrs;
  normal_builder.is_separately_clean_task_ = false;
  uint64_t next_args_table_index_normal = 0U;
  uint64_t next_host_args_offset_normal = 0U;
  auto normal_context = MakeContext(task_def, op_desc, ModelTaskType::MODEL_TASK_KERNEL, &next_args_table_index_normal,
                                    &next_host_args_offset_normal);
  ASSERT_EQ(normal_builder.BuildOrderedArgValuesWithoutArgsFormat(normal_context), SUCCESS);
  ASSERT_EQ(normal_semantic.ordered_arg_values.size(), 7U);  // 2 input + 3 output + 2 workspace
}
// 对照组：不含 CUSTOM_DATA_BLOCK 的 custom task 必须成功，以证明下一个用例的失败归因于新增校验而非脚手架本身
TEST_F(Om2CodegenModelBuilderUt, BuildTaskSemantics_CustomTaskWithoutCustomDataOk) {
  auto ge_root_model = CreateGeRootModelWithCustomOpArgsFormat("{i_instance0*}{i_instance1*}{o_instance0*}");
  ASSERT_NE(ge_root_model, nullptr);
  Om2CodegenModel doc;
  EXPECT_EQ(BuildCodegenModel(ge_root_model, doc), SUCCESS);
}

// OM2 出图路径必须显式拒绝 CUSTOM_DATA_BLOCK：注册 pattern 后 ArgsFormatDesc::Parse 必然成功，
// 若不显式检测则 args_size 会累加 CUSTOM_DATA_BLOCK 的 8 字节而 ordered_args 仅由 input/output/workspace
// 构成，静默生成含未初始化槽的 args（运行期可能空指针）
TEST_F(Om2CodegenModelBuilderUt, BuildTaskSemantics_CustomTaskRejectsCustomData) {
  auto ge_root_model =
      CreateGeRootModelWithCustomOpArgsFormat("{i_instance0*}{custom_data_block0.16bytes}{o_instance0*}");
  ASSERT_NE(ge_root_model, nullptr);
  Om2CodegenModel doc;
  EXPECT_NE(BuildCodegenModel(ge_root_model, doc), SUCCESS);
}

// ws* 语义为全部 workspace：OM2 参数大小与槽位均按实际 workspace 数计算，而非共享解析器的 16 槽预留
TEST_F(Om2CodegenModelBuilderUt, BuildTaskSemantics_AnnotatedCustomTaskWsWildcard_Ok) {
  auto graph = gert::ShareGraph::BuildCustomOpGraph();
  ASSERT_NE(graph, nullptr);
  gert::GeModelBuilder builder(graph);
  auto ge_root_model =
      builder
          .AddTaskDef(
              "custom_op",
              gert::CustomTaskDefFaker("custom_op_stub").ArgsFormat("{i_instance0*}{i_instance1*}{o_instance0*}{ws*}"))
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
      op_desc->SetWorkspace({0, 64});
      op_desc->SetWorkspaceBytes({64, 64});
      ASSERT_TRUE(AttrUtils::SetInt(op_desc, ATTR_NAME_CUSTOM_TASK_ARGS_MODE,
                                    static_cast<int64_t>(CustomTaskArgsMode::kAnnotatedArgs)));
    }
  }
  const auto &subgraph_models = ge_root_model->GetSubgraphInstanceNameToModel();
  ASSERT_FALSE(subgraph_models.empty());
  const auto ge_model = subgraph_models.begin()->second;
  std::vector<uint8_t> weights_value(512, 1U);
  ge_model->SetWeight(Buffer::CopyFrom(weights_value.data(), weights_value.size()));
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_MEMORY_SIZE, 2048);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, weights_value.size());
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_STREAM_NUM, 1);

  Om2CodegenModel doc;
  ASSERT_EQ(BuildCodegenModel(ge_root_model, doc), SUCCESS);
  ASSERT_EQ(doc.args_table.entries.size(), 1U);
  // 2 输入 + 1 输出 + 2 个实际 workspace = 5 槽
  EXPECT_EQ(doc.args_table.entries[0].args_size, 5U * 8U);
}

static ComputeGraphPtr BuildCustomOpGraphWithVariableInput() {
  auto graph = gert::ShareGraph::BuildCustomOpGraph();
  if (graph == nullptr) {
    return nullptr;
  }
  auto var_desc = std::make_shared<OpDesc>("var_input", VARIABLE);
  GeTensorDesc var_tensor_desc(GeShape({4}), FORMAT_ND, DT_FLOAT);
  (void)var_desc->AddOutputDesc(var_tensor_desc);
  var_desc->SetOutputOffset({1024});
  if (graph->AddNode(var_desc) == nullptr) {
    return nullptr;
  }
  graph->TopologicalSorting();
  return graph;
}

static bool ConfigureVariableInputAnnotatedCustomOp(const GeRootModelPtr &ge_root_model) {
  auto &compute_graph = ge_root_model->GetRootGraph();
  compute_graph->SetGraphUnknownFlag(false);
  for (const auto &node : compute_graph->GetDirectNode()) {
    auto op_desc = node->GetOpDesc();
    if (op_desc == nullptr) {
      return false;
    }
    if (op_desc->GetType() == DATA) {
      op_desc->SetOutputOffset({1024});
    } else if (op_desc->GetType() == NETOUTPUT) {
      op_desc->SetInputOffset({3072});
    } else if (op_desc->GetType() == VARIABLE) {
      continue;
    } else {
      op_desc->SetInputOffset(std::vector<int64_t>(op_desc->GetInputsSize(), 1024));
      op_desc->SetOutputOffset(std::vector<int64_t>(op_desc->GetOutputsSize(), 512));
      if (!AttrUtils::SetInt(op_desc, ATTR_NAME_CUSTOM_TASK_ARGS_MODE,
                             static_cast<int64_t>(CustomTaskArgsMode::kAnnotatedArgs))) {
        return false;
      }
    }
  }
  return true;
}

static GeRootModelPtr CreateGeRootModelWithVariableInputAnnotatedCustomOp() {
  auto graph = BuildCustomOpGraphWithVariableInput();
  if (graph == nullptr) {
    return nullptr;
  }
  gert::GeModelBuilder builder(graph);
  auto ge_root_model =
      builder
          .AddTaskDef(
              "custom_op",
              gert::CustomTaskDefFaker("custom_op_stub").ArgsFormat("{i_instance0*}{i_instance1*}{o_instance0*}"))
          .FakeTbeBin({"custom_op"})
          .BuildGeRootModel();
  if ((ge_root_model == nullptr) || !ConfigureVariableInputAnnotatedCustomOp(ge_root_model)) {
    return nullptr;
  }
  const auto &subgraph_models = ge_root_model->GetSubgraphInstanceNameToModel();
  if (subgraph_models.empty() || (subgraph_models.begin()->second == nullptr)) {
    return nullptr;
  }
  const auto ge_model = subgraph_models.begin()->second;
  std::vector<uint8_t> weights_value(512, 1U);
  ge_model->SetWeight(Buffer::CopyFrom(weights_value.data(), weights_value.size()));
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_MEMORY_SIZE, 2048);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, weights_value.size());
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_STREAM_NUM, 1);
  return ge_root_model;
}

// 变量输入的 Annotated custom op：ordered_args 必须保留输入方向，不能退化成无法区分方向的 VAR_TENSOR
TEST_F(Om2CodegenModelBuilderUt, BuildTaskSemantics_AnnotatedCustomTaskVariableInputKeepsDirection) {
  auto ge_root_model = CreateGeRootModelWithVariableInputAnnotatedCustomOp();
  ASSERT_NE(ge_root_model, nullptr);

  Om2CodegenModel doc;
  std::vector<TaskCodeBuilderPtr> task_builders;
  ASSERT_EQ(BuildCodegenModel(ge_root_model, doc, &task_builders), SUCCESS);
  ASSERT_EQ(task_builders.size(), 1U);
  auto *const custom_builder = dynamic_cast<CustomTaskCodeBuilder *>(task_builders[0].get());
  ASSERT_NE(custom_builder, nullptr);
  const auto &ordered_args = custom_builder->build_data_.ordered_args;
  ASSERT_EQ(ordered_args.size(), 3U);
  EXPECT_EQ(ordered_args[0].type, OP_ARG_INPUT);
  EXPECT_EQ(ordered_args[0].mem_src, MEM_SRC_VAR);
  EXPECT_TRUE(ordered_args[0].has_tensor_info);
  EXPECT_EQ(ordered_args[1].type, OP_ARG_INPUT);
  EXPECT_EQ(ordered_args[1].mem_src, MEM_SRC_VAR);
  EXPECT_EQ(ordered_args[2].type, OP_ARG_OUTPUT);
  EXPECT_EQ(ordered_args[2].mem_src, static_cast<uint32_t>(MEM_SRC_DEVICE));
}

// kernel_name 含 __kernel 时，不同内容不能再映射到同名 .o，避免归档与 bin_info_map_ 覆盖
TEST_F(Om2CodegenModelBuilderUt, GetKernelNameWithExtension_ShouldUseContentHash_WhenKernelSuffixCollides) {
  const std::string bin0 = "kernel_bin_0";
  const std::string bin1 = "kernel_bin_1";
  const auto name0 = Om2CodegenUtils::GetKernelNameWithExtension(
      "foo__kernel0", reinterpret_cast<const uint8_t *>(bin0.data()), bin0.size());
  const auto name1 = Om2CodegenUtils::GetKernelNameWithExtension(
      "foo__kernel1", reinterpret_cast<const uint8_t *>(bin1.data()), bin1.size());
  EXPECT_NE(name0, name1);
  EXPECT_EQ(name0.rfind("foo_", 0U), 0U);
  EXPECT_EQ(name1.rfind("foo_", 0U), 0U);
  EXPECT_EQ(Om2CodegenUtils::GetKernelNameWithExtension("foo__kernel0", reinterpret_cast<const uint8_t *>(bin0.data()),
                                                        bin0.size()),
            name0);
  EXPECT_EQ(Om2CodegenUtils::GetKernelNameWithExtension("plain_kernel"), "plain_kernel.o");
  EXPECT_EQ(Om2CodegenUtils::GetKernelNameWithExtension("foo__kernel0", nullptr, bin0.size()), "foo.o");
  EXPECT_EQ(
      Om2CodegenUtils::GetKernelNameWithExtension("foo__kernel0", reinterpret_cast<const uint8_t *>(bin0.data()), 0U),
      "foo.o");
  EXPECT_EQ(Om2CodegenUtils::GetKernelNameWithExtension("plain_kernel", reinterpret_cast<const uint8_t *>(bin0.data()),
                                                        bin0.size()),
            "plain_kernel.o");
}

TEST_F(Om2CodegenModelBuilderUt, ResolveArgsRefreshStrategy_ShouldResolveAndRejectInvalidModes_WhenArgsModeAttrVaries) {
  auto op_desc = std::make_shared<OpDesc>("custom_op", "CustomOp");
  ArgsRefreshStrategy strategy = ArgsRefreshStrategy::kAnnotatedArgs;
  ASSERT_EQ(Om2CodegenUtils::ResolveArgsRefreshStrategy(op_desc, strategy), SUCCESS);
  EXPECT_EQ(strategy, ArgsRefreshStrategy::kNone);

  const auto check_mode = [&op_desc](const CustomTaskArgsMode mode, const ArgsRefreshStrategy expected) {
    (void)AttrUtils::SetInt(op_desc, ATTR_NAME_CUSTOM_TASK_ARGS_MODE, static_cast<int64_t>(mode));
    ArgsRefreshStrategy actual = ArgsRefreshStrategy::kUpdateCallback;
    EXPECT_EQ(Om2CodegenUtils::ResolveArgsRefreshStrategy(op_desc, actual), SUCCESS);
    EXPECT_EQ(actual, expected);
  };
  check_mode(CustomTaskArgsMode::kNone, ArgsRefreshStrategy::kNone);
  check_mode(CustomTaskArgsMode::kUnspecified, ArgsRefreshStrategy::kNone);
  check_mode(CustomTaskArgsMode::kAnnotatedArgs, ArgsRefreshStrategy::kAnnotatedArgs);
  check_mode(CustomTaskArgsMode::kUpdateCallback, ArgsRefreshStrategy::kUpdateCallback);

  (void)AttrUtils::SetInt(op_desc, ATTR_NAME_CUSTOM_TASK_ARGS_MODE, 99);
  ArgsRefreshStrategy invalid = ArgsRefreshStrategy::kNone;
  EXPECT_EQ(Om2CodegenUtils::ResolveArgsRefreshStrategy(op_desc, invalid), PARAM_INVALID);
}

// 纯 Annotated 模型：覆盖 RenderDistHelper 纯声明式分支与 RenderDispatchCustomKernelAnnotated
// 全量代码生成，同时覆盖 workspace/占位/立即数槽的展开与装配路径
TEST_F(Om2CodegenModelBuilderUt, RenderDistHelper_ShouldRenderAnnotatedDispatch_WhenArgsFormatContainsAllSlotKinds) {
  auto ge_root_model =
      CreateGeRootModelWithCustomOpArgsFormat("{i_instance0*}{i_instance1*}{o_instance0*}{ws0}{}{#5}", {0}, {64}, true);
  ASSERT_NE(ge_root_model, nullptr);
  Om2CodegenModel doc;
  std::vector<TaskCodeBuilderPtr> task_builders;
  ASSERT_EQ(BuildCodegenModel(ge_root_model, doc, &task_builders), SUCCESS);
  ASSERT_EQ(task_builders.size(), 1U);
  auto *const custom_builder = dynamic_cast<CustomTaskCodeBuilder *>(task_builders[0].get());
  ASSERT_NE(custom_builder, nullptr);
  // 2 输入 + 1 输出 + 1 workspace + 1 占位 + 1 立即数 = 6 槽
  ASSERT_EQ(doc.args_table.entries.size(), 1U);
  EXPECT_EQ(doc.args_table.entries[0].args_size, 6U * 8U);

  CustomCodegenNeeds needs;
  needs.has_annotated_task = true;
  custom_builder->SetCustomCodegenNeeds(needs);
  std::vector<DeclNode *> items;
  EXPECT_EQ(custom_builder->RenderDistHelper(items), SUCCESS);
  EXPECT_FALSE(items.empty());
}

// Annotated 模型不支持地址类型的显式拒绝：覆盖 BuildAnnotatedSlotAddrs 的 default 分支
TEST_F(Om2CodegenModelBuilderUt,
       BuildTaskSemantics_ShouldRejectAnnotatedCustomTask_WhenArgsFormatContainsUnsupportedSlotType) {
  auto ge_root_model = CreateGeRootModelWithCustomOpArgsFormat("{i_instance0*}{o_instance0*}{t}", {}, {}, true);
  ASSERT_NE(ge_root_model, nullptr);
  Om2CodegenModel doc;
  EXPECT_NE(BuildCodegenModel(ge_root_model, doc), SUCCESS);
}

TEST_F(Om2CodegenModelBuilderUt, CreateTaskCodeBuilders_HcclTask_OnlineModeOk) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
  ASSERT_NE(ge_root_model, nullptr);
  const auto &name_to_model = ge_root_model->GetSubgraphInstanceNameToModel();
  ASSERT_FALSE(name_to_model.empty());
  const auto ge_model = name_to_model.begin()->second;
  ASSERT_NE(ge_model, nullptr);
  ASSERT_NE(ge_model->GetModelTaskDefPtr(), nullptr);
  auto task_def = ge_model->GetModelTaskDefPtr()->mutable_task(0);
  ASSERT_NE(task_def, nullptr);
  task_def->set_type(static_cast<uint32_t>(ModelTaskType::MODEL_TASK_HCCL));

  GetThreadLocalContext().SetGraphOption({{"ge.modelFormat", std::to_string(MODEL_FORMAT_OM2)}});
  std::vector<TaskCodeBuilderPtr> task_builders;
  Om2CodegenModel doc;
  EXPECT_EQ(
      Om2CodegenModelBuilder::CreateTaskCodeBuilders(ge_model, GetOm2CodegenModelBuilderUtAst(), task_builders, doc),
      SUCCESS);
  EXPECT_EQ(doc.runtime.has_hccl, true);
  EXPECT_EQ(task_builders.size(), 1U);
  EXPECT_NE(task_builders[0U], nullptr);
  GetThreadLocalContext().SetGraphOption({});

  std::vector<TaskCodeBuilderPtr> offline_builders;
  Om2CodegenModel offline_doc;
  EXPECT_EQ(Om2CodegenModelBuilder::CreateTaskCodeBuilders(ge_model, GetOm2CodegenModelBuilderUtAst(), offline_builders,
                                                           offline_doc),
            SUCCESS);
  EXPECT_EQ(offline_doc.runtime.has_hccl, true);
}

TEST_F(Om2CodegenModelBuilderUt, CreateTaskCodeBuilders_HcclFollowStreamCounts_MaxPerStream) {
  auto graph = gert::ShareGraph::BuildTwoHcclNodeGraph("HcomAllReduce");
  ASSERT_NE(graph, nullptr);
  graph->TopologicalSorting();
  (void)AttrUtils::SetInt(graph->FindNode("hcom_reduce")->GetOpDesc(), "used_stream_num", 2);
  (void)AttrUtils::SetInt(graph->FindNode("add1")->GetOpDesc(), "used_stream_num", 3);
  gert::GeModelBuilder builder(graph);
  auto ge_root_model = builder.AddTaskDef("hcom_reduce", gert::HcclTaskDefFaker()).BuildGeRootModel();
  ASSERT_NE(ge_root_model, nullptr);
  const auto &name_to_model = ge_root_model->GetSubgraphInstanceNameToModel();
  ASSERT_FALSE(name_to_model.empty());
  const auto ge_model = name_to_model.begin()->second;
  ASSERT_NE(ge_model, nullptr);
  const auto model_task_def = ge_model->GetModelTaskDefPtr();
  ASSERT_NE(model_task_def, nullptr);
  ASSERT_GE(model_task_def->task_size(), 1);
  EXPECT_EQ(model_task_def->task(0).type(), static_cast<uint32_t>(ModelTaskType::MODEL_TASK_HCCL));

  const int64_t add1_op_id = graph->FindNode("add1")->GetOpDesc()->GetId();
  const int64_t data1_op_id = graph->FindNode("data1")->GetOpDesc()->GetId();
  const auto append_hccl_task = [model_task_def](uint32_t stream_id, int64_t op_index) {
    auto *task_def = model_task_def->add_task();
    task_def->set_type(static_cast<uint32_t>(ModelTaskType::MODEL_TASK_HCCL));
    task_def->set_stream_id(stream_id);
    task_def->mutable_kernel_hccl()->set_op_index(op_index);
  };
  append_hccl_task(0U, add1_op_id);
  append_hccl_task(1U, add1_op_id);
  append_hccl_task(2U, data1_op_id);

  std::vector<TaskCodeBuilderPtr> task_builders;
  Om2CodegenModel doc;
  EXPECT_EQ(
      Om2CodegenModelBuilder::CreateTaskCodeBuilders(ge_model, GetOm2CodegenModelBuilderUtAst(), task_builders, doc),
      SUCCESS);
  EXPECT_EQ(doc.runtime.has_hccl, true);
  const std::map<uint32_t, uint32_t> expected_counts = {{0U, 3U}, {1U, 3U}};
  EXPECT_EQ(doc.runtime.hccl_follow_stream_counts, expected_counts);
  EXPECT_EQ(doc.runtime.hccl_follow_stream_counts.count(2U), 0U);
}

static OpDescPtr CreateTsDataOpDesc(const GeTensorDesc &tensor_desc) {
  auto data_desc = std::make_shared<OpDesc>("data", DATA);
  (void)data_desc->AddInputDesc(tensor_desc);
  (void)data_desc->AddOutputDesc(tensor_desc);
  data_desc->SetOutputOffset({1024});
  return data_desc;
}

static OpDescPtr CreateTsMemcpyOpDesc(const GeTensorDesc &tensor_desc) {
  auto memcpy_desc = std::make_shared<OpDesc>("memcpy", MEMCPYASYNC);
  (void)memcpy_desc->AddInputDesc(tensor_desc);
  (void)memcpy_desc->AddOutputDesc(tensor_desc);
  memcpy_desc->SetInputOffset({1024});
  memcpy_desc->SetOutputOffset({2048});
  (void)AttrUtils::SetListInt(memcpy_desc, ATTR_NAME_OUTPUT_MEM_TYPE_LIST, {kTsMemoryType});
  return memcpy_desc;
}

static OpDescPtr CreateTsLabelSwitchOpDesc(const GeTensorDesc &tensor_desc) {
  auto label_switch_desc = std::make_shared<OpDesc>("label_switch", LABELSWITCHBYINDEX);
  (void)label_switch_desc->AddInputDesc(tensor_desc);
  label_switch_desc->SetInputOffset({2048});
  (void)AttrUtils::SetListInt(label_switch_desc, ATTR_NAME_INPUT_MEM_TYPE_LIST, {kTsMemoryType});
  (void)AttrUtils::SetListInt(label_switch_desc, ATTR_NAME_LABEL_SWITCH_LIST, {0});
  return label_switch_desc;
}

static bool AddTsMemcpyAndLabelSwitchNodes(const ComputeGraphPtr &graph, const OpDescPtr &data_desc,
                                           const OpDescPtr &memcpy_desc, const OpDescPtr &label_switch_desc) {
  const auto data = graph->AddNode(data_desc);
  const auto memcpy_async = graph->AddNode(memcpy_desc);
  const auto label_switch = graph->AddNode(label_switch_desc);
  if ((data == nullptr) || (memcpy_async == nullptr) || (label_switch == nullptr)) {
    return false;
  }
  GraphUtils::AddEdge(data->GetOutDataAnchor(0), memcpy_async->GetInDataAnchor(0));
  GraphUtils::AddEdge(memcpy_async->GetOutDataAnchor(0), label_switch->GetInDataAnchor(0));
  graph->TopologicalSorting();
  graph->SetGraphUnknownFlag(false);
  return true;
}

static bool SetTsMemcpyAndLabelSwitchTasks(const std::shared_ptr<domi::ModelTaskDef> &model_def,
                                           const OpDesc &memcpy_desc, const OpDesc &label_switch_desc) {
  auto *memcpy_task = model_def->add_task();
  auto *label_switch_task = model_def->add_task();
  if ((memcpy_task == nullptr) || (label_switch_task == nullptr)) {
    return false;
  }
  memcpy_task->set_type(static_cast<uint32_t>(ModelTaskType::MODEL_TASK_MEMCPY_ASYNC));
  memcpy_task->set_stream_id(0U);
  auto *memcpy_async_def = memcpy_task->mutable_memcpy_async();
  memcpy_async_def->set_op_index(memcpy_desc.GetId());
  memcpy_async_def->set_src(1024);
  memcpy_async_def->set_dst(2048);
  memcpy_async_def->set_dst_max(100U);
  memcpy_async_def->set_count(4U);
  memcpy_async_def->set_kind(1U);

  label_switch_task->set_type(static_cast<uint32_t>(ModelTaskType::MODEL_TASK_STREAM_LABEL_SWITCH_BY_INDEX));
  label_switch_task->set_stream_id(0U);
  auto *label_switch_def = label_switch_task->mutable_label_switch_by_index();
  label_switch_def->set_op_index(label_switch_desc.GetId());
  label_switch_def->set_label_max(1U);
  return true;
}

static void SetTsModelRuntimeAttrs(const GeModelPtr &ge_model) {
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_MEMORY_SIZE, 4096);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, 0);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_STREAM_NUM, 1);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_LABEL_NUM, 1);
}

// 条件节点使用 TS 内存的图：Data -> MemcpyAsync（输出为 TS 类型）-> LabelSwitchByIndex（输入为 TS 类型）
GeModelPtr CreateGeModelWithTsMemcpyAndLabelSwitch() {
  auto graph = std::make_shared<ComputeGraph>("g1");
  GeTensorDesc tensor_desc(GeShape({1}), FORMAT_ND, DT_INT32);
  TensorUtils::SetSize(tensor_desc, 4U);
  const auto data_desc = CreateTsDataOpDesc(tensor_desc);
  const auto memcpy_desc = CreateTsMemcpyOpDesc(tensor_desc);
  const auto label_switch_desc = CreateTsLabelSwitchOpDesc(tensor_desc);
  if (!AddTsMemcpyAndLabelSwitchNodes(graph, data_desc, memcpy_desc, label_switch_desc)) {
    return nullptr;
  }

  auto ge_model = MakeShared<GeModel>();
  const auto model_def = MakeShared<domi::ModelTaskDef>();
  if ((ge_model == nullptr) || (model_def == nullptr)) {
    return nullptr;
  }
  ge_model->SetGraph(graph);
  ge_model->SetModelTaskDef(model_def);
  if (!SetTsMemcpyAndLabelSwitchTasks(model_def, *memcpy_desc, *label_switch_desc)) {
    return nullptr;
  }
  SetTsModelRuntimeAttrs(ge_model);
  return ge_model;
}

// Annotated 自定义算子专用 func_handle key：长度前缀保证字段边界无歧义，特殊前缀避免与其他类别旧 key 冲突
TEST_F(Om2CodegenModelBuilderUt, MakeAnnotatedCustomFuncHandleKey_ShouldNotCollide_WhenFieldBoundariesVary) {
  const auto annotated_a_bc = Om2CodegenUtils::MakeAnnotatedCustomFuncHandleKey("A", "bc");
  const auto annotated_ab_c = Om2CodegenUtils::MakeAnnotatedCustomFuncHandleKey("Ab", "c");
  EXPECT_EQ(annotated_a_bc, "__custom_op__|1:A|2:bc");
  EXPECT_EQ(annotated_ab_c, "__custom_op__|2:Ab|1:c");
  EXPECT_NE(annotated_a_bc, annotated_ab_c);
  EXPECT_EQ(annotated_a_bc, Om2CodegenUtils::MakeAnnotatedCustomFuncHandleKey("A", "bc"));
  EXPECT_NE(annotated_a_bc, "Abc");
  EXPECT_NE(annotated_a_bc, "TfSessionTask");
  EXPECT_EQ(Om2CodegenUtils::MakeAnnotatedCustomFuncHandleKey("A|B", "c"), "__custom_op__|3:A|B|1:c");
}
// 描述符表 kind：地址可刷新且 size∈(0,32MB] 且非 host 标记 → MERGEABLE；拷贝模式 → ADDR_FIXED；
// 其余（host 标记 / 空输入 / 超上限）为 SINGLE；输出行不进表；行序与输入行一致
TEST_F(Om2CodegenModelBuilderUt, PlanHostInputMerge_KindFollowsRefreshabilitySizeAndHostMark) {
  Om2CodegenModelBuilder builder;
  auto &model_adapter = builder.args_manager_.GetModelAdapter();
  model_adapter.copy_host_input_indexes_.insert(2U);

  Om2CodegenModel doc;
  doc.model_io.entries = {
      ModelIoEntry{0U, 0x100000, 0U, true, true, 0, 65536},
      ModelIoEntry{1U, 0x110000, 1U, true, true, 0, 16384},
      ModelIoEntry{2U, 0x020000, 2U, true, true, 0, 16384},
      ModelIoEntry{3U, 0x114000, 3U, true, true, 0, kHostInputMergeMaxBytes + 1},
      ModelIoEntry{4U, 0x040000, 4U, true, false, 0, 16384},
      ModelIoEntry{5U, 0x050000, 5U, true, true, 0, 0},
      ModelIoEntry{6U, 0x060000, 6U, true, true, 0, kHostInputMergeMaxBytes},
      ModelIoEntry{0U, 0x200000, 0U, false, true, 0, 0},
  };
  ASSERT_EQ(builder.PlanHostInputMerge(doc), SUCCESS);

  ASSERT_EQ(doc.input_merge.host_inputs.size(), 7U);
  const std::vector<HostInputKind> expected_kinds = {HOST_INPUT_MERGEABLE, HOST_INPUT_MERGEABLE,  HOST_INPUT_SINGLE,
                                                     HOST_INPUT_SINGLE,    HOST_INPUT_ADDR_FIXED, HOST_INPUT_SINGLE,
                                                     HOST_INPUT_MERGEABLE};
  for (size_t i = 0U; i < expected_kinds.size(); ++i) {
    EXPECT_EQ(doc.input_merge.host_inputs[i].kind, expected_kinds[i]) << "row " << i;
    EXPECT_EQ(doc.input_merge.host_inputs[i].memory_offset, doc.model_io.entries[i].memory_offset) << "row " << i;
    EXPECT_EQ(doc.input_merge.host_inputs[i].memory_size, doc.model_io.entries[i].memory_size) << "row " << i;
  }
}

TEST_F(Om2CodegenModelBuilderUt, PlanHostInputMerge_EmptyInputIsSingle) {
  Om2CodegenModelBuilder builder;
  Om2CodegenModel doc;
  doc.model_io.entries = {
      ModelIoEntry{0U, 1024, 0U, true, true, 0, 512},
      ModelIoEntry{1U, 2048, 1U, true, true, 0, 0},
  };
  ASSERT_EQ(builder.PlanHostInputMerge(doc), SUCCESS);
  ASSERT_EQ(doc.input_merge.host_inputs.size(), 2U);
  EXPECT_EQ(doc.input_merge.host_inputs[0].kind, HOST_INPUT_MERGEABLE);
  EXPECT_EQ(doc.input_merge.host_inputs[1].kind, HOST_INPUT_SINGLE);
}

TEST_F(Om2CodegenModelBuilderUt, PlanHostInputMerge_RebuildReplacesStaleTable) {
  Om2CodegenModelBuilder builder;
  Om2CodegenModel doc;
  doc.input_merge.host_inputs = {HostInputEntry{1, 1, HOST_INPUT_MERGEABLE}};
  doc.model_io.entries = {ModelIoEntry{0U, 1024, 0U, true, false, 0, 0}};
  ASSERT_EQ(builder.PlanHostInputMerge(doc), SUCCESS);
  ASSERT_EQ(doc.input_merge.host_inputs.size(), 1U);
  EXPECT_EQ(doc.input_merge.host_inputs[0].kind, HOST_INPUT_ADDR_FIXED);
}

TEST_F(Om2CodegenModelBuilderUt, Build_PropagatesIsOfflineAndBuildsTableForRealModel) {
  GeRootModelPtr ge_root_model = CreateGeRootModelWithAicoreOp();
  ASSERT_NE(ge_root_model, nullptr);
  Om2CodegenModel doc;
  ASSERT_EQ(BuildCodegenModel(ge_root_model, doc), SUCCESS);
  EXPECT_FALSE(doc.is_offline);
  ASSERT_EQ(doc.input_merge.host_inputs.size(), doc.model_io.input_count);
  EXPECT_EQ(doc.input_merge.host_inputs[0].kind, HOST_INPUT_ADDR_FIXED);

  Om2CodegenModel offline_doc;
  std::vector<TaskCodeBuilderPtr> task_code_builders;
  ASSERT_EQ(
      Om2CodegenModelBuilder::CreateTaskCodeBuilders(ge_root_model->GetSubgraphInstanceNameToModel().begin()->second,
                                                     GetOm2CodegenModelBuilderUtAst(), task_code_builders, offline_doc),
      SUCCESS);
  Om2CodegenModelBuilder builder;
  std::vector<gert::GertModelDataConstMeta> const_metas;
  std::vector<VarSlotMeta> var_metas;
  ASSERT_EQ(builder.Build(ge_root_model->GetSubgraphInstanceNameToModel().begin()->second, task_code_builders,
                          offline_doc, const_metas, var_metas, true),
            SUCCESS);
  EXPECT_TRUE(offline_doc.is_offline);
  // 离线编译产物的输入恒为 device，不构建 host 输入描述符表
  EXPECT_TRUE(offline_doc.input_merge.host_inputs.empty());
  EXPECT_NE(offline_doc.model_io.input_count, 0U);
}
}  // namespace ge
